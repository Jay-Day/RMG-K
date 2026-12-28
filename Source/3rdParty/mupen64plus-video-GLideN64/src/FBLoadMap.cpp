// RMG-K exact load mapping: see FBLoadMap.h
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "FBLoadMap.h"
#include "DisplayWindow.h"
#include "Config.h"
#include "FBDrawnRead.h"
#include "FrameBuffer.h"
#include "FrameBufferSplit.h"
#include "gDP.h"
#include "gSP.h"
#include "N64.h"
#include "GBI.h"
#include "Graphics/Context.h"

namespace {

const u32 kWords = 512;		// TMEM: 512 words of 8 bytes

// a run of TMEM words one served load filled (a load that wraps TMEM gives two)
struct Region {
	u32 w0 = 0, w1 = 0;		// live words [w0, w1); a 32-bit load: in the lower half, its pair at +256
	u32 base = 0;			// the word of the load's first byte
	bool whole = true;		// no later write cut it (RT64: a cut region is no copy any more)
	bool native = false;	// TMEM holds the buffer's native picture here
	bool rgba32 = false;
	bool fromCopy = false;
	u32 bufId = 0;
	u32 bufAddr = 0;
	u32 bufW = 0;			// texels per buffer row
	u32 bufH = 0;			// rows held (copies), 0: not checked
	u32 bufSize = 0;		// G_IM_SIZ of the buffer
	u32 padL = 0, padT = 0;	// the buffer's texel (0, 0) in its texture
	u32 off = 0;			// buffer byte of the load's first byte
	u32 served = 0;			// bytes of the load that are the buffer's
	u32 writes = 0;			// s_writes at the load
	FBLmLoad ld;
};
std::vector<Region> s_regions;
u32 s_writes = 0;		// FBLoadMap_NoteWrite

inline u32 _bpt(u32 _size) { return _size == G_IM_SIZ_32b ? 4 : _size == G_IM_SIZ_16b ? 2 : _size == G_IM_SIZ_8b ? 1 : 0; }
// TMEM bytes per texel of one half (32-bit texels keep two bytes in each half)
inline u32 _tmemBpt(u32 _size) { return _size == G_IM_SIZ_32b ? 2 : _bpt(_size); }

// texels a tile can sample along one axis: its size, or its mask when it wraps
inline u32 _span(u32 _lo, u32 _hi, u32 _mask, u32 _clamp, s32 _max)
{
	u32 n = _hi >= _lo ? _hi - _lo + 1 : 1;
	if (_mask != 0)
		return _clamp != 0 ? std::min(n, 1U << _mask) : 1U << _mask;
	if (_max >= 0)
		n = std::min(n, static_cast<u32>(_max) + 1);
	return n;
}

// the TMEM words [w0, w1) tile _tile can sample (sw x sh texels from its first word)
void _sampled(const gDPTile & _tile, u32 _sw, u32 _sh, u32 & _w0, u32 & _w1)
{
	const bool rgba32 = _tile.size == G_IM_SIZ_32b;
	const u32 lim = rgba32 ? kWords / 2 : kWords;
	const u32 rowBytes = rgba32 ? _sw * 2 : (_sw << _tile.size) >> 1;
	const u32 bytes = _tile.line * 8 * (_sh - 1) + std::max<u32>(rowBytes, 1);
	_w0 = _tile.tmem & (lim - 1);
	_w1 = _w0 + (bytes + 7) / 8;
	if (_w1 > lim) {
		// it wraps: all of TMEM (RT64 does the same)
		_w0 = 0;
		_w1 = lim;
	}
}

void _setNormal(gDPTile & _tile)
{
	if (_tile.textureMode == TEXTUREMODE_FRAMEBUFFER) {
		_tile.textureMode = TEXTUREMODE_NORMAL;
		_tile.frameBufferAddress = 0;
		_tile.fbFromCopy = 0;
		_tile.fbBufId = 0;
		gDP.changed |= CHANGED_TILE;
	}
}

// cut [_s, _e) (no wrap) out of the regions (in the half _half of a 32-bit region's pair, 0 or 256)
void _cut(u32 _s, u32 _e)
{
	const size_t n = s_regions.size();
	for (size_t i = 0; i < n; ++i) {
		Region & r = s_regions[i];
		for (u32 half = 0; half <= (r.rgba32 ? kWords / 2 : 0); half += kWords / 2) {
			const u32 a = r.w0 + half, b = r.w1 + half;
			if (r.w0 == r.w1 || a >= _e || b <= _s)
				continue;
			const u32 s = _s - std::min(_s, half), e = std::min(_e - std::min(_e, half), r.w1);
			if (s <= r.w0 && e >= r.w1) {
				r.w1 = r.w0;	// all of it
			} else if (s <= r.w0) {
				r.w0 = e;
				r.whole = false;
			} else if (e >= r.w1) {
				r.w1 = s;
				r.whole = false;
			} else {
				Region right = r;
				right.w0 = e;
				right.whole = false;
				r.w1 = s;
				r.whole = false;
				s_regions.push_back(right);	// (i stays valid: indices, and n bounds the loop)
				break;
			}
		}
	}
	s_regions.erase(std::remove_if(s_regions.begin(), s_regions.end(), [](const Region & _r) { return _r.w0 >= _r.w1; }),
		s_regions.end());
}

FrameBuffer * _buffer(const Region & _r)
{
	return FBLock_TileBufferById(_r.bufId, _r.fromCopy);
}

} // namespace

bool FBLoadMap_On()
{
	// split and lock modes only: plain frame buffer emulation keeps GLideN64's rules
	return FBSplit_Active();
}

void FBLoadMap_Reset()
{
	s_regions.clear();
}

void FBLoadMap_Discard(u32 _tmem, u32 _words, bool _rgba32)
{
	if (!FBLoadMap_On())
		return;
	if (s_regions.empty() || _words == 0)
		return;
	const u32 lim = _rgba32 ? kWords / 2 : kWords;
	_words = std::min(_words, lim);
	const u32 s = _tmem & (lim - 1);
	for (u32 half = 0; half <= (_rgba32 ? kWords / 2 : 0); half += kWords / 2) {
		if (s + _words <= lim) {
			_cut(s + half, s + _words + half);
		} else {
			_cut(s + half, lim + half);
			_cut(half, s + _words - lim + half);
		}
	}
}

void FBLoadMap_Insert(FrameBuffer * _buf, bool _fromCopy, const FBLmLoad & _ld, u32 _bufOffset, u32 _servedBytes)
{
	if (!FBLoadMap_On())
		return;
	if (_buf == nullptr || _servedBytes == 0)
		return;
	Region r;
	r.rgba32 = _ld.size == G_IM_SIZ_32b;
	r.fromCopy = _fromCopy;
	r.bufId = _buf->m_lmId;
	r.bufAddr = _buf->m_startAddress;
	r.bufW = _buf->m_width;
	r.bufH = _fromCopy ? _buf->m_height : 0;
	r.bufSize = _buf->m_size;
	r.padL = _fromCopy ? _buf->m_lockPadLeft : 0;
	r.padT = _fromCopy ? _buf->m_lockPadTop : 0;
	r.off = _bufOffset;
	r.served = _servedBytes;
	r.writes = s_writes;
	r.ld = _ld;
	const u32 lim = r.rgba32 ? kWords / 2 : kWords;
	u32 words = 0;
	if (_ld.type == 0) {
		words = _ld.line * _ld.rows;
	} else {
		// block: the served bytes (a load that runs past the buffer keeps the rest out of the region)
		const u32 tb = _tmemBpt(_ld.size), bb = _bpt(_ld.size);
		words = bb != 0 ? (_servedBytes / bb * tb) / 8 : 0;
	}
	words = std::min(words, lim);
	if (words == 0)
		return;
	r.base = _ld.tmem & (lim - 1);
	if (r.base + words <= lim) {
		r.w0 = r.base;
		r.w1 = r.base + words;
		s_regions.push_back(r);
	} else {
		r.w0 = r.base;
		r.w1 = lim;
		s_regions.push_back(r);
		r.w0 = 0;
		r.w1 = r.base + words - lim;
		s_regions.push_back(r);
	}
}

namespace {

// where tile _tile samples a buffer when it reads texels [0, _maxS] x [0, _maxT] (FBLoadMap_Resolve): the region,
// the buffer texel (_x, _y) of its texel (0, 0), or why not (nullptr: it does)
const char * _locate(const gDPTile & _tile, s32 _maxS, s32 _maxT, const Region *& _pr, s32 & _x, s32 & _y, u32 & _sw, u32 & _sh,
	u32 & _w0, u32 & _w1)
{
	const gDPTile & tile = _tile;
	const u32 sw = _span(tile.uls, tile.lrs, tile.masks, tile.clamps, _maxS);
	const u32 sh = _span(tile.ult, tile.lrt, tile.maskt, tile.clampt, _maxT);
	_sw = sw;
	_sh = sh;
	u32 w0 = 0, w1 = 0;
	_sampled(tile, sw, sh, w0, w1);
	_w0 = w0;
	_w1 = w1;
	const bool rgba32 = tile.size == G_IM_SIZ_32b;
	const Region * pr = nullptr;
	for (auto it = s_regions.rbegin(); it != s_regions.rend() && pr == nullptr; ++it)
		if (it->rgba32 == rgba32 && it->w0 <= w0 && w1 <= it->w1)
			pr = &*it;
	_pr = pr;
	const char * why = nullptr;
	s32 x = 0, y = 0;
	if (pr == nullptr) {
		why = "outside";
	} else {
		const Region & r = *pr;
		const u32 lim = rgba32 ? kWords / 2 : kWords;
		const u32 tb = _tmemBpt(tile.size), bb = _bpt(r.bufSize);
		const u32 rel = (tile.tmem - r.base) & (lim - 1);
		if (!r.whole)
			why = "cut";
		else if (tile.size != r.bufSize || tb == 0)
			why = "size";
		else if (r.ld.type == 0) {
			// tile load: TMEM row k is the buffer row of loaded row k
			const u32 rowTexels = r.ld.line * 8 / tb;
			const u32 r0 = rel / std::max<u32>(r.ld.line, 1), c0 = (rel % std::max<u32>(r.ld.line, 1)) * 8 / tb;
			if (tile.line != r.ld.line && sh > 1)
				why = "line";
			else if (r0 + sh > r.ld.rows || c0 + sw > std::min(r.ld.cols, rowTexels))
				why = "extent";
			else {
				const u32 stride = r.bufW * bb;
				x = static_cast<s32>((r.off % stride) / bb + c0);
				y = static_cast<s32>(r.off / stride + r0);
				if (static_cast<u32>(x) + sw > r.bufW)
					why = "row";
			}
		} else {
			// block load: the loaded bytes are the buffer's bytes in order
			const u32 lin = r.off / bb + rel * 8 / tb;
			x = static_cast<s32>(lin % r.bufW);
			y = static_cast<s32>(lin / r.bufW);
			if (sh > 1 && tile.line * 8 / tb != r.bufW)
				why = "line";
			else if (static_cast<u32>(x) + sw > r.bufW)
				why = "row";
		}
		if (why == nullptr && r.bufH != 0 && static_cast<u32>(y) + sh > r.bufH)
			why = "height";
	}
	_x = x;
	_y = y;
	return why;
}

} // namespace

u32 g_fbLoadMapWaiting = 0;
static bool s_inList = false;		// within FBLoadMap_BeginList and FBLoadMap_EndList

static void _resolve(u32 _t, s32 _maxS, s32 _maxT)
{
	gDPTile & tile = gDP.tiles[_t & 7];
	if (tile.textureMode != TEXTUREMODE_NORMAL && tile.textureMode != TEXTUREMODE_FRAMEBUFFER)
		return;
	if (s_regions.empty()) {
		_setNormal(tile);
		return;
	}
	const Region * pr = nullptr;
	s32 x = 0, y = 0;
	u32 sw = 0, sh = 0, w0 = 0, w1 = 0;
	const char * why = _locate(tile, _maxS, _maxT, pr, x, y, sw, sh, w0, w1);
	if (why != nullptr) {
		_setNormal(tile);
		return;
	}
	const Region & r = *pr;
	const f32 offS = static_cast<f32>(x + static_cast<s32>(r.padL));
	const f32 offT = static_cast<f32>(y + static_cast<s32>(r.padT));
	if (tile.textureMode != TEXTUREMODE_FRAMEBUFFER || tile.fbBufId != r.bufId || tile.fbOffsetS != offS || tile.fbOffsetT != offT)
		gDP.changed |= CHANGED_TILE;
	tile.textureMode = TEXTUREMODE_FRAMEBUFFER;
	tile.frameBufferAddress = r.bufAddr;
	tile.fbFromCopy = r.fromCopy ? 1U : 0U;
	tile.fbBufId = r.bufId;
	tile.fbOffsetS = offS;
	tile.fbOffsetT = offT;
}

void FBLoadMap_Resolve(u32 _t, s32 _maxS, s32 _maxT)
{
	if (!FBLoadMap_On())
		return;
	_t &= 7;
	const gDPTile & tile = gDP.tiles[_t];
	// (a normal tile that still has an old background's address: each answer on the way can clear it, so none waits)
	if (s_inList && _maxS < 0 && _maxT < 0 &&
		(tile.textureMode == TEXTUREMODE_FRAMEBUFFER || tile.frameBufferAddress == 0)) {
		g_fbLoadMapWaiting |= 1u << _t;
		return;
	}
	g_fbLoadMapWaiting &= ~(1u << _t);
	_resolve(_t, _maxS, _maxT);
}

void FBLoadMap_SyncWaiting(const gDPTile * _tile)
{
	if (_tile < gDP.tiles || _tile >= gDP.tiles + 8)
		return;
	const u32 t = static_cast<u32>(_tile - gDP.tiles);
	if ((g_fbLoadMapWaiting & (1u << t)) == 0)
		return;
	g_fbLoadMapWaiting &= ~(1u << t);
	// the change was flagged when the answer was put off; a draw since may have taken the flag
	const u32 changed = gDP.changed;
	_resolve(t, -1, -1);
	gDP.changed = changed;
}

void FBLoadMap_ResolveAll()
{
	for (u32 t = 0; t < 8; ++t)
		FBLoadMap_Resolve(t);
}

namespace {

// the texture rectangle being drawn (FBLoadMap_BeginRect)
struct ShownRect {
	bool valid = false;
	bool none = false;					// no pixel is inside the scissor
	bool cutS = false, cutT = false;	// the scissor cuts texels off
	f32 lrx = 0.0f, lry = 0.0f;			// right and bottom end of the shown pixels
	f32 s0 = 0.0f, s1 = 0.0f, t0 = 0.0f, t1 = 0.0f;	// texcoords at both ends of the shown pixels
	bool wholeS = false, wholeT = false;	// one texel per pixel from whole coordinates: no neighbour is read
	bool left = false;					// a native picture was left out for words the rectangle does not read
} s_rect;

inline f32 _shifted(f32 _v, u32 _shift)
{
	if (_shift == 0)
		return _v;
	return _shift <= 10 ? _v / static_cast<f32>(1 << _shift) : _v * static_cast<f32>(1 << (16 - _shift));
}

// the last tile texel (_shift, _org: the tile's) read from texcoords _c0 to _c1; -1: some are from before its first one
inline s32 _lastTexel(f32 _c0, f32 _c1, u32 _shift, f32 _org, s32 _margin)
{
	const f32 c0 = _shifted(_c0, _shift) - _org, c1 = _shifted(_c1, _shift) - _org;
	if (std::min(c0, c1) - static_cast<f32>(_margin) < 0.0f)
		return -1;
	return std::max(0, static_cast<s32>(std::ceil(std::max(c0, c1))) - 1) + _margin;
}

// the smaller of two last texels, where -1 is no limit
inline s32 _fewer(s32 _a, s32 _b)
{
	return _a < 0 ? _b : _b < 0 ? _a : std::min(_a, _b);
}

// texels a shown pixel may read past the texcoords at the ends
inline s32 _margin(bool _whole, u32 _shift)
{
	return _whole && _shift == 0 ? 0 : 1;
}

// the TMEM words [_w0, _w1) _tile's _rows rows have for the rectangle, from the first to the last row it reads, and of
// that one to the last texel it reads; false: all
bool _rectWords(const gDPTile & _tile, u32 _rows, u32 & _w0, u32 & _w1)
{
	if (!s_rect.valid || _tile.size == G_IM_SIZ_32b || _tile.format == G_IM_FMT_YUV)
		return false;
	const f32 t0 = _shifted(s_rect.t0, _tile.shiftt) - _tile.fult, t1 = _shifted(s_rect.t1, _tile.shiftt) - _tile.fult;
	const f32 m = static_cast<f32>(_margin(s_rect.wholeT, _tile.shiftt));
	const f32 lo = std::floor(std::min(t0, t1)) - m, hi = std::ceil(std::max(t0, t1)) - 1.0f + m;
	if (!(lo > -1000.0f && hi < 1000.0f))	// (the shader wraps at +-1024)
		return false;
	const s32 last = static_cast<s32>(_rows) - 1;
	if (_tile.maskt != 0 && (lo < 0.0f || hi > static_cast<f32>(last)))
		return false;	// it may wrap or mirror
	const u32 r0 = static_cast<u32>(std::min(last, std::max(0, static_cast<s32>(lo))));
	const u32 r1 = static_cast<u32>(std::min(last, std::max(0, static_cast<s32>(hi))));
	const u32 cols = _span(_tile.uls, _tile.lrs, _tile.masks, _tile.clamps, _lastTexel(s_rect.s0, s_rect.s1,
		_tile.shifts, _tile.fuls, _margin(s_rect.wholeS, _tile.shifts)));
	const u32 w0 = (_tile.tmem & (kWords - 1)) + _tile.line * r0;
	const u32 w1 = w0 + _tile.line * (r1 - r0) + (std::max<u32>((cols << _tile.size) >> 1, 1) + 7) / 8;
	if (w1 > kWords)
		return false;	// it wraps
	_w0 = w0;
	_w1 = w1;
	return true;
}

} // namespace

void FBLoadMap_BeginRect(f32 _ulx, f32 _uly, f32 _lrx, f32 _lry, f32 _s, f32 _t0, f32 _dsdx, f32 _dtdy, bool _flip)
{
	s_rect = ShownRect();
	// native resolution rectangles are drawn together under one scissor, a widescreen adjustment moves the scissor and
	// one game hack replaces it (GraphicsDrawer::updateScissor)
	if (!FBLoadMap_On() || config.graphics2D.enableNativeResTexrects != 0 || dwnd().isAdjustScreen() ||
		(config.generalEmulation.hacks & hack_RE2) != 0)
		return;
	const f32 x0 = std::max(_ulx, std::floor(gDP.scissor.ulx)), x1 = std::min(_lrx, std::ceil(gDP.scissor.lrx));
	const f32 y0 = std::max(_uly, std::floor(gDP.scissor.uly)), y1 = std::min(_lry, std::ceil(gDP.scissor.lry));
	if (x1 <= x0 || y1 <= y0) {
		s_rect.none = true;
		return;
	}
	const bool cutX = x0 != _ulx || x1 != _lrx, cutY = y0 != _uly || y1 != _lry;
	const f32 a0 = x0 - _ulx, a1 = x1 - _ulx, b0 = y0 - _uly, b1 = y1 - _uly;
	s_rect.valid = true;
	s_rect.cutS = _flip ? cutY : cutX;
	s_rect.cutT = _flip ? cutX : cutY;
	s_rect.lrx = x1;
	s_rect.lry = y1;
	s_rect.s0 = _s + _dsdx * (_flip ? b0 : a0);
	s_rect.s1 = _s + _dsdx * (_flip ? b1 : a1);
	s_rect.t0 = _t0 + _dtdy * (_flip ? a0 : b0);
	s_rect.t1 = _t0 + _dtdy * (_flip ? a1 : b1);
	const bool whole = _ulx == std::floor(_ulx) && _uly == std::floor(_uly);
	s_rect.wholeS = whole && _dsdx == 1.0f && _s == std::floor(_s);
	s_rect.wholeT = whole && _dtdy == 1.0f && _t0 == std::floor(_t0);
}

void FBLoadMap_EndRect()
{
	// (a later rectangle may read the words left out: it gets its textures again)
	if (s_rect.left)
		gDP.changed |= CHANGED_TILE;
	s_rect = ShownRect();
}

void FBLoadMap_Rect(u32 _t, f32 _s, f32 _t0, f32 _dsdx, f32 _dtdy, f32 _w, f32 _h, bool _flip)
{
	if (!FBLoadMap_On())
		return;
	_t &= 7;
	const gDPTile & tile = gDP.tiles[_t];
	// (the answer from the tile's size is only needed when nothing replaces it, or to see a change not flagged yet)
	if (s_regions.empty() || (gDP.changed & (CHANGED_TILE | CHANGED_TMEM)) == 0)
		FBLoadMap_SyncTile(&tile);
	if (s_regions.empty())
		return;
	g_fbLoadMapWaiting &= ~(1u << _t);
	if (tile.textureMode != TEXTUREMODE_NORMAL && tile.textureMode != TEXTUREMODE_FRAMEBUFFER)
		return;
	// texels from before the tile's first one: the tile's size decides
	s32 maxS = _lastTexel(_s, _s + _dsdx * (_flip ? _h : _w), tile.shifts, tile.fuls, 0);
	s32 maxT = _lastTexel(_t0, _t0 + _dtdy * (_flip ? _w : _h), tile.shiftt, tile.fult, 0);
	if (s_rect.cutS)
		maxS = _fewer(maxS, _lastTexel(s_rect.s0, s_rect.s1, tile.shifts, tile.fuls, _margin(s_rect.wholeS, tile.shifts)));
	if (s_rect.cutT)
		maxT = _fewer(maxT, _lastTexel(s_rect.t0, s_rect.t1, tile.shiftt, tile.fult, _margin(s_rect.wholeT, tile.shiftt)));
	_resolve(_t, maxS, maxT);
}

void FBLoadMap_NoteWrite()
{
	++s_writes;
}

bool FBLoadMap_DstFetch(u32 _t, u32 _unit, f32 _ulx, f32 _uly, f32 _lrx, f32 _lry, f32 _s, f32 _t0, f32 _dsdx, f32 _dtdy,
	bool _flip)
{
	if (s_regions.empty() || !FBLoadMap_On())
		return false;
	gDPTile & tile = gDP.tiles[_t & 7];
	const u32 cycle = gDP.otherMode.cycleType;
	const char * why = nullptr;
	const Region * pr = nullptr;
	s32 x = 0, y = 0, a0 = 0, b0 = 0;
	if (!graphics::Context::IntegerTextures || (!graphics::Context::TextureBarrier && !graphics::Context::BlitFramebuffer))
		why = "gl";
	else if (cycle != G_CYC_1CYCLE && cycle != G_CYC_2CYCLE && cycle != G_CYC_COPY)
		why = "cycle";
	else if (tile.textureMode != TEXTUREMODE_NORMAL && tile.textureMode != TEXTUREMODE_FRAMEBUFFER)
		why = "mode";
	else if (_flip || _dsdx != 1.0f || _dtdy != 1.0f || tile.shifts != 0 || tile.shiftt != 0)
		why = "step";
	else if (_ulx != std::floor(_ulx) || _uly != std::floor(_uly) || _s != std::floor(_s) || _t0 != std::floor(_t0) ||
			tile.fuls != static_cast<f32>(tile.uls) || tile.fult != static_cast<f32>(tile.ult))
		why = "fraction";
	else if (tile.format != G_IM_FMT_RGBA || (tile.size != G_IM_SIZ_16b && tile.size != G_IM_SIZ_32b) ||
			gDP.otherMode.textureLUT != G_TT_NONE)
		why = "format";
	else if (cycle != G_CYC_COPY && (gDP.otherMode.textureLOD != G_TL_TILE ||
			(_unit == 0 ? gDP.otherMode.bi_lerp0 : gDP.otherMode.bi_lerp1) == 0))
		why = "filter";
	else if (gDP.colorImage.address == gDP.depthImageAddress)
		why = "depth";
	else {
		// the tile texels the pixels read: [a0, a0 + w) x [b0, b0 + h), with no wrap, mirror or clamp among them
		const s32 w = static_cast<s32>(std::ceil(s_rect.valid ? s_rect.lrx : _lrx) - _ulx);
		const s32 h = static_cast<s32>(std::ceil(s_rect.valid ? s_rect.lry : _lry) - _uly);
		a0 = static_cast<s32>(_s) - static_cast<s32>(tile.uls);
		b0 = static_cast<s32>(_t0) - static_cast<s32>(tile.ult);
		const s32 a1 = a0 + w - 1, b1 = b0 + h - 1;
		const s32 cs = static_cast<s32>(tile.lrs) - static_cast<s32>(tile.uls);
		const s32 ct = static_cast<s32>(tile.lrt) - static_cast<s32>(tile.ult);
		if (w < 1 || h < 1 || a0 < 0 || b0 < 0)
			why = "range";
		else if (((tile.clamps != 0 || tile.masks == 0) && a1 > cs) || ((tile.clampt != 0 || tile.maskt == 0) && b1 > ct))
			why = "clamp";
		else if ((tile.masks != 0 && a1 >= (1 << tile.masks)) || (tile.maskt != 0 && b1 >= (1 << tile.maskt)))
			why = "wrap";
		else {
			u32 sw = 0, sh = 0, w0 = 0, w1 = 0;
			why = _locate(tile, a1, b1, pr, x, y, sw, sh, w0, w1);
			if (why == nullptr) {
				const Region & r = *pr;
				if (r.fromCopy || _buffer(r) == nullptr || _buffer(r) != frameBufferList().getCurrent() ||
						r.bufAddr != gDP.colorImage.address)
					why = "other_buffer";
				else if (r.writes != s_writes)
					why = "written";
				else if (x + a0 != static_cast<s32>(_ulx) || y + b0 != static_cast<s32>(_uly))
					why = "offset";
			}
		}
	}
	if (why != nullptr)
		return false;
	const Region & r = *pr;
	tile.textureMode = TEXTUREMODE_FRAMEBUFFER;
	tile.frameBufferAddress = r.bufAddr;
	tile.fbFromCopy = 0;
	tile.fbBufId = r.bufId;
	tile.fbOffsetS = static_cast<f32>(x);
	tile.fbOffsetT = static_cast<f32>(y);
	tile.dstFetch = 1;
	g_fbLoadMapWaiting &= ~(1u << (_t & 7));	// (FBLoadMap_DstFetchEnd resolves the tile again)
	gDP.changed |= CHANGED_TILE;
	return true;
}

void FBLoadMap_DstFetchEnd(u32 _t, bool _resolve)
{
	gDPTile & tile = gDP.tiles[_t & 7];
	if (tile.dstFetch == 0)
		return;
	tile.dstFetch = 0;
	gDP.changed |= CHANGED_TILE;
	if (_resolve)
		FBLoadMap_Resolve(_t);
}

void FBLoadMap_Native(const gDPTile * _tile)
{
	FBLoadMap_SettleTmem();
	if (!FBLoadMap_On())
		return;
	if (s_regions.empty() || _tile == nullptr || g_fbSplitDrop)
		return;
	const gDPTile & tile = *_tile;
	u32 w0 = 0, w1 = 0;
	const u32 sh = _span(tile.ult, tile.lrt, tile.maskt, tile.clampt, -1);
	_sampled(tile, _span(tile.uls, tile.lrs, tile.masks, tile.clamps, -1), sh, w0, w1);
	const bool rgba32 = tile.size == G_IM_SIZ_32b;
	const u32 all0 = w0, all1 = w1;
	_rectWords(tile, sh, w0, w1);
	for (size_t i = 0; i < s_regions.size(); ++i) {
		Region & r = s_regions[i];
		if (r.native || r.w0 >= all1 || r.w1 <= all0)
			continue;
		if (s_rect.none || r.w0 >= w1 || r.w1 <= w0) {
			s_rect.left = true;
			continue;
		}
		r.native = true;
		// a 32-bit layout is loaded straight from RDRAM (gDPLoadTile32b, gDPLoadBlock32): left as it is
		if (r.rgba32 || rgba32)
			continue;
		FrameBuffer * b = _buffer(r);
		const u32 span = r.ld.type == 0 ? (r.ld.rows - 1) * r.ld.bpl + r.ld.bpr : r.ld.bytes;
		bool ok = false;
		if (b != nullptr && FBDrawn_BeginNative(b, r.padL, r.padT, r.ld.address, span)) {
			// run the load again; only this region's words take the result
			static u8 s_keep[4096];
			std::memcpy(s_keep, TMEM, sizeof(s_keep));
			gDPReloadTMEM(r.ld);
			FBDrawn_End();
			u8 * tm = reinterpret_cast<u8*>(TMEM);
			if (r.w0 > 0)
				std::memcpy(tm, s_keep, r.w0 * 8);
			if (r.w1 < kWords)
				std::memcpy(tm + r.w1 * 8, s_keep + r.w1 * 8, (kWords - r.w1) * 8);
			ok = true;
			gDP.changed |= CHANGED_TMEM;
		}
	}
}

namespace {

struct WaitingLoad {
	FBLmLoad ld;
	u64 words[8];	// the TMEM words it writes, one bit each
	u64 live[8];	// of them, those no later load wrote
};
const u32 kWaiting = 64;
WaitingLoad s_waiting[kWaiting];
u32 s_waitingNum = 0;

// the TMEM words _ld writes; false: not a plain load of whole words (32-bit loads, part words, the end of RDRAM)
bool _wordsOf(const FBLmLoad & _ld, u64 (&_words)[8])
{
	if (_ld.size == G_IM_SIZ_32b)
		return false;
	std::memset(_words, 0, sizeof(_words));
	const auto add = [&](u32 _w, u32 _n) {
		_n = std::min(_n, kWords);
		while (_n != 0) {
			_w &= kWords - 1;
			const u32 bit = _w & 63;
			const u32 n = std::min(_n, 64 - bit);
			_words[_w >> 6] |= (n == 64 ? ~0ULL : (1ULL << n) - 1) << bit;
			_w += n;
			_n -= n;
		}
	};
	if (_ld.type != 0) {
		if (_ld.bytes == 0 || (_ld.bytes & 7) != 0)
			return false;
		add(_ld.tmem, _ld.bytes >> 3);
		return true;
	}
	if (_ld.rows == 0 || _ld.bpr == 0 || (_ld.bpr & 7) != 0 ||
		_ld.address + _ld.rows * _ld.bpl + _ld.bpr > RDRAMSize)
		return false;
	for (u32 y = 0; y < _ld.rows; ++y)
		add(_ld.tmem + y * _ld.line, _ld.bpr >> 3);
	return true;
}

// a later load writes _words: the waiting loads with no other live word are dropped
void _supersede(const u64 (&_words)[8])
{
	u32 kept = 0;
	for (u32 i = 0; i < s_waitingNum; ++i) {
		u64 left = 0;
		for (u32 k = 0; k < 8; ++k)
			left |= s_waiting[i].live[k] &= ~_words[k];
		if (left == 0)
			continue;
		if (kept != i)
			s_waiting[kept] = s_waiting[i];
		++kept;
	}
	s_waitingNum = kept;
}

} // namespace

void FBLoadMap_BeginList()
{
	s_inList = FBLoadMap_On();
}

void FBLoadMap_EndList()
{
	FBLoadMap_Settle();
	s_inList = false;
}

bool FBLoadMap_PutOff(const FBLmLoad & _ld)
{
	u64 words[8];
	if (!s_inList || !_wordsOf(_ld, words))
		return false;
	_supersede(words);
	if (s_waitingNum == kWaiting)
		FBLoadMap_SettleTmem();
	WaitingLoad & w = s_waiting[s_waitingNum++];
	w.ld = _ld;
	std::memcpy(w.words, words, sizeof(words));
	std::memcpy(w.live, words, sizeof(words));
	return true;
}

void FBLoadMap_BeforeLoad(const FBLmLoad & _ld)
{
	if (s_waitingNum == 0)
		return;
	u64 words[8];
	if (!_wordsOf(_ld, words)) {
		FBLoadMap_SettleTmem();
		return;
	}
	_supersede(words);
	// a waiting load runs whole: one that shares any word with this load, live or not, has to run before it
	for (u32 i = 0; i < s_waitingNum; ++i)
		for (u32 k = 0; k < 8; ++k)
			if ((s_waiting[i].words[k] & words[k]) != 0) {
				FBLoadMap_SettleTmem();
				return;
			}
}

void FBLoadMap_SettlePalette()
{
	for (u32 i = 0; i < s_waitingNum; ++i)
		if ((s_waiting[i].words[4] | s_waiting[i].words[5] | s_waiting[i].words[6] | s_waiting[i].words[7]) != 0) {
			FBLoadMap_SettleTmem();
			return;
		}
}

void FBLoadMap_SettleTmem()
{
	const u32 n = s_waitingNum;
	s_waitingNum = 0;
	for (u32 i = 0; i < n; ++i)
		gDPReloadTMEM(s_waiting[i].ld);
}

void FBLoadMap_Settle()
{
	FBLoadMap_SettleTmem();
	for (u32 t = 0; g_fbLoadMapWaiting != 0 && t < 8; ++t)
		FBLoadMap_SyncWaiting(&gDP.tiles[t]);
}
