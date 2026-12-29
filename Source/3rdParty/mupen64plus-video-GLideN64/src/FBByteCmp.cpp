// RMG-K byte compare: see FBByteCmp.h
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "FBByteCmp.h"
#include "Config.h"
#include "FrameBuffer.h"
#include "FrameBufferSplit.h"
#include "BufferCopy/RDRAMtoColorBuffer.h"
#include "N64.h"
#include "VI.h"
#include "gDP.h"
#include "GBI.h"

namespace {

int s_on = -1;	// logged once

// the page's bytes as the game sees them: the core's shadow for a page it keeps inaccessible (lock)
inline const u8 * _base(u32 _page)
{
	return g_fbLockArmed != nullptr && _page < g_fbLockPages && g_fbLockArmed[_page] ? g_fbLockShadow : RDRAM;
}

void _read(u8 * _dst, u32 _raw, u32 _bytes)
{
	while (_bytes != 0) {
		const u32 n = std::min<u32>(_bytes, 4096 - (_raw & 4095));
		memcpy(_dst, _base(_raw >> 12) + _raw, n);
		_dst += n; _raw += n; _bytes -= n;
	}
}

bool _differs(const u8 * _ref, u32 _raw, u32 _bytes)
{
	while (_bytes != 0) {
		const u32 n = std::min<u32>(_bytes, 4096 - (_raw & 4095));
		if (memcmp(_ref, _base(_raw >> 12) + _raw, n) != 0)
			return true;
		_ref += n; _raw += n; _bytes -= n;
	}
	return false;
}

u32 _stride(const FrameBuffer * _b)
{
	return _b->m_width << _b->m_size >> 1;
}

// the bytes a reference covers: the rows the buffer's texture holds (as the seed from RDRAM takes)
u32 _refBytes(const FrameBuffer * _b)
{
	const u32 stride = _stride(_b);
	if (stride == 0 || _b->m_startAddress > RDRAMSize)
		return 0;
	return stride * cutHeight(_b->m_startAddress, VI_GetMaxBufferHeight(static_cast<u16>(_b->m_width)), stride);
}

// every buffer keeps a reference: it is the mirror diff-then-draw compares RDRAM with (FBBc_DiffAll)
bool _gated(const FrameBuffer *)
{
	return FBBc_On();
}

// buffers that hold a reference (DMA ranges are taken into them): std::list elements, which never move
std::vector<FrameBuffer *> s_refs;
void _watchRebuild();

void _register(FrameBuffer * _b)
{
	if (std::find(s_refs.begin(), s_refs.end(), _b) == s_refs.end())
		s_refs.push_back(_b);
}

void _unregister(FrameBuffer * _b)
{
	auto it = std::find(s_refs.begin(), s_refs.end(), _b);
	if (it != s_refs.end()) {
		*it = s_refs.back();
		s_refs.pop_back();
	}
}

// DMA bits (one per 32-bit word of a reference of _refSize bytes from _refStart): [_raw, _raw + _bytes) as a
// word range, clipped; false when nothing is left
bool _words(u32 _refStart, size_t _refSize, u32 _raw, u32 _bytes, u32 & _w0, u32 & _w1)
{
	if (_bytes == 0)
		return false;
	const u64 lo = std::max<u64>(_raw & ~3u, _refStart);
	const u64 hi = std::min<u64>((static_cast<u64>(_raw) + _bytes + 3) & ~3ull, static_cast<u64>(_refStart) + _refSize);
	if (hi <= lo)
		return false;
	_w0 = static_cast<u32>((lo - _refStart) >> 2);
	_w1 = static_cast<u32>((hi - _refStart) >> 2);
	return true;
}

void _bitsSet(std::vector<u32> & _bits, u32 _w0, u32 _w1)
{
	for (u32 w = _w0; w < _w1;) {
		if ((w & 31) == 0 && w + 32 <= _w1) { _bits[w >> 5] = ~0u; w += 32; continue; }
		_bits[w >> 5] |= 1u << (w & 31); ++w;
	}
}

void _bitsClear(std::vector<u32> & _bits, u32 _w0, u32 _w1)
{
	for (u32 w = _w0; w < _w1;) {
		if ((w & 31) == 0 && w + 32 <= _w1) { _bits[w >> 5] = 0; w += 32; continue; }
		_bits[w >> 5] &= ~(1u << (w & 31)); ++w;
	}
}

bool _bitsAny(const std::vector<u32> & _bits, u32 _w0, u32 _w1)
{
	for (u32 w = _w0; w < _w1;) {
		if ((w & 31) == 0 && w + 32 <= _w1) { if (_bits[w >> 5] != 0) return true; w += 32; continue; }
		if ((_bits[w >> 5] >> (w & 31)) & 1u) return true;
		++w;
	}
	return false;
}

void _dmaReset(FrameBuffer * _b)
{
	_b->m_bcDma.assign((_b->m_bcRef.size() / 4 + 31) / 32, 0);
	_b->m_bcDmaAny = false;
}

// a DMA or the RSP wrote [_raw, _raw + _bytes) after the reference took it
bool _dmaAt(const FrameBuffer * _b, u32 _raw, u32 _bytes)
{
	u32 w0, w1;
	return _b->m_bcDmaAny && _words(_b->m_startAddress, _b->m_bcRef.size(), _raw, _bytes, w0, w1) &&
		_bitsAny(_b->m_bcDma, w0, w1);
}

void _dmaClear(FrameBuffer * _b, u32 _raw, u32 _bytes)
{
	u32 w0, w1;
	if (_b->m_bcDmaAny && _words(_b->m_startAddress, _b->m_bcRef.size(), _raw, _bytes, w0, w1))
		_bitsClear(_b->m_bcDma, w0, w1);
}

void _take(FrameBuffer * _b)
{
	const u32 bytes = _refBytes(_b);
	_b->m_bcStride = _stride(_b);
	_b->m_bcRef.resize(bytes);
	if (bytes != 0)
		_read(_b->m_bcRef.data(), _b->m_startAddress, bytes);
	_dmaReset(_b);
	_register(_b);
	_b->m_bcCheckStamp = 0;	// its first check compares every page (FBBc_DiffAll)
	_watchRebuild();
}

void _drop(FrameBuffer * _b)
{
	std::vector<u8>().swap(_b->m_bcRef);
	std::vector<u32>().swap(_b->m_bcDma);
	_b->m_bcDmaAny = false;
	_b->m_bcStride = 0;
	_unregister(_b);
	_watchRebuild();
}

// [_raw, _raw + _bytes) clipped to the reference, widened to whole 32-bit words (RDRAM keeps bytes in swapped
// words); false when nothing is left
bool _clip(const FrameBuffer * _b, u32 & _raw, u32 & _bytes)
{
	const u32 start = _b->m_startAddress;
	const u32 stop = start + static_cast<u32>(_b->m_bcRef.size());
	u32 lo = std::max(_raw & ~3u, start);
	u32 hi = std::min((_raw + _bytes + 3) & ~3u, stop);
	if (hi <= lo)
		return false;
	_raw = lo;
	_bytes = hi - lo;
	return true;
}

struct Gone {
	u32 start = 0;
	std::vector<u8> ref;
	std::vector<u32> dma;	// as FrameBuffer::m_bcDma
	bool dmaAny = false;
};
const u32 kGone = 16;
Gone s_gone[kGone];
u32 s_goneNext = 0;

// the pages of every reference and gone reference, the core's DMA filter (RmgkDmaWatch): a DMA or RSP write
// elsewhere is not noted (some games write many ranges a frame, audio and data, none in their buffers)
const u32 kWatchPages = 0x800000 >> 12;
u8 s_watch[kWatchPages] = {};
bool s_watchSet = false;	// the core has s_watch (RmgkDmaWatch)

void _watchRange(u32 _start, size_t _bytes)
{
	if (_bytes == 0 || _start >= 0x800000)
		return;
	const u32 last = std::min<u32>(static_cast<u32>((_start + _bytes - 1) >> 12), kWatchPages - 1);
	for (u32 p = _start >> 12; p <= last; ++p)
		s_watch[p] = 1;
}

void _watchRebuild()
{
	if (g_rmgkDmaWatch == nullptr)
		return;
	memset(s_watch, 0, sizeof(s_watch));
	for (const FrameBuffer * b : s_refs)
		_watchRange(b->m_startAddress, b->m_bcRef.size());
	for (const Gone & g : s_gone)
		_watchRange(g.start, g.ref.size());
	if (!s_watchSet) {
		s_watchSet = true;
		g_rmgkDmaWatch(s_watch, kWatchPages);
	}
}

} // namespace

bool FBBc_On()
{
	const bool on = FBSplit_Active();
	if (on && s_on < 0) {
		s_on = 1;
		if (FBSplit_LogOn())
			FBSplit_LogText("bytecmp on");
	}
	return on;
}

ptr_RmgkDmaWrites g_rmgkDmaWrites = nullptr;
ptr_RmgkDmaWatch g_rmgkDmaWatch = nullptr;

void FBBc_PullDma()
{
	static u32 s_seq = 0;
	if (g_rmgkDmaWrites == nullptr || !FBBc_On())
		return;
	// byteCompareLite (Smash): no DMA ranges at all. The core and the HLE RSP note none until a first read
	// (rmgk_dma_read), so Smash's many audio and data ranges a frame cost nothing; its loads from buffers are
	// decided by the bytes alone
	if (config.frameBufferEmulation.byteCompareLite != 0)
		return;
	static RmgkDmaRange s_buf[256];
	const auto mark = [](u32 _start, size_t _size, std::vector<u32> & _bits, bool & _any, u32 _raw, u32 _bytes) {
		u32 w0, w1;
		if (_words(_start, _size, _raw, _bytes, w0, w1)) {
			_bitsSet(_bits, w0, w1);
			_any = true;
		}
	};
	while (true) {
		u32 now = s_seq;
		const u32 n = g_rmgkDmaWrites(s_seq, s_buf, 256, &now);
		if (n == 0xffffffffu) {
			// ranges were lost (the ring wrapped): the bytes decide. Every buffer's next check compares all its pages
			// (a same-bytes write in the lost ranges goes unseen)
			for (FrameBuffer * b : s_refs)
				b->m_bcCheckStamp = 0;
			if (FBSplit_LogOn())
				FBSplit_LogText("S bcdma lost: every page compared by bytes");
			s_seq = now;
			return;
		}
		if (n == 0)
			return;		// (most calls: at each texture load, but nothing notes a range while a list is drawn)
		// a rollback re-run: its draws into main buffers are dropped (g_fbSplitDrop), and lists that draw only into
		// them are skipped whole, so nothing it does could clear bits its writes set there. The first run's writes
		// were flagged and its draws cleared them; the re-run writes the same bytes again (other bytes are caught by
		// the byte compare), so its ranges flag no main buffer
		static std::vector<u8> s_skip;
		const bool hidden = FBSplit_Hidden() && !FBSplit_FullRerun();
		if (hidden) {
			s_skip.clear();
			for (const FrameBuffer * b : s_refs)
				s_skip.push_back(FBSplit_IsMain(b->m_startAddress, b->m_width, b->m_size) ? 1 : 0);
		}
		for (u32 i = 0; i < n; ++i) {
			const u32 a = s_buf[i].start, len = s_buf[i].length;
			size_t k = 0;
			for (FrameBuffer * b : s_refs)
				if (!hidden || s_skip[k++] == 0)
					mark(b->m_startAddress, b->m_bcRef.size(), b->m_bcDma, b->m_bcDmaAny, a, len);
			for (Gone & g : s_gone)
				if (!g.ref.empty())
					mark(g.start, g.ref.size(), g.dma, g.dmaAny, a, len);
		}
		s_seq = now;
		if (n < 256)
			return;
	}
}

bool FBBc_Has(const FrameBuffer * _pBuffer)
{
	return _pBuffer != nullptr && !_pBuffer->m_bcRef.empty() && FBBc_On();
}

void FBBc_Created(FrameBuffer * _pBuffer)
{
	if (_pBuffer == nullptr || !FBBc_On())
		return;
	if (_gated(_pBuffer))
		_take(_pBuffer);
	else
		_drop(_pBuffer);
}

void FBBc_NoteDraw(FrameBuffer * _pBuffer, f32 _maxY, bool _dropped)
{
	// a buffer with no reference needs no box (one is taken whole when first needed): Smash's main buffers
	// pay this test per draw, nothing more
	if (_pBuffer == nullptr || _pBuffer->m_bcRef.empty() || !FBBc_On() || config.frameBufferEmulation.byteCompareLite != 0)
		return;
	// A rollback re-run's draws into main buffers never reach the GPU, but the first run's did, over the words its
	// DMA and RSP writes flagged; the re-run's writes flag them again. Its box clears those bits (FBBc_Refresh) and
	// leaves the reference alone, so the shown frame does not draw them from RDRAM over the picture and the result
	// does not depend on how deep the rollback was
	if (_dropped && !_pBuffer->m_bcDmaAny)
		return;
	const s32 ox = static_cast<s32>(_pBuffer->m_originX), oy = static_cast<s32>(_pBuffer->m_originY);
	const s32 x0 = std::max(0, static_cast<s32>(std::floor(gDP.scissor.ulx)) + ox);
	const s32 y0 = std::max(0, static_cast<s32>(std::floor(gDP.scissor.uly)) + oy);
	const s32 x1 = std::min(static_cast<s32>(_pBuffer->m_width), static_cast<s32>(std::ceil(gDP.scissor.lrx)) + ox);
	const s32 y1 = std::min(static_cast<s32>(std::ceil(gDP.scissor.lry)), static_cast<s32>(std::ceil(_maxY))) + oy;
	if (x1 <= x0 || y1 <= y0)
		return;
	FrameBuffer & b = *_pBuffer;
	const u32 serial = FBSplit_CallSerial();
	if (b.m_bcBoxSerial != serial || b.m_bcX1 == 0) {
		b.m_bcBoxSerial = serial;
		b.m_bcX0 = static_cast<u16>(x0); b.m_bcY0 = static_cast<u16>(y0);
		b.m_bcX1 = static_cast<u16>(x1); b.m_bcY1 = static_cast<u16>(std::min(y1, 0xffff));
		b.m_bcBoxDropped = _dropped;
	} else {
		b.m_bcBoxDropped = b.m_bcBoxDropped && _dropped;
		b.m_bcX0 = static_cast<u16>(std::min<s32>(b.m_bcX0, x0));
		b.m_bcY0 = static_cast<u16>(std::min<s32>(b.m_bcY0, y0));
		b.m_bcX1 = static_cast<u16>(std::max<s32>(b.m_bcX1, x1));
		b.m_bcY1 = static_cast<u16>(std::max<s32>(b.m_bcY1, std::min(y1, 0xffff)));
	}
}

void FBBc_Refresh(FrameBuffer * _pBuffer)
{
	if (_pBuffer == nullptr || !FBBc_On())
		return;
	FrameBuffer & b = *_pBuffer;
	// per-game ini byteCompareLite (games whose CPU never rewrites a drawn area, e.g. Smash):
	// the reference keeps its bytes instead of re-reading the drawn box each list
	static bool s_liteLogged = false;
	if (config.frameBufferEmulation.byteCompareLite != 0 && !s_liteLogged && FBSplit_LogOn()) {
		s_liteLogged = true;
		FBSplit_LogText("S bclite on (per-game ini)");
	}
	if (config.frameBufferEmulation.byteCompareLite != 0) {
		b.m_bcX1 = 0;
		b.m_bcBoxSerial = 0;
		return;
	}
	if (b.m_bcBoxSerial != FBSplit_CallSerial() || b.m_bcX1 == 0)
		return;
	const u32 x0 = b.m_bcX0, y0 = b.m_bcY0, x1 = b.m_bcX1, y1 = b.m_bcY1;
	b.m_bcX1 = 0;
	b.m_bcBoxSerial = 0;
	if (b.m_bcBoxDropped) {
		// a re-run's dropped draws (FBBc_NoteDraw): the DMA bits over the box go, the reference stays
		if (b.m_bcRef.empty() || b.m_bcStride != _stride(&b) || !b.m_bcDmaAny)
			return;
		const u32 bx0 = (x0 << b.m_size >> 1), bx1 = ((x1 << b.m_size) + 1) >> 1;
		for (u32 y = y0; y < y1; ++y) {
			u32 raw = b.m_startAddress + y * b.m_bcStride + bx0;
			u32 bytes = bx1 - bx0;
			if (!_clip(&b, raw, bytes))
				break;
			_dmaClear(&b, raw, bytes);
		}
		return;
	}
	if (!_gated(&b)) {
		_drop(&b);
		return;
	}
	if (b.m_bcRef.empty() || b.m_bcStride != _stride(&b)) {
		_take(&b);
		return;
	}
	// the box's rows, its columns as bytes (4-bit texels: half a byte, rounded out)
	const u32 stride = b.m_bcStride;
	const u32 bx0 = (x0 << b.m_size >> 1), bx1 = ((x1 << b.m_size) + 1) >> 1;
	for (u32 y = y0; y < y1; ++y) {
		u32 raw = b.m_startAddress + y * stride + bx0;
		u32 bytes = bx1 - bx0;
		if (!_clip(&b, raw, bytes))
			break;
		_read(b.m_bcRef.data() + (raw - b.m_startAddress), raw, bytes);
		_dmaClear(&b, raw, bytes);
	}
}

void FBBc_ListEnd()
{
	if (FBBc_On())
		FBBc_Refresh(frameBufferList().getCurrent());
}

void FBBc_Absorb(FrameBuffer * _pBuffer, u32 _raw, u32 _bytes)
{
	if (!FBBc_Has(_pBuffer) || !_clip(_pBuffer, _raw, _bytes))
		return;
	_pBuffer->m_fbsPicStamp = 0;	// the picture has what was written so far
	_read(_pBuffer->m_bcRef.data() + (_raw - _pBuffer->m_startAddress), _raw, _bytes);
	_dmaClear(_pBuffer, _raw, _bytes);
}

void FBBc_AbsorbCopy(FrameBuffer * _pBuffer, u32 _address, u32 _bytes, const std::vector<u32> & _raw, bool _fullAlpha)
{
	if (!FBBc_Has(_pBuffer))
		return;
	_pBuffer->m_fbsPicStamp = 0;
	const u32 psz = _pBuffer->m_size == G_IM_SIZ_32b ? 4 : 2;
	const auto unit = [&](u32 _a) {
		if (!_fullAlpha) {
			const u8 * p = _base(_a >> 12) + _a;
			const bool alpha = psz == 2 ? (*reinterpret_cast<const u16*>(p) & 1) != 0 : (*reinterpret_cast<const u32*>(p) & 0xff) != 0;
			if (!alpha)
				return;
		}
		if (_a >= _pBuffer->m_startAddress && _a + psz <= _pBuffer->m_startAddress + _pBuffer->m_bcRef.size()) {
			memcpy(_pBuffer->m_bcRef.data() + (_a - _pBuffer->m_startAddress), _base(_a >> 12) + _a, psz);
			_dmaClear(_pBuffer, _a, psz);
		}
	};
	if (!_raw.empty()) {
		for (u32 a : _raw)
			unit(a);
		return;
	}
	if (_fullAlpha) {
		FBBc_Absorb(_pBuffer, _address, _bytes);
		return;
	}
	for (u32 a = _address & ~(psz - 1); a + psz <= _address + _bytes; a += psz)
		unit(a);
}

static bool _loadChanged(FrameBuffer * _pBuffer, u32 _address, u32 _rowBytes, u32 _rows, u32 _rowStride);

bool FBBc_LoadChanged(FrameBuffer * _pBuffer, u32 _address, u32 _rowBytes, u32 _rows, u32 _rowStride)
{
	return _loadChanged(_pBuffer, _address, _rowBytes, _rows, _rowStride);
}

static bool _loadChanged(FrameBuffer * _pBuffer, u32 _address, u32 _rowBytes, u32 _rows, u32 _rowStride)
{
	if (_pBuffer == nullptr || !FBBc_On())
		return false;
	FBBc_PullDma();
	if (_pBuffer->m_bcRef.empty() || _pBuffer->m_bcStride != _stride(_pBuffer)) {
		// first read of a buffer that kept none (a main buffer read for the first time): as of now
		_take(_pBuffer);
		return false;
	}
	for (u32 r = 0; r < std::max<u32>(_rows, 1); ++r) {
		u32 raw = _address + r * _rowStride;
		u32 bytes = _rowBytes;
		if (!_clip(_pBuffer, raw, bytes))
			continue;
		const bool dma = _dmaAt(_pBuffer, raw, bytes);
		if (dma || _differs(_pBuffer->m_bcRef.data() + (raw - _pBuffer->m_startAddress), raw, bytes)) {
			if (FBSplit_LogOn()) {
				char line[160];
				std::snprintf(line, sizeof(line), "S %s buf=%06x w=%u tex=%06x row_bytes=%u rows=%u row=%u",
					dma ? "bcdma" : "bcstale", _pBuffer->m_startAddress, _pBuffer->m_width, _address, _rowBytes, _rows, r);
				FBSplit_LogText(line);
			}
			return true;
		}
	}
	return false;
}

bool FBBc_LightSame(const FrameBuffer * _pBuffer, u32 _address, u32 _rowBytes, u32 _rows, u32 _stride_)
{
	if (_pBuffer->m_bcRef.empty() || _pBuffer->m_bcStride != _stride(_pBuffer))
		return true;	// FBBc_LoadChanged would take a reference now
	for (u32 r = 0; r < std::max<u32>(_rows, 1); ++r) {
		u32 raw = _address + r * _stride_;
		u32 bytes = _rowBytes;
		if (_clip(_pBuffer, raw, bytes) &&
			(_dmaAt(_pBuffer, raw, bytes) || _differs(_pBuffer->m_bcRef.data() + (raw - _pBuffer->m_startAddress), raw, bytes)))
			return false;
	}
	return true;
}

bool FBBc_TexelSame(const FrameBuffer * _pBuffer, u32 _address, u32 _psz)
{
	if (!FBBc_Has(_pBuffer))
		return false;
	const u32 raw = _psz == 4 ? _address : (_psz == 2 ? _address ^ 2 : _address ^ 3);
	const u32 start = _pBuffer->m_startAddress;
	if (raw < start || raw + _psz > start + _pBuffer->m_bcRef.size() || _dmaAt(_pBuffer, raw, _psz))
		return false;
	return memcmp(_pBuffer->m_bcRef.data() + (raw - start), _base(raw >> 12) + raw, _psz) == 0;
}

int FBBc_UnchangedPercent(const FrameBuffer * _pBuffer)
{
	if (!FBBc_Has(_pBuffer))
		return -1;
	FBBc_PullDma();
	const u32 words = static_cast<u32>(_pBuffer->m_bcRef.size()) >> 2;
	if (words == 0)
		return -1;
	const u32 * ref = reinterpret_cast<const u32*>(_pBuffer->m_bcRef.data());
	u32 same = 0;
	for (u32 i = 0; i < words; ++i) {
		const u32 raw = _pBuffer->m_startAddress + i * 4;
		same += *reinterpret_cast<const u32*>(_base(raw >> 12) + raw) == ref[i] &&
			!(_pBuffer->m_bcDmaAny && ((_pBuffer->m_bcDma[i >> 5] >> (i & 31)) & 1u)) ? 1 : 0;
	}
	return static_cast<int>(static_cast<u64>(same) * 100 / words);
}

namespace {



// the buffers _diff found dead, removed once the checks are done (FBBc_DiffAll)
std::vector<u32> s_dead;

// the buffer's RDRAM units that differ from its reference (or that a DMA range covers), in the pages _pages marks
// (one byte per page from page _first; nullptr: every page), drawn into its picture at native-pixel size, opaque;
// they become the reference (RDRAMtoColorBuffer::copyCpuDraw absorbs them). false: changes were left undrawn
// (the next check must look at their pages again)
bool _diff(FrameBuffer * _b, const u8 * _pages, u32 _first, const char * _at)
{
	FrameBuffer & b = *_b;
	if (b.m_bcRef.empty() || b.m_bcStride != _stride(&b)) {
		_take(&b);
		b.m_bcPending = false;
		return true;
	}
	// stale: see below. One left with changes undrawn is not compared again until it is drawn or scanned, and
	// then every page is. Scanned: VI_ORIGIN lies in its first quarter (16 rows at least; an origin a row or a few
	// in is usual; 1080 Snowboarding's origin can lie in the last rows of an older buffer)
	const u32 origin = *REG.VI_ORIGIN & 0xffffff;
	const u32 scanRows = std::max<u32>(16, b.m_height / 4);
	const bool scanned = origin >= b.m_startAddress && origin < b.m_startAddress + _stride(&b) * scanRows;
	// (the colour image does not count: it stays set after a list)
	const bool stale = FBSplit_Vi() - b.m_fbsLastDrawVi > 1 && !scanned;
	if (stale && b.m_bcPending)
		return false;
	if (!stale && b.m_bcPending)
		_pages = nullptr;
	const u32 psz = b.m_size == G_IM_SIZ_32b ? 4 : 2;
	const u32 bytes = static_cast<u32>(b.m_bcRef.size());
	static std::vector<u32> s_changed;
	s_changed.clear();
	const u32 start = b.m_startAddress;
	for (u32 off = 0; off < bytes;) {
		const u32 raw = start + off;
		const u32 n = std::min<u32>(bytes - off, 4096 - (raw & 4095));
		const u32 page = raw >> 12;
		const bool dma = _dmaAt(&b, raw, n);
		// lock: a page the core keeps inaccessible is read from its shadow (_base). Arming copies the page and leaves
		// RDRAM as it was; a write faults, opens the page and lands in RDRAM, so the stamps see it
		const bool look = dma || _pages == nullptr || (page >= _first && _pages[page - _first] != 0);
		if (look) {
			const u8 * ram = _base(page) + raw;
			const u8 * ref = b.m_bcRef.data() + off;
			if (dma || memcmp(ram, ref, n) != 0) {
				for (u32 i = 0; i + psz <= n; i += psz)
					if (memcmp(ram + i, ref + i, psz) != 0 || (dma && _dmaAt(&b, raw + i, psz)))
						s_changed.push_back(raw + i);
			}
		}
		off += n;
	}
	if (s_changed.empty())
		return true;
	// A buffer the RDP has not drawn this screen update or the last, which the VI does not scan (above): its
	// changes are not drawn (its RAM may hold game data, e.g. at Perfect Dark's boot). The reference keeps the old
	// bytes, so texture loads from it still read the changes from RDRAM (FBBc_LoadChanged); once the VI scans it,
	// the check here draws the net difference
	if (stale) {
		b.m_bcPending = true;
		// and one the game no longer uses: more than a quarter of it changed and the last present did not show
		// it. Its RAM is data now: the buffer is removed (RT64's rule)
		if (s_changed.size() * 4 > bytes / psz && std::strcmp(_at, "vi") != 0 && &b != frameBufferList().getCurrent() &&
			b.m_startAddress != frameBufferList().fbsLastShown()) {
			s_dead.push_back(b.m_startAddress);
			if (FBSplit_LogOn()) {
				char line[112];
				std::snprintf(line, sizeof(line), "C bcdead buf=%06x w=%u texels=%u last_draw_vi=%u", b.m_startAddress, b.m_width,
					static_cast<u32>(s_changed.size()), b.m_fbsLastDrawVi);
				FBSplit_LogText(line);
			}
		}
		return false;
	}
	b.m_bcPending = false;
	RDRAMtoColorBuffer::get().copyCpuDraw(&b, s_changed);
	if (FBSplit_LogOn()) {
		char line[112];
		std::snprintf(line, sizeof(line), "C bcdiff buf=%06x w=%u texels=%u at=%s", b.m_startAddress, b.m_width,
			static_cast<u32>(s_changed.size()), _at);
		FBSplit_LogText(line);
	}
	return true;
}


// one page check (RmgkPagesCheck) of [_first, _first + _count): false when not known (no rollback session, older core)
bool _pagesCheck(u32 _first, u32 _count, u32 _since, std::vector<u8> & _out, u32 & _now)
{
	_now = 0;
	if (g_rmgkPagesCheck == nullptr || _count == 0)
		return false;
	_out.assign(_count, 0);
	_now = g_rmgkPagesCheck(_first, _count, _since, _out.data());
	return _now != 0;
}

void _check(FrameBuffer * _b, const u8 * _pages, u32 _first, u32 _now, const char * _at)
{
	// a buffer's first check compares every page: a write before it may carry an older stamp
	_diff(_b, _b->m_bcCheckStamp != 0 ? _pages : nullptr, _first, _at);
	_b->m_bcCheckStamp = _now;
	_b->m_bcCheckSerial = FBSplit_CallSerial();
	if (_b->m_fbsPicStamp == 0)
		_b->m_fbsPicStamp = _now;
}

} // namespace

namespace {
// the buffers diff-then-draw draws into: 16 and 32-bit colour buffers, except two kinds (texture loads from them
// compare their bytes, gDP.cpp)
bool _drawable(const FrameBuffer * _b)
{
	if (_b->m_size < G_IM_SIZ_16b)
		return false;
	// Set aside (FrameBufferList::fbsFindAside): what is written there belongs to another picture
	if (_b->m_fbsAside)
		return false;
	// A depth image: its RDRAM holds Z for the chip, and the CPU's writes there are not a picture the VI shows
	// (Smash Remix writes 2 words of its depth image every list)
	if (_b->m_isDepthBuffer)
		return false;
	// A saved copy (FBSplit_SavedCopyBuffer): the CPU filters the copy in place every frame (Mickey's Speedway
	// USA's pause race picture, OoT's pause Link preview), but RDRAM there never held the chip's copy, so what the
	// CPU wrote is its filter run over other bytes. The copy keeps the chip's picture; texture loads serve it
	// (gDP.cpp, FBSplit_SavedCopy)
	return !FBSplit_SavedCopyBuffer(_b);
}
} // namespace

void FBBc_DiffAll()
{
	// byteCompareLite (per-game ini, games whose CPU never draws into its buffers, e.g. Smash): no diff-then-draw
	// (here or FBBc_DiffShown); texture loads from buffers still compare their bytes (gDP.cpp)
	if (!FBBc_On() || (FBSplit_Hidden() && !FBSplit_FullRerun()) || s_refs.empty() || config.frameBufferEmulation.byteCompareLite != 0)
		return;
	FBBc_PullDma();
	// one page check per run of buffers (sorted by address, gaps under 1 MB joined)
	static std::vector<FrameBuffer *> s_order;
	static std::vector<u8> s_pages;
	s_order.clear();
	for (FrameBuffer * b : s_refs)
		if (_drawable(b))
			s_order.push_back(b);
	std::sort(s_order.begin(), s_order.end(), [](const FrameBuffer * _a, const FrameBuffer * _c) {
		return _a->m_startAddress < _c->m_startAddress; });
	const auto lastPage = [](const FrameBuffer * _x) {
		return (_x->m_startAddress + static_cast<u32>(std::max<size_t>(_x->m_bcRef.size(), 1)) - 1) >> 12; };
	for (size_t i = 0; i < s_order.size();) {
		const u32 first = s_order[i]->m_startAddress >> 12;
		u32 last = lastPage(s_order[i]);
		u32 since = 0xffffffffu;
		size_t j = i;
		for (; j < s_order.size() && (s_order[j]->m_startAddress >> 12) <= last + 256; ++j) {
			last = std::max(last, lastPage(s_order[j]));
			if (s_order[j]->m_bcCheckStamp != 0)
				since = std::min(since, s_order[j]->m_bcCheckStamp);
		}
		u32 now = 0;
		const bool known = _pagesCheck(first, last - first + 1, since == 0xffffffffu ? 0 : since, s_pages, now);
		for (size_t k = i; k < j; ++k)
			_check(s_order[k], known ? s_pages.data() : nullptr, first, now, "list");
		i = j;
	}
	for (u32 a : s_dead)
		frameBufferList().removeBuffer(a);
	s_dead.clear();
}

void FBBc_DiffShown(FrameBuffer * _pBuffer)
{
	// byteCompareLite: none (Smash's shown buffers have no page the CPU writes)
	if (_pBuffer == nullptr || !FBBc_On() || FBSplit_Hidden() || !_drawable(_pBuffer) ||
		config.frameBufferEmulation.byteCompareLite != 0)
		return;
	FBBc_PullDma();
	FrameBuffer & b = *_pBuffer;
	if (b.m_bcRef.empty() || b.m_bcStride != _stride(&b)) {
		_take(&b);
		return;
	}
	static std::vector<u8> s_pages;
	const u32 first = b.m_startAddress >> 12;
	const u32 count = ((b.m_startAddress + static_cast<u32>(b.m_bcRef.size()) - 1) >> 12) - first + 1;
	u32 now = 0;
	const bool known = _pagesCheck(first, count, b.m_bcCheckStamp, s_pages, now);
	_check(&b, known ? s_pages.data() : nullptr, first, now, "vi");
}

void FBBc_Reset()
{
	// the list is gone (ROM close, window restart): every buffer left its reference in the gone ring on the way
	// (~FrameBuffer), and the next ROM's RDRAM is no picture of them
	for (Gone & g : s_gone) {
		g.start = 0;
		std::vector<u8>().swap(g.ref);
		std::vector<u32>().swap(g.dma);
		g.dmaAny = false;
	}
	s_goneNext = 0;
	s_refs.clear();
	if (s_watchSet)
		memset(s_watch, 0, sizeof(s_watch));
}

void FBBc_Release()
{
	// the core keeps no pointer into this library past the buffers' end (ROM close, plugin shutdown, a restart of
	// the window): it notes nothing until the next read
	if (s_watchSet && g_rmgkDmaWatch != nullptr)
		g_rmgkDmaWatch(nullptr, 0);
	s_watchSet = false;
}

void FBBc_Gone(FrameBuffer * _pBuffer)
{
	if (_pBuffer == nullptr)
		return;
	_unregister(_pBuffer);
	if (_pBuffer->m_bcRef.empty() || _pBuffer->m_fbsLastDrawVi == 0)
		return;
	Gone & g = s_gone[s_goneNext];
	g.start = _pBuffer->m_startAddress;
	g.ref.swap(_pBuffer->m_bcRef);
	g.dma.swap(_pBuffer->m_bcDma);
	g.dmaAny = _pBuffer->m_bcDmaAny;
	std::vector<u8>().swap(_pBuffer->m_bcRef);
	std::vector<u32>().swap(_pBuffer->m_bcDma);
	s_goneNext = (s_goneNext + 1) % kGone;
	_watchRebuild();
}

namespace {
// a reference of a picture whose memory no buffer holds now: a gone buffer's, or one's set aside
struct Left {
	u32 start;
	const std::vector<u8> * ref;
	const std::vector<u32> * dma;
	bool dmaAny;
};

// those that meet [_start, _stop)
const std::vector<Left> & _left(u32 _start, u32 _stop)
{
	static std::vector<Left> s_left;
	s_left.clear();
	const auto add = [&](u32 _at, const std::vector<u8> & _ref, const std::vector<u32> & _dma, bool _dmaAny) {
		if (!_ref.empty() && _at < _stop && _at + _ref.size() > _start)
			s_left.push_back({ _at, &_ref, &_dma, _dmaAny });
	};
	for (const Gone & g : s_gone)
		add(g.start, g.ref, g.dma, g.dmaAny);
	for (const FrameBuffer * b : s_refs)
		if (b->m_fbsAside)
			add(b->m_startAddress, b->m_bcRef, b->m_bcDma, b->m_bcDmaAny);
	return s_left;
}
} // namespace

bool FBBc_Ghosts(u32 _start, u32 _bytes, u32 _psz, std::vector<u32> & _keep)
{
	_keep.clear();
	if (!FBBc_On() || _bytes == 0)
		return false;
	FBBc_PullDma();
	const u32 stop = _start + _bytes;
	const std::vector<Left> & meet = _left(_start, stop);
	if (meet.empty())
		return false;
	for (u32 a = _start; a + _psz <= stop; a += _psz) {
		const u8 * ram = _base(a >> 12) + a;
		bool ghost = false;
		for (const Left & g : meet) {
			if (a < g.start || a + _psz > g.start + g.ref->size())
				continue;
			u32 w0, w1;
			if (memcmp(g.ref->data() + (a - g.start), ram, _psz) == 0 &&
				!(g.dmaAny && _words(g.start, g.ref->size(), a, _psz, w0, w1) && _bitsAny(*g.dma, w0, w1))) {
				ghost = true;
				break;
			}
		}
		if (!ghost)
			_keep.push_back(a);
	}
	return true;
}

bool FBBc_NoPicture(u32 _start, u32 _bytes)
{
	if (!FBBc_On() || _bytes == 0 || _start + _bytes > RDRAMSize)
		return false;
	FBBc_PullDma();
	const u32 kPart = 1024;
	u32 parts = 0, none = 0;
	const std::vector<Left> & meet = _left(_start, _start + _bytes);
	for (u32 a = _start; a + kPart <= _start + _bytes; a += kPart) {
		++parts;
		for (const Left & g : meet) {
			u32 w0, w1;
			if (a >= g.start && a + kPart <= g.start + g.ref->size() && !_differs(g.ref->data() + (a - g.start), a, kPart) &&
				!(g.dmaAny && _words(g.start, g.ref->size(), a, kPart, w0, w1) && _bitsAny(*g.dma, w0, w1))) {
				++none;
				break;
			}
		}
	}
	return parts != 0 && none * 16 >= parts * 15;
}
