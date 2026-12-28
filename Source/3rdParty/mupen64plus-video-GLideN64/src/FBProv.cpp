// RMG-K pixel provenance (see FBProv.h)
#include <algorithm>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "FBProv.h"
#include "FBDrawnRead.h"
#include "FrameBuffer.h"
#include "FrameBufferSplit.h"
#include "N64.h"
#include "gDP.h"
#include "GBI.h"
#include "Config.h"
#include <Graphics/Context.h>
#include <Graphics/Parameters.h>

using namespace graphics;

namespace {

// a destination page: per 16-bit unit (2048) the source texel ((slot + 1) << 24 | texel index in the
// slot's snapshot, 0 none) and the unit's RDRAM bytes when the record came (the picture stands for
// exactly those bytes: a unit the game rewrote since is RDRAM's again)
struct Page
{
	u32 e[2048];
	u16 kept[2048];
	u32 used = 0;
};
std::unordered_map<u32, std::unique_ptr<Page>> s_pages;

// a retained source: the colour buffer's picture at the delivery that referenced it
struct Slot
{
	FrameBuffer fb;
	bool live = false;
	u32 bufStart = 0, width = 0, height = 0;
	u32 vi = 0;      // shown count it was taken at
	u32 refs = 0;    // map entries naming it
};
const u32 kSlots = 16;
std::unique_ptr<Slot> s_slots[kSlots];
const u32 kMaxRuns = 1024;   // more blits than this in one load: the native texture instead

u32 s_mapped = 0, s_composed = 0, s_refused = 0, s_blits = 0, s_snaps = 0, s_cleared = 0;

// loads refused since the map last changed (address, bytes, row width): not tried again until it changes
u32 s_gen = 0, s_failedGen = 0;
u32 s_added = 0;   // records added to the map
std::unordered_set<u64> s_failed;
inline u64 failKey(u32 _address, u32 _bytes, u32 _w)
{
	return (static_cast<u64>(_address) << 32) | (static_cast<u64>(_bytes & 0xffff) << 16) | (_w & 0xffff);
}

// the 16-bit texel at N64 address _a as the game sees it (armed pages from the core's copy)
inline u16 readUnit(u32 _a)
{
	const u32 page = _a >> 12;
	const bool shadow = g_fbLockArmed != nullptr && page < g_fbLockPages && g_fbLockArmed[page] != 0;
	const u8 * base = shadow ? g_fbLockShadow : RDRAM;
	u16 v;
	memcpy(&v, base + (_a ^ 2), 2);
	return v;
}

void unref(u32 _e)
{
	if (_e == 0)
		return;
	const u32 s = (_e >> 24) - 1;
	if (s < kSlots && s_slots[s] && s_slots[s]->refs > 0)
		--s_slots[s]->refs;
}

void dropSlot(u32 _s)
{
	// its entries go first (the map never names a slot that holds another picture)
	for (auto & kv : s_pages) {
		Page & p = *kv.second;
		for (u32 i = 0; i < 2048; ++i)
			if (p.e[i] != 0 && (p.e[i] >> 24) - 1 == _s) {
				p.e[i] = 0;
				--p.used;
			}
	}
	s_slots[_s]->refs = 0;
	s_slots[_s]->live = false;
	++s_gen;
}

// the slot holding the picture of the buffer at _srcStart as it is now (one snapshot per buffer per
// shown frame); -1 none
int slotFor(u32 _srcStart)
{
	const u32 vi = FBSplit_PictureSerial();
	for (u32 s = 0; s < kSlots; ++s)
		if (s_slots[s] && s_slots[s]->live && s_slots[s]->bufStart == _srcStart && s_slots[s]->vi == vi)
			return static_cast<int>(s);
	FrameBuffer * pSrc = frameBufferList().getBuffer(_srcStart);
	if (pSrc == nullptr || pSrc->m_pTexture == nullptr || pSrc->m_size != G_IM_SIZ_16b || pSrc->m_width == 0 || pSrc->m_height == 0)
		return -1;
	FBSplit_NoteMainRead(*pSrc, FBLock_StampedBack());
	// a free slot (no entries name it), else the oldest
	int pick = -1;
	for (u32 s = 0; s < kSlots && pick < 0; ++s)
		if (!s_slots[s] || !s_slots[s]->live || s_slots[s]->refs == 0)
			pick = static_cast<int>(s);
	if (pick < 0) {
		pick = 0;
		for (u32 s = 1; s < kSlots; ++s)
			if (static_cast<s32>(s_slots[s]->vi - s_slots[pick]->vi) < 0)
				pick = static_cast<int>(s);
		dropSlot(static_cast<u32>(pick));
	}
	if (!s_slots[pick])
		s_slots[pick].reset(new Slot());
	Slot & sl = *s_slots[pick];
	sl.live = false;
	// a whole-buffer copy at full resolution (the texture is kept when the size is the same)
	if (!sl.fb.lockCopyFrom(*pSrc, pSrc->m_startAddress, pSrc->m_width, pSrc->m_height, 0, 0, false, false))
		return -1;
	sl.live = true;
	sl.bufStart = _srcStart;
	sl.width = pSrc->m_width;
	sl.height = pSrc->m_height;
	sl.vi = vi;
	sl.refs = 0;
	++s_snaps;
	return pick;
}

Page & pageAt(u32 _page)
{
	auto & p = s_pages[_page];
	if (!p) {
		p.reset(new Page());
		memset(p->e, 0, sizeof(p->e));
		memset(p->kept, 0, sizeof(p->kept));
	}
	return *p;
}

} // namespace

u32 FBProv_Add(u32 _srcStart, u32 _dst, u32 _src, u32 _len, u32 _rows, s32 _ds, s32 _ss)
{
	if (_len == 0 || _rows == 0 || ((_dst | _src | _len) & 1) != 0 || config.video.multisampling != 0)
		return 0;
	const int s = slotFor(_srcStart);
	if (s < 0)
		return 0;
	Slot & sl = *s_slots[s];
	const u32 bufBytes = sl.width * sl.height * 2;
	u32 n = 0;
	for (u32 r = 0; r < _rows; ++r) {
		const s64 d0 = static_cast<s64>(_dst) + static_cast<s64>(r) * _ds;
		const s64 s0 = static_cast<s64>(_src) + static_cast<s64>(r) * _ss;
		for (u32 b = 0; b < _len; b += 2) {
			const s64 d = d0 + b, sa = s0 + b;
			if (d < 0 || d + 2 > static_cast<s64>(RDRAMSize) + 1 || sa < static_cast<s64>(_srcStart) || sa + 2 > static_cast<s64>(_srcStart) + bufBytes)
				continue;
			const u32 a = static_cast<u32>(d);
			Page & p = pageAt(a >> 12);
			const u32 i = (a & 0xfff) >> 1;
			if (p.e[i] == 0)
				++p.used;
			else
				unref(p.e[i]);
			p.e[i] = (static_cast<u32>(s + 1) << 24) | ((static_cast<u32>(sa) - _srcStart) >> 1);
			p.kept[i] = readUnit(a);
			++sl.refs;
			++n;
		}
	}
	s_mapped += n;
	if (n != 0) {
		++s_gen;
		++s_added;
	}
	return n;
}

void FBProv_Clear(u32 _start, u32 _bytes)
{
	if (s_pages.empty() || _bytes == 0)
		return;
	const u32 end = _start + _bytes;
	for (u32 a = _start & ~1U; a < end; a += 2) {
		const auto it = s_pages.find(a >> 12);
		if (it == s_pages.end()) {
			a = ((a >> 12) + 1) << 12;
			a -= 2;
			continue;
		}
		Page & p = *it->second;
		const u32 i = (a & 0xfff) >> 1;
		if (p.e[i] != 0) {
			unref(p.e[i]);
			p.e[i] = 0;
			++s_cleared;
			++s_gen;
			if (--p.used == 0) {
				s_pages.erase(it);
				a = ((a >> 12) + 1) << 12;
				a -= 2;
			}
		}
	}
}

// Split mode never writes the chip's pixels to RDRAM, so the bytes there still look like the copy's (Mario Golf saves
// the screen, then uses the same memory as a depth image and reads that back)
void FBProv_ChipDrew(u32 _start, u32 _end)
{
	if (s_pages.empty() || _end < _start)
		return;
	// called for every draw, colour and depth image in turn: the last two ranges cleared in this list
	struct Range { u32 start, end; };
	static Range done[2] = { { 1, 0 }, { 1, 0 } };
	static u32 serial = 0, added = 0, next = 0;
	if (serial != FBSplit_CallSerial() || added != s_added) {
		serial = FBSplit_CallSerial();
		added = s_added;
		done[0] = done[1] = { 1, 0 };
	}
	for (const Range & r : done)
		if (_start >= r.start && _end <= r.end)
			return;
	if (done[0].start == _start)
		next = 0;
	else if (done[1].start == _start)
		next = 1;
	done[next] = { _start, _end };
	next ^= 1;
	FBProv_Clear(_start, _end + 1 - _start);
}

bool FBProv_Holds(u32 _address)
{
	const auto it = s_pages.find(_address >> 12);
	return it != s_pages.end() && it->second->e[(_address & 0xfff) >> 1] != 0;
}

void FBProv_Reset()
{
	++s_gen;
	s_pages.clear();
	for (u32 s = 0; s < kSlots; ++s)
		if (s_slots[s]) {
			s_slots[s]->live = false;
			s_slots[s]->refs = 0;
		}
}

void FBProv_Destroy()
{
	++s_gen;
	s_pages.clear();
	for (u32 s = 0; s < kSlots; ++s)
		s_slots[s].reset();
}

u64 FBProv_Bytes(bool _free)
{
	u64 bytes = 0;
	for (auto & slot : s_slots) {
		if (_free && slot && slot->refs == 0)
			slot.reset();
		if (slot && slot->fb.m_pTexture != nullptr)
			bytes += static_cast<u64>(slot->fb.m_pTexture->width) * slot->fb.m_pTexture->height * 4;
	}
	return bytes;
}

// list-start delivery: a load may also span plain copies, made in different frames or lists (Mario
// Golf's flip: the screen copied over two frames, the second part split mid-row): their texels are the
// picture's too, at their own place in the copy's texture, while the bytes are the ones the copy stands for
const u32 kMaxCopies = 64;
static FrameBuffer * s_copies[kMaxCopies];
static u32 s_copyCount = 0;

// the texel of copy _c that the game's bytes at _a stand for (its texture's texel, padding included).
// _stale (when given) is set when _a lies in the copy but its bytes are no longer the ones the copy stands for
static inline bool copyTexel(const FrameBuffer & _c, u32 _a, u32 & _sx, u32 & _sy, bool * _stale = nullptr)
{
	if (_a < _c.m_startAddress || _a + 1 > _c.m_endAddress || ((_a - _c.m_startAddress) & 1) != 0)
		return false;
	const u32 t = (_a - _c.m_startAddress) >> 1;
	const u32 x = t % _c.m_width, y = t / _c.m_width;
	if (y >= _c.m_height)
		return false;
	// the copy keeps its destination's bytes from its start (m_lockBytes[0] = host byte at m_startAddress)
	const s64 h = static_cast<s64>(_a ^ 2) - static_cast<s64>(_c.m_startAddress);
	if (h < 0 || h + 2 > static_cast<s64>(_c.m_lockBytes.size()))
		return false;
	u16 kept;
	memcpy(&kept, _c.m_lockBytes.data() + h, 2);
	if (kept != readUnit(_a)) {
		if (_stale != nullptr)
			*_stale = true;
		return false;
	}
	_sx = x + _c.m_lockPadLeft;
	_sy = y + _c.m_lockPadTop;
	return true;
}

// the map's entry for the unit at _a: snapshot slot and texel (x, y)
static bool mapAt(u32 _a, u32 & _slot, u32 & _x, u32 & _y)
{
	const auto it = s_pages.find(_a >> 12);
	if (it == s_pages.end())
		return false;
	const Page & p = *it->second;
	const u32 ui = (_a & 0xfff) >> 1;
	const u32 e = p.e[ui];
	if (e == 0 || readUnit(_a) != p.kept[ui])
		return false;
	_slot = (e >> 24) - 1;
	const Slot * sl = _slot < kSlots ? s_slots[_slot].get() : nullptr;
	if (sl == nullptr || !sl->live || sl->width == 0)
		return false;
	_x = (e & 0xffffff) % sl->width;
	_y = (e & 0xffffff) / sl->width;
	return true;
}

// A block load of pre-swapped rows (dxt 0): the row width in bytes (a multiple of 8) at which the unit one row
// down from a mapped unit of the first row is the same picture's texel one row down (or up, a flipped copy),
// checked at up to 4 units; _guess (the tile's line) first, then the smallest that fits; _guess if none or no map
static u32 mapRowBytes(u32 _address, u32 _bytes, u32 _guess)
{
	if (s_pages.empty() || _bytes < 16)
		return _guess;
	u32 xs[4], sl0[4], sx0[4], sy0[4], nx = 0;
	for (u32 x = 0; x * 2 < std::min<u32>(_bytes, 256) && nx < 4; ++x)
		if (mapAt(_address + x * 2, sl0[nx], sx0[nx], sy0[nx]))
			xs[nx++] = x;
	if (nx == 0)
		return _guess;
	auto fits = [&](u32 _rb) -> bool {
		if (_rb == 0 || _rb * 2 > _bytes)
			return false;
		u32 ok = 0;
		for (u32 k = 0; k < nx; ++k) {
			if (xs[k] * 2 >= _rb)
				continue;
			u32 sl, sx, sy;
			if (!mapAt(_address + _rb + ((xs[k] * 2) ^ 4), sl, sx, sy) || sl != sl0[k] || sx != sx0[k] ||
				(sy != sy0[k] + 1 && sy + 1 != sy0[k]))
				return false;
			++ok;
		}
		return ok != 0;
	};
	if (fits(_guess))
		return _guess;
	for (u32 rb = 8; rb * 2 <= _bytes && rb <= 4096; rb += 8)
		if (fits(rb))
			return rb;
	return _guess;
}

void FBProv_Pages(u32 (& _pages)[64])
{
	for (const auto & kv : s_pages)
		if (kv.first < 2048)
			_pages[kv.first >> 5] |= 1U << (kv.first & 31);
}

bool FBProv_Holds(u32 _address, u32 _rowBytes, u32 _rows, u32 _stride)
{
	if (_rowBytes == 0 || _rows == 0 || (s_pages.empty() && FBLock_CopyCount() == 0))
		return false;
	const u32 end = _address + (_rows - 1) * _stride + _rowBytes;
	bool any = false;
	for (u32 pg = _address >> 12; pg <= (end - 1) >> 12 && !any && !s_pages.empty(); ++pg)
		any = s_pages.count(pg) != 0;
	s_copyCount = FBLock_PlainCopiesIn(_address, end, s_copies, kMaxCopies);
	const gDPTile * lt = gDP.loadTile;
	if ((!any && s_copyCount == 0) || gDP.textureImage.size != G_IM_SIZ_16b || lt->size != G_IM_SIZ_16b)
		return false;
	u32 held = 0;
	for (u32 r = 0; r < _rows; ++r) {
		const u32 row = _address + r * _stride;
		for (u32 a = row; a + 1 < row + _rowBytes; a += 2) {
			u32 x, y, slot;
			bool stale = false, ok = any && mapAt(a, slot, x, y);
			if (!ok && any) {
				const auto it = s_pages.find(a >> 12);
				stale = it != s_pages.end() && it->second->e[(a & 0xfff) >> 1] != 0;
			}
			for (u32 k = 0; !ok && k < s_copyCount; ++k)
				ok = copyTexel(*s_copies[k], a, x, y, &stale);
			if (stale && !ok)
				return false;
			held += ok ? 1 : 0;
		}
	}
	// a block load is served when half of it is held; a tile load's share counts whole rows of the image
	return lt->loadType == LOADTYPE_TILE ? held != 0 : held * 4 >= _rows * _rowBytes;
}

FrameBuffer * FBProv_Compose(u32 _address, u32 _bytes)
{
	if (_bytes == 0 || _bytes > RDRAMSize || (s_pages.empty() && FBLock_CopyCount() == 0))
		return nullptr;   // the common case: one test
	// any mapped unit or plain copy in the load at all (page granularity first)
	{
		bool any = false;
		for (u32 pg = _address >> 12; pg <= (_address + _bytes - 1) >> 12 && !any && !s_pages.empty(); ++pg)
			any = s_pages.count(pg) != 0;
		s_copyCount = FBLock_PlainCopiesIn(_address, _address + _bytes, s_copies, kMaxCopies);
		if (!any && s_copyCount == 0)
			return nullptr;
	}
	const gDPTile * lt = gDP.loadTile;
	if (gDP.textureImage.size != G_IM_SIZ_16b || lt->size != G_IM_SIZ_16b || config.video.multisampling != 0)
		return nullptr;
	// the load's logical texel grid: start, row width W (texels), rows R, odd rows' word swap
	u32 start = 0, W = 0, R = 0;
	bool swap = false;
	if (lt->loadType == LOADTYPE_TILE) {
		W = gDP.textureImage.width;
		if (W == 0 || lt->lrt < lt->ult)
			return nullptr;
		start = gDP.textureImage.address + lt->ult * W * 2;
		R = lt->lrt - lt->ult + 1;
	} else {
		const u32 dxt = gDP.loadInfo[lt->tmem & 511].dxt;
		u32 rowBytes = 0;
		if (dxt != 0) {
			rowBytes = ((2048 + dxt - 1) / dxt) * 8;
		} else {
			// RAM holds the rows as TMEM gets them (odd rows' words pre-swapped): the row width is the
			// line of the tile that will sample this TMEM (the game's render tile, set around the load)
			swap = true;
			for (u32 t = 0; t < 8 && rowBytes == 0; ++t)
				if (&gDP.tiles[t] != lt && gDP.tiles[t].tmem == lt->tmem && gDP.tiles[t].line != 0)
					rowBytes = gDP.tiles[t].line * 8;
			// the render tile may be set only after the load (Smash's stage-clear wallpaper: the first strip's
			// load meets the last strip's tile, or a tile of other width): the map says the row width where its
			// texels come from one picture, the unit one row below being the picture's texel one row below
			rowBytes = mapRowBytes(_address, _bytes, rowBytes);
		}
		if (rowBytes == 0 || _bytes < rowBytes)
			return nullptr;
		start = _address;
		W = rowBytes / 2;
		R = _bytes / rowBytes;
	}
	if (W == 0 || R == 0 || W > 2048 || R > 2048 || start + W * R * 2 > RDRAMSize + 1)
		return nullptr;
	// the plain copies that meet the load's grid (it may start before the loaded bytes)
	s_copyCount = FBLock_PlainCopiesIn(start, start + W * R * 2, s_copies, kMaxCopies);
	// not the copy a compose of this grid draws into (FBLock_AdoptCopy reuses it): it is drawn again whole
	for (u32 k = 0; k < s_copyCount;)
		if (s_copies[k]->m_startAddress == start && s_copies[k]->m_endAddress == start + W * R * 2 - 1)
			s_copies[k] = s_copies[--s_copyCount];
		else
			++k;
	const u32 gen = s_gen + FBLock_CopyGen() * 2654435761U;
	if (s_failedGen != gen) {
		s_failed.clear();
		s_failedGen = gen;
	}
	const u64 fk = failKey(_address, _bytes, W);
	if (s_failed.count(fk) != 0)
		return nullptr;
	// runs: neighbouring texels from neighbouring source texels of one row of one source (a snapshot slot, or
	// a plain copy: kSlots + its index in s_copies)
	struct Run { u32 x, y, n, slot, sx, sy; };
	static std::vector<Run> runs;
	runs.clear();
	u32 covered = 0;
	int baseSlot = -1;
	u32 lastPg = ~0U;
	const Page * lastP = nullptr;
	u32 lastCopy = 0;
	// one unit of the loaded bytes that a source maps but whose bytes changed since (and that no other source
	// holds) retires the whole load: the game wrote new data there, and a texel of it that happens to equal the
	// kept value (0x0000: Mario Tennis's transparent texels) is no picture either (ParaLLEl compares whole loads)
	const bool tileLoad = lt->loadType == LOADTYPE_TILE;
	for (u32 y = 0; y < R; ++y) {
		Run cur = { 0, 0, 0, 0, 0, 0 };
		for (u32 x = 0; x <= W; ++x) {
			u32 slot = 0, sx = 0, sy = 0;
			bool ok = false;
			if (x < W) {
				const u32 bx = swap && (y & 1) != 0 ? ((x * 2) ^ 4) : x * 2;
				const u32 a = start + y * W * 2 + bx;
				bool stale = false;
				if (!s_pages.empty()) {
					if ((a >> 12) != lastPg) {
						lastPg = a >> 12;
						const auto it = s_pages.find(lastPg);
						lastP = it == s_pages.end() ? nullptr : it->second.get();
					}
					const u32 ui = (a & 0xfff) >> 1;
					const u32 e = lastP != nullptr ? lastP->e[ui] : 0;
					if (e != 0 && readUnit(a) != lastP->kept[ui])
						stale = true;
					else if (e != 0) {
						slot = (e >> 24) - 1;
						const Slot * sl = slot < kSlots ? s_slots[slot].get() : nullptr;
						if (sl != nullptr && sl->live) {
							const u32 t = e & 0xffffff;
							sx = t % sl->width;
							sy = t / sl->width;
							ok = sy < sl->height;
						}
					}
				}
				// not in the map: a plain copy holding these bytes (the last one that did first)
				for (u32 k = 0; !ok && k < s_copyCount; ++k) {
					const u32 ci = (lastCopy + k) % s_copyCount;
					if (copyTexel(*s_copies[ci], a, sx, sy, &stale)) {
						ok = true;
						slot = kSlots + ci;
						lastCopy = ci;
					}
				}
				// only the bytes the load reads (a tile load's grid holds whole rows)
				if (stale && !ok && (!tileLoad || (x >= lt->uls && x <= lt->lrs))) {
					++s_refused;
					s_failed.insert(fk);
					return nullptr;
				}
			}
			if (ok && cur.n > 0 && cur.slot == slot && cur.sy == sy && cur.sx + cur.n == sx && cur.x + cur.n == x) {
				++cur.n;
				++covered;
				continue;
			}
			if (cur.n > 0) {
				runs.push_back(cur);
				cur.n = 0;
			}
			if (ok) {
				cur = { x, y, 1, slot, sx, sy };
				++covered;
				if (baseSlot < 0)
					baseSlot = static_cast<int>(slot);
			}
		}
		if (runs.size() > kMaxRuns) {
			++s_refused;
			s_failed.insert(fk);
			return nullptr;
		}
	}
	auto srcFb = [](u32 _slot) -> FrameBuffer & { return _slot < kSlots ? s_slots[_slot]->fb : *s_copies[_slot - kSlots]; };
	// served when at least half of the load's texels are the picture's (as lock images)
	if (baseSlot < 0 || covered * 2 < W * R) {
		++s_refused;
		s_failed.insert(fk);
		return nullptr;
	}
	// a snapshot as the base must hold the grid (a copy as the base only gives the texture's format and scale:
	// every texel is drawn over below)
	if (baseSlot < static_cast<int>(kSlots) && (W > s_slots[baseSlot]->width || R > s_slots[baseSlot]->height)) {
		++s_refused;
		s_failed.insert(fk);
		return nullptr;
	}
	FrameBuffer * pBase = &srcFb(static_cast<u32>(baseSlot));
	// a copy as the base gives only the format and scale, but lockCopyFrom blits the grid's size from it: when the
	// first copy met is smaller than the grid (Mario Golf's turning-screen tiles: the last tile of a row comes as
	// pieces of 58, 6, 64 x 30 and 128 texels, so no tile-sized copy), another source of the same format and scale
	// that holds the grid: a copy met, else the current colour buffer or the one shown
	if (baseSlot >= static_cast<int>(kSlots) && (W > pBase->m_width || R > pBase->m_height)) {
		const FrameBuffer & first = *pBase;
		auto fitsGrid = [&](const FrameBuffer * _b) -> bool {
			return _b != nullptr && !_b->m_isDepthBuffer && _b->m_pTexture != nullptr && first.m_pTexture != nullptr &&
				_b->m_width >= W && _b->m_height >= R && _b->m_size == first.m_size && _b->m_scale == first.m_scale &&
				_b->m_pTexture->format == first.m_pTexture->format && _b->m_pTexture->size == first.m_pTexture->size;
		};
		FrameBuffer * found = nullptr;
		for (u32 k = 0; k < s_copyCount && found == nullptr; ++k)
			if (fitsGrid(s_copies[k]))
				found = s_copies[k];
		if (found == nullptr && fitsGrid(frameBufferList().getCurrent()))
			found = frameBufferList().getCurrent();
		if (found == nullptr) {
			FrameBuffer * shown = frameBufferList().findBuffer(*REG.VI_ORIGIN & 0xffffff);
			if (fitsGrid(shown))
				found = shown;
		}
		if (found != nullptr)
			pBase = found;
	}
	FrameBuffer & base = *pBase;
	FrameBuffer * c = FBLock_AdoptCopy(start, start + W * R * 2 - 1);
	if (c == nullptr)
		return nullptr;
	// never over a copy it reads from (one of exactly this range whose bytes no longer all hold)
	for (u32 k = 0; k < s_copyCount; ++k)
		if (s_copies[k] == c) {
			++s_refused;
			s_failed.insert(fk);
			return nullptr;
		}
	// the base: a copy of the right size (texture, FBO, the kept bytes), then RDRAM's texels, then the runs
	if (!c->lockCopyFrom(base, start, W, R, 0, 0, false, false) || !c->lockImageUpload(0, 0, W, R)) {
		FBLock_DropCopy(c);
		++s_refused;
		s_failed.insert(fk);
		return nullptr;
	}
	c->lockImageBlit(0, 0, W, R);
	const f32 sc = c->m_scale;
	for (const Run & r : runs) {
		FrameBuffer & sf = srcFb(r.slot);
		const f32 ss = sf.m_scale;
		Context::BlitFramebuffersParams p;
		p.readBuffer = sf.m_FBO;
		p.drawBuffer = c->m_FBO;
		p.srcX0 = static_cast<s32>(static_cast<f32>(r.sx) * ss);
		p.srcX1 = static_cast<s32>(static_cast<f32>(r.sx + r.n) * ss);
		p.srcY0 = static_cast<s32>(static_cast<f32>(r.sy) * ss);
		p.srcY1 = static_cast<s32>(static_cast<f32>(r.sy + 1) * ss);
		p.dstX0 = static_cast<s32>(static_cast<f32>(r.x) * sc);
		p.dstX1 = static_cast<s32>(static_cast<f32>(r.x + r.n) * sc);
		p.dstY0 = static_cast<s32>(static_cast<f32>(r.y) * sc);
		p.dstY1 = static_cast<s32>(static_cast<f32>(r.y + 1) * sc);
		p.mask = blitMask::COLOR_BUFFER;
		p.filter = textureParameters::FILTER_NEAREST;
		gfxContext.blitFramebuffers(p);
		++s_blits;
	}
	// the right and bottom padding (the seam texel lockCopyFrom keeps past a copy's edge) came from the base's
	// picture beyond the grid, no neighbour of this load's texels: the load's own edge texels, as a texture
	// loaded alone has (Mario Golf's pause screen, drawn as 64 x 32 tiles: seams at the tiles' edges)
	if (c->m_pTexture != nullptr) {
		const s32 tw = c->m_pTexture->width, th = c->m_pTexture->height;
		const s32 wx = static_cast<s32>(static_cast<f32>(W) * sc), hy = static_cast<s32>(static_cast<f32>(R) * sc);
		const s32 ex = static_cast<s32>(static_cast<f32>(W - 1) * sc), ey = static_cast<s32>(static_cast<f32>(R - 1) * sc);
		Context::BlitFramebuffersParams p;
		p.readBuffer = c->m_FBO;
		p.drawBuffer = c->m_FBO;
		p.mask = blitMask::COLOR_BUFFER;
		p.filter = textureParameters::FILTER_NEAREST;
		if (tw > wx && wx > ex) {
			p.srcX0 = ex; p.srcX1 = wx; p.srcY0 = 0; p.srcY1 = hy;
			p.dstX0 = wx; p.dstX1 = tw; p.dstY0 = 0; p.dstY1 = hy;
			gfxContext.blitFramebuffers(p);
		}
		if (th > hy && hy > ey) {
			p.srcX0 = 0; p.srcX1 = tw; p.srcY0 = ey; p.srcY1 = hy;
			p.dstX0 = 0; p.dstX1 = tw; p.dstY0 = hy; p.dstY1 = th;
			gfxContext.blitFramebuffers(p);
		}
	}
	FBDrawn_Forget(c);
	gfxContext.bindFramebuffer(bufferTarget::READ_FRAMEBUFFER, ObjectHandle::defaultFramebuffer);
	frameBufferList().setCurrentDrawBuffer();
	++s_composed;
	return c;
}

void FBProv_Stats(u32 * _out, u32 _n)
{
	const u32 v[6] = { s_mapped, s_composed, s_refused, s_blits, s_snaps, s_cleared };
	for (u32 i = 0; i < _n && i < 6; ++i)
		_out[i] = v[i];
}
