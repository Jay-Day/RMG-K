// RMG-K drawn reads: see FBDrawnRead.h
#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>
#include "FBDrawnRead.h"
#include "FBLoadMap.h"
#include "FrameBuffer.h"
#include "FrameBufferSplit.h"
#include "FrameBufferLight.h"
#include "FBByteCmp.h"
#include "DisplayWindow.h"
#include "GraphicsDrawer.h"
#include "Config.h"
#include "gDP.h"
#include "gSP.h"
#include "Textures.h"
#include "GBI.h"
#include <Graphics/Context.h>
#include <Graphics/Parameters.h>
#include <Graphics/PixelBuffer.h>
#include <Graphics/FramebufferTextureFormats.h>

using namespace graphics;

bool g_fbDrawnRects = false;

namespace {

u32 s_drawFrame = ~0u;	// the frame of the last draw into a buffer that is no main buffer

// the current load's drawn bytes: [m_start, m_start + m_bytes.size()), N64 byte order, m_mask 1 where drawn
struct Overlay {
	bool on = false;
	u32 start = 0;
	std::vector<u8> bytes;
	std::vector<u8> mask;
} s_ov;

// a buffer's picture read back at native size: rows [0, rows) of texWidth RGBA8 texels. A row stays valid until
// something draws over it; any other change of the buffer's picture drops the whole entry (FBDrawn_Forget)
struct Cache {
	const FrameBuffer * buffer = nullptr;
	const CachedTexture * texture = nullptr;
	u32 address = 0;
	u32 width = 0;
	f32 scale = 0.0f;
	u32 padX = 0, padY = 0;	// the texture's texel of the buffer's (0, 0) (a copy's seam padding)
	u32 rows = 0;
	u32 texWidth = 0;
	u32 used = 0;
	std::vector<u8> valid;
	std::vector<u8> px;
	u32 changes = 0;		// times rows were dropped
	// a read back started before it is needed (FBDrawn_Leave) into a pixel buffer, taken by the next read if
	// no rows were dropped since (changes == startedAt). started stays set until a read wants rows that are not
	// valid: a buffer whose last early read back was not used gets no other one
	PixelReadBuffer * pbo = nullptr;
	size_t pboBytes = 0;
	bool started = false;
	u32 startedAt = 0;
	u32 readY0 = 0, readY1 = 0;	// the rows it reads: those drawn over since the last read back
};
const u32 kCaches = 8;
Cache s_caches[kCaches];
u32 s_cacheUse = 0;

// Rectangles of two constant colours (FBDrawn_NoteRect) whose rows nothing has drawn over since: pixels
// [x0, x1) x [y0, y1). Which of the two colours a pixel gets depends on the texture, the geometry and the resolution
// (key), not on the colours: it is read back once per key and kept (s_shapes), and the pixels follow from it.
struct FlatRect {
	const FrameBuffer * buffer = nullptr;
	const CachedTexture * texture = nullptr;
	u32 address = 0;
	u32 width = 0;
	f32 scale = 0.0f;
	u32 x0 = 0, y0 = 0, x1 = 0, y1 = 0;
	u8 colors[2][4] = {};
	std::vector<u32> key;
	std::vector<u8> px;		// RGBA8; empty: the key's shape is not known yet
};
struct FlatShape {
	std::vector<u32> key;
	std::vector<u8> which;	// 0 or 1 per pixel
};
const u32 kFlatRects = 16;
const u32 kFlatShapes = 32;
const u32 kFlatPixels = 256;	// a whole palette
const u32 kFlatTexels = 1024;
std::vector<FlatRect> s_flat;
std::vector<FlatShape> s_shapes;
FlatRect s_flatNew;		// the rectangle just drawn (buffer nullptr: none)

bool s_allowed = true;		// FBDrawn_Allow

bool _on()
{
	return s_allowed && FBSplit_Enabled() && !g_fbLight;
}

void _dropFlat(const FrameBuffer * _pBuffer, s32 _y0, s32 _y1)
{
	s_flat.erase(std::remove_if(s_flat.begin(), s_flat.end(), [&](const FlatRect & _r) {
		return _r.buffer == _pBuffer && static_cast<s32>(_r.y0) < _y1 && static_cast<s32>(_r.y1) > _y0;
	}), s_flat.end());
}

FlatRect * _findFlat(const FrameBuffer * _pBuffer, u32 _x0, u32 _y0, u32 _x1, u32 _y1)
{
	for (FlatRect & r : s_flat)
		if (r.buffer == _pBuffer && r.texture == _pBuffer->m_pTexture && r.address == _pBuffer->m_startAddress &&
			r.width == _pBuffer->m_width && r.scale == _pBuffer->m_scale &&
			r.x0 <= _x0 && r.x1 >= _x1 && r.y0 <= _y0 && r.y1 >= _y1)
			return &r;
	return nullptr;
}

// the rectangle's pixels, when its key's shape is known
void _fillFlat(FlatRect & _r)
{
	for (const FlatShape & s : s_shapes)
		if (s.key == _r.key) {
			_r.px.resize(s.which.size() * 4);
			for (size_t i = 0; i < s.which.size(); ++i)
				std::memcpy(&_r.px[i * 4], _r.colors[s.which[i]], 4);
			return;
		}
}

// _px: the buffer's rows from 0 on, _texWidth apart, read back with the rectangle on top. Keeps its shape when every
// pixel is one of its two colours
void _learnFlat(const FlatRect & _r, const u8 * _px, u32 _texWidth)
{
	if (std::memcmp(_r.colors[0], _r.colors[1], 4) == 0)
		return;
	FlatShape s;
	for (u32 y = _r.y0; y < _r.y1; ++y)
		for (u32 x = _r.x0; x < _r.x1; ++x) {
			const u8 * c = _px + (static_cast<size_t>(y) * _texWidth + x) * 4;
			const bool one = std::memcmp(c, _r.colors[1], 4) == 0;
			if (!one && std::memcmp(c, _r.colors[0], 4) != 0)
				return;
			s.which.push_back(one ? 1 : 0);
		}
	s.key = _r.key;
	if (s_shapes.size() >= kFlatShapes)
		s_shapes.erase(s_shapes.begin());
	s_shapes.push_back(std::move(s));
}

bool _whole(f32 _v)
{
	return _v == std::floor(_v);
}

// an 8-bit colour as the frame buffer stores it; false when a value lies between two
bool _color8(const gDPInfo::Color & _c, u8 (&_out)[4])
{
	const f32 v[3] = { _c.r * 255.0f, _c.g * 255.0f, _c.b * 255.0f };
	for (u32 i = 0; i < 3; ++i) {
		const f32 n = std::floor(v[i] + 0.5f);
		if (n < 0.0f || n > 255.0f || std::fabs(v[i] - n) > 0.01f)
			return false;
		_out[i] = static_cast<u8>(n);
	}
	_out[3] = 255;
	return true;
}

// rows [0, _rows) of _pBuffer at native size into its colour fb texture, nearest: each native texel takes the
// upscaled pixel at its centre (a palette must not blend neighbours). Its framebuffer is the read framebuffer after
bool _blitNative(FrameBuffer * _pBuffer, u32 _rows, u32 _padX, u32 _padY)
{
	GraphicsDrawer & drawer = dwnd().getDrawer();
	if (drawer.isTexrectDrawerMode())
		drawer.flush();

	ObjectHandle src = _pBuffer->m_FBO;
	if (config.video.multisampling != 0) {
		_pBuffer->resolveMultisampledTexture(true);
		src = _pBuffer->m_resolveFBO;
	}
	const float scale = _pBuffer->m_scale;
	const u32 width = _pBuffer->m_width;
	Context::BlitFramebuffersParams p;
	p.readBuffer = src;
	p.drawBuffer = _pBuffer->getColorFbFbo();
	p.srcX0 = static_cast<s32>(std::lround(_padX * scale));
	p.srcX1 = static_cast<s32>(std::lround((width + _padX) * scale));
	p.srcY0 = static_cast<s32>(std::lround(_padY * scale));
	p.srcY1 = static_cast<s32>(std::lround((_rows + _padY) * scale));
	p.dstX0 = 0;
	p.dstX1 = static_cast<s32>(width);
	p.dstY0 = 0;
	p.dstY1 = static_cast<s32>(_rows);
	p.mask = blitMask::COLOR_BUFFER;
	p.filter = textureParameters::FILTER_NEAREST;
	if (!gfxContext.blitFramebuffers(p))
		return false;
	gfxContext.bindFramebuffer(bufferTarget::READ_FRAMEBUFFER, _pBuffer->getColorFbFbo());
	return true;
}

void _restoreBuffers()
{
	gfxContext.bindFramebuffer(bufferTarget::READ_FRAMEBUFFER, ObjectHandle::defaultFramebuffer);
	frameBufferList().setCurrentDrawBuffer();
	gDP.changed |= CHANGED_SCISSOR;
}

// an early read back gives what FrameBuffer::readPixels gives: RGBA8 rows, texture width apart
bool _earlyFormat(const FramebufferTextureFormats & _f)
{
	return !Context::EglImage && _f.colorType != datatype::FLOAT && _f.colorFormatBytes == 4;
}

// _c's early read back as its rows, when nothing dropped rows since it started
bool _takeEarly(Cache & _c)
{
	if (!_c.started)
		return false;
	_c.started = false;
	if (_c.startedAt != _c.changes || _c.pbo == nullptr)
		return false;
	const size_t rowBytes = static_cast<size_t>(_c.texWidth) * 4;
	const size_t bytes = rowBytes * (_c.readY1 - _c.readY0);
	bool ok = false;
	{
		PixelBufferBinder<PixelReadBuffer> binder(_c.pbo);
		const void * px = _c.pbo->getDataRange(0, static_cast<u32>(bytes));
		if (px != nullptr) {
			std::memcpy(_c.px.data() + rowBytes * _c.readY0, px, bytes);
			_c.pbo->closeReadBuffer();
			ok = true;
		}
	}
	if (ok)
		std::memset(_c.valid.data() + _c.readY0, 1, _c.readY1 - _c.readY0);
	return ok;
}

// rows [_y0, _y1) of _pBuffer at native size, RGBA8 rows of _texWidth texels (nullptr: none). Read backs stall
// until the GPU has drawn everything before them, so a buffer is read whole and kept until something draws over
// the rows asked for. _padX/_padY: where the buffer's texel (0, 0) is in its texture (a frame buffer copy's
// seam padding)
const u8 * _readBack(FrameBuffer * _pBuffer, u32 _y0, u32 _y1, u32 & _texWidth, u32 _padX = 0, u32 _padY = 0)
{
	CachedTexture * dst = _pBuffer->getColorFbTexture();
	if (dst == nullptr || _pBuffer->m_pTexture == nullptr || _y0 >= _y1)
		return nullptr;
	u32 rows = std::min<u32>(dst->height, std::max<u32>(_pBuffer->m_height, _y1));
	if (_y1 > rows || _pBuffer->m_width > dst->width)
		return nullptr;
	Cache * c = nullptr;
	for (Cache & e : s_caches)
		if (e.buffer == _pBuffer && e.texture == _pBuffer->m_pTexture && e.address == _pBuffer->m_startAddress &&
			e.width == _pBuffer->m_width && e.scale == _pBuffer->m_scale && e.padX == _padX && e.padY == _padY &&
			e.texWidth == dst->width && _y1 <= e.rows)
			c = &e;
	if (c != nullptr) {
		bool valid = true;
		for (u32 y = _y0; y < _y1 && valid; ++y)
			valid = c->valid[y] != 0;
		if (valid || _takeEarly(*c)) {
			c->used = ++s_cacheUse;
			_texWidth = c->texWidth;
			return c->px.data();
		}
		// read again whole: the same texels as a first read back, at any scale
		rows = c->rows;
	} else {
		c = &s_caches[0];
		for (Cache & e : s_caches)
			if (e.used < c->used)
				c = &e;
		c->buffer = nullptr;
		c->started = false;
	}

	const u32 width = _pBuffer->m_width;
	bool ok = false;
	if (_blitNative(_pBuffer, rows, _padX, _padY)) {
		const u8 * px = _pBuffer->readPixels(0, 0, dst->width, rows, _pBuffer->m_size, true);
		if (px != nullptr) {
			const size_t rowBytes = static_cast<size_t>(dst->width) * 4;
			if (c->buffer == nullptr) {
				c->buffer = _pBuffer;
				c->texture = _pBuffer->m_pTexture;
				c->address = _pBuffer->m_startAddress;
				c->width = width;
				c->scale = _pBuffer->m_scale;
				c->padX = _padX; c->padY = _padY;
				c->rows = rows;
				c->texWidth = dst->width;
				c->valid.assign(rows, 0);
				c->px.resize(rows * rowBytes);
			}
			std::memcpy(c->px.data(), px, rows * rowBytes);
			std::memset(c->valid.data(), 1, rows);
			c->used = ++s_cacheUse;
			ok = true;
		}
		_pBuffer->cleanUp();
	}
	if (!ok)
		c->buffer = nullptr;
	_restoreBuffers();
	if (!ok)
		return nullptr;
	_texWidth = c->texWidth;
	return c->px.data();
}

} // namespace

void FBDrawn_ForgetRows(const FrameBuffer * _pBuffer, s32 _y0, s32 _y1)
{
	if (_pBuffer == nullptr)
		return;
	FBLoadMap_NoteWrite();
	if (!s_flat.empty())
		_dropFlat(_pBuffer, _y0, _y1);
	for (Cache & e : s_caches) {
		if (e.buffer != _pBuffer)
			continue;
		const s32 y0 = std::max(0, _y0);
		const s32 y1 = std::min(static_cast<s32>(e.rows), _y1);
		if (y1 > y0) {
			std::memset(e.valid.data() + y0, 0, y1 - y0);
			++e.changes;
		}
	}
}

void FBDrawn_ForgetDrawn(const FrameBuffer * _pBuffer, f32 _maxY)
{
	FBDrawn_ForgetRows(_pBuffer, static_cast<s32>(std::floor(gDP.scissor.uly)),
		static_cast<s32>(std::ceil(std::min(gDP.scissor.lry, _maxY))));
}

void FBDrawn_Forget(const FrameBuffer * _pBuffer)
{
	FBLoadMap_NoteWrite();
	if (!s_flat.empty())
		_dropFlat(_pBuffer, 0, 0x7FFFFFFF);
	for (Cache & e : s_caches)
		if (e.buffer == _pBuffer) {
			e.buffer = nullptr;
			e.started = false;
		}
}

void FBDrawn_Leave(FrameBuffer * _pBuffer)
{
	// not in hidden (rollback) frames: their reads seldom follow, and a started read back costs as much as a read
	if (_pBuffer == nullptr || g_fbSplitDrop || FBSplit_Hidden() || !_on())
		return;
	// the next load is likely one of a rectangle that is known
	for (const FlatRect & r : s_flat)
		if (r.buffer == _pBuffer && !r.px.empty())
			return;
	for (Cache & e : s_caches) {
		if (e.buffer != _pBuffer || e.started || e.texture != _pBuffer->m_pTexture || e.address != _pBuffer->m_startAddress ||
			e.width != _pBuffer->m_width || e.scale != _pBuffer->m_scale)
			continue;
		// the rows from the first to the last one drawn over since the last read back; the rest are still what
		// the whole buffer's blit gives
		const auto first = std::find(e.valid.begin(), e.valid.end(), 0);
		if (first == e.valid.end())
			continue;	// not drawn over since it was read
		const u32 y0 = static_cast<u32>(first - e.valid.begin());
		u32 y1 = e.rows;
		while (e.valid[y1 - 1] != 0)
			--y1;
		const FramebufferTextureFormats & f = gfxContext.getFramebufferTextureFormats();
		CachedTexture * dst = _pBuffer->getColorFbTexture();
		if (!_earlyFormat(f) || dst == nullptr || dst->width != e.texWidth || e.rows > dst->height)
			continue;
		const size_t bytes = static_cast<size_t>(e.texWidth) * 4 * e.rows;
		if (e.pbo == nullptr || e.pboBytes < bytes) {
			delete e.pbo;
			e.pbo = gfxContext.createPixelReadBuffer(bytes);
			e.pboBytes = e.pbo != nullptr ? bytes : 0;
			if (e.pbo == nullptr)
				continue;	// no pixel buffers (GLES 2): reads wait for the GPU
		}
		if (_blitNative(_pBuffer, e.rows, e.padX, e.padY)) {
			PixelBufferBinder<PixelReadBuffer> binder(e.pbo);
			e.pbo->readPixels(0, static_cast<s32>(y0), e.texWidth, y1 - y0, f.colorFormat, f.colorType);
			e.started = true;
			e.startedAt = e.changes;
			e.readY0 = y0;
			e.readY1 = y1;
		}
		_restoreBuffers();
	}
}

void FBDrawn_Destroy()
{
	for (Cache & e : s_caches) {
		delete e.pbo;
		e = Cache();
	}
	s_ov.on = false;
	s_flat.clear();
	s_shapes.clear();
	s_flatNew.buffer = nullptr;
	g_fbDrawnRects = false;
}

void FBDrawn_NoteRect(const FrameBuffer * _pBuffer, f32 _ulx, f32 _uly, f32 _lrx, f32 _lry, s16 _s, s16 _t, f32 _dsdx, f32 _dtdy)
{
	s_flatNew.buffer = nullptr;
	if (_pBuffer == nullptr || _pBuffer->m_isMainBuffer || _pBuffer->m_isDepthBuffer || _pBuffer->m_size != G_IM_SIZ_16b ||
		_pBuffer->m_startAddress == gDP.depthImageAddress || _pBuffer->m_originX != 0 || _pBuffer->m_originY != 0)
		return;

	// nothing but the combiner decides the pixels: no blend, test, dither, noise, key or texture filter
	const gDPInfo::OtherMode & om = gDP.otherMode;
	const bool opaque = om.forceBlender == 0 ? om.c1_m1a == 0 :
		om.c1_m1a == 0 && om.c1_m1b == 3 && om.c1_m2a == 0 && om.c1_m2b == 2;
	if (!opaque || om.cycleType != G_CYC_1CYCLE || om.textureFilter != G_TF_POINT || om.alphaCompare != 0 ||
		om.depthCompare != 0 || om.depthUpdate != 0 || om.cvgXAlpha != 0 || om.alphaCvgSel != 0 || om.cvgDest == 3 ||
		om.colorDither != G_CD_DISABLE || om.alphaDither != G_AD_DISABLE || om.combineKey != 0 || om.convert_one != 0 ||
		om.bi_lerp0 == 0)
		return;
	// (A - B) * TEXEL0_ALPHA + B with an alpha of 1, A and B the primitive or environment colour: exactly A where the
	// texel's alpha is 1 and B where it is 0
	const gDPCombine & cc = gDP.combine;
	const u32 kPrim = 3, kEnv = 5;
	if ((cc.saRGB1 != kPrim && cc.saRGB1 != kEnv) || (cc.aRGB1 != kPrim && cc.aRGB1 != kEnv) || cc.sbRGB1 != cc.aRGB1 ||
		cc.mRGB1 != 8 || cc.mA1 != 7 || cc.aA1 != 6)
		return;
	if (config.generalEmulation.enableInaccurateTextureCoordinates != 0 || config.generalEmulation.enableLegacyBlending != 0 ||
		config.graphics2D.enableNativeResTexrects != 0 || config.graphics2D.enableTexCoordBounds != 0 ||
		config.frameBufferEmulation.N64DepthCompare != Config::dcDisable ||
		(config.generalEmulation.hacks & (hack_RE2 | hack_blastCorps | hack_LoadDepthTextures)) != 0 || dwnd().isAdjustScreen() ||
		!_earlyFormat(gfxContext.getFramebufferTextureFormats()) ||
		// native resolution moves the rectangle by half a pixel: its edges go through pixel centres
		(config.frameBufferEmulation.nativeResFactor == 1 && config.video.multisampling == 0))
		return;

	// Whole native pixels, and the read back's pixel inside the rectangle and the scissor: _blitNative takes the one at
	// the native pixel's centre, which below scale 2 the scissor's rounding can miss. At other than whole scales that
	// pixel can depend on the number of rows read (not its texel, when each row is a texel's), or lie on an edge.
	const f32 x0 = std::max(_ulx, gDP.scissor.ulx), y0 = std::max(_uly, gDP.scissor.uly);
	const f32 x1 = std::min({ _lrx, gDP.scissor.lrx, static_cast<f32>(_pBuffer->m_width) });
	const f32 y1 = std::min(_lry, gDP.scissor.lry);
	const f32 scale = _pBuffer->m_scale;
	if (_ulx < 0.0f || _uly < 0.0f || x1 <= x0 || y1 <= y0 || (x1 - x0) * (y1 - y0) > static_cast<f32>(kFlatPixels) ||
		!_whole(_ulx) || !_whole(_uly) || !_whole(x0) || !_whole(y0) || !_whole(x1) || !_whole(y1) || (scale != 1.0f && scale < 2.0f) ||
		(!_whole(scale) && (config.video.multisampling != 0 || _dtdy != 1.0f || (_t & 31) != 0)))
		return;

	const gDPTile * tile = gSP.textureTile[0];
	const CachedTexture * tex = textureCache().current[0];
	if (tile == nullptr || tex == nullptr || tile->textureMode != TEXTUREMODE_NORMAL || tex->frameBufferTexture != CachedTexture::fbNone ||
		tex->bHDTexture || tex->max_level != 0 || tile->frameBufferAddress != 0 || u32(tex->width) * tex->height > kFlatTexels ||
		tile->size == G_IM_SIZ_32b || tile->format == G_IM_FMT_YUV || tile->format > G_IM_FMT_I)
		return;

	FlatRect & r = s_flatNew;
	if (!_color8(cc.aRGB1 == kPrim ? gDP.primColor : gDP.envColor, r.colors[0]) ||
		!_color8(cc.saRGB1 == kPrim ? gDP.primColor : gDP.envColor, r.colors[1]))
		return;

	// everything the vertices, the scissor and the texture coordinates come from, then the texels' alphas
	const auto bits = [](f32 _v) { u32 v; std::memcpy(&v, &_v, 4); return v; };
	r.key.assign({ bits(_ulx), bits(_uly), bits(_lrx), bits(_lry), bits(x0), bits(y0), bits(x1), bits(y1),
		u32(u16(_s)), u32(u16(_t)), bits(_dsdx), bits(_dtdy), om.texturePersp, _pBuffer->m_width, bits(scale),
		config.frameBufferEmulation.nativeResFactor, u32(config.video.multisampling),
		bits(tile->fuls), bits(tile->fult), tile->uls, tile->ult, tile->lrs, tile->lrt, tile->masks, tile->maskt, tile->cms, tile->cmt,
		tile->shifts, tile->shiftt, tex->width, tex->height, bits(tex->offsetS), bits(tex->offsetT) });
	u32 word = 0, n = 0;
	for (u32 y = 0; y < tex->height; ++y)
		for (u32 x = 0; x < tex->width; ++x) {
			const u32 alpha = textureCache().texel(0, x, y) >> 24;
			if (alpha != 0 && alpha != 0xFF)
				return;
			word = (word << 1) | (alpha & 1);
			if (++n % 32 == 0)
				r.key.push_back(word);
		}
	r.key.push_back(word);
	r.buffer = _pBuffer;
	r.texture = _pBuffer->m_pTexture;
	r.address = _pBuffer->m_startAddress;
	r.width = _pBuffer->m_width;
	r.scale = _pBuffer->m_scale;
	r.x0 = static_cast<u32>(x0); r.y0 = static_cast<u32>(y0);
	r.x1 = static_cast<u32>(x1); r.y1 = static_cast<u32>(y1);
	r.px.clear();
	_fillFlat(r);
}

void FBDrawn_Allow(bool _on)
{
	s_allowed = _on;
}

void FBDrawn_NoteDraw(FrameBuffer * _pBuffer, f32 _maxY)
{
	if (s_flatNew.buffer != nullptr) {
		if (s_flatNew.buffer == _pBuffer) {
			if (s_flat.size() >= kFlatRects)
				s_flat.erase(s_flat.begin());
			s_flat.push_back(s_flatNew);
		}
		s_flatNew.buffer = nullptr;
	}
	if (_pBuffer == nullptr || _pBuffer->m_isMainBuffer || !_on())
		return;
	const s32 x0 = std::max(0, static_cast<s32>(std::floor(gDP.scissor.ulx)));
	const s32 y0 = std::max(0, static_cast<s32>(std::floor(gDP.scissor.uly)));
	const s32 x1 = std::min(static_cast<s32>(_pBuffer->m_width), static_cast<s32>(std::ceil(gDP.scissor.lrx)));
	const s32 y1 = std::min(static_cast<s32>(std::ceil(gDP.scissor.lry)), static_cast<s32>(std::ceil(_maxY)));
	if (x1 <= x0 || y1 <= y0)
		return;
	const u32 frame = FBSplit_Frame();
	const u32 serial = FBSplit_CallSerial();
	FrameBuffer & b = *_pBuffer;
	// this call's box: only its draws are newer than every CPU write
	if (b.m_drnFrame != frame || b.m_drnX1 == 0 || b.m_drnSerial != serial) {
		b.m_drnSX0 = static_cast<u16>(x0); b.m_drnSY0 = static_cast<u16>(y0);
		b.m_drnSX1 = static_cast<u16>(x1); b.m_drnSY1 = static_cast<u16>(y1);
	} else {
		b.m_drnSX0 = static_cast<u16>(std::min<s32>(b.m_drnSX0, x0));
		b.m_drnSY0 = static_cast<u16>(std::min<s32>(b.m_drnSY0, y0));
		b.m_drnSX1 = static_cast<u16>(std::max<s32>(b.m_drnSX1, x1));
		b.m_drnSY1 = static_cast<u16>(std::max<s32>(b.m_drnSY1, y1));
	}
	if (b.m_drnFrame != frame || b.m_drnX1 == 0) {
		b.m_drnX0 = static_cast<u16>(x0); b.m_drnY0 = static_cast<u16>(y0);
		b.m_drnX1 = static_cast<u16>(x1); b.m_drnY1 = static_cast<u16>(y1);
	} else {
		b.m_drnX0 = static_cast<u16>(std::min<s32>(b.m_drnX0, x0));
		b.m_drnY0 = static_cast<u16>(std::min<s32>(b.m_drnY0, y0));
		b.m_drnX1 = static_cast<u16>(std::max<s32>(b.m_drnX1, x1));
		b.m_drnY1 = static_cast<u16>(std::max<s32>(b.m_drnY1, y1));
	}
	b.m_drnFrame = frame;
	b.m_drnSerial = serial;
	s_drawFrame = frame;
}

void FBDrawn_Begin(u32 _address, u32 _bytes)
{
	s_ov.on = false;
	// a re-run (rollback) list whose colour image is a main buffer: its draws never reach the GPU
	if (s_drawFrame != FBSplit_Frame() || _bytes == 0 || g_fbSplitDrop || !FBSplit_Active() || !_on())
		return;
	FrameBuffer * pBuffer = frameBufferList().findBuffer(_address);
	if (pBuffer == nullptr || pBuffer->m_drnFrame != FBSplit_Frame() || pBuffer->m_drnX1 == 0)
		return;
	FrameBuffer & b = *pBuffer;
	if (b.m_isDepthBuffer || b.m_startAddress == gDP.depthImageAddress || b.m_size < G_IM_SIZ_16b ||
		b.m_isMainBuffer || FBSplit_IsMain(b.m_startAddress, b.m_width, b.m_size))
		return;
	const u32 psz = b.m_size == G_IM_SIZ_32b ? 4 : 2;
	const u32 stride = b.m_width * psz;
	if (stride == 0)
		return;
	const u32 bufEnd = b.m_startAddress + stride * std::max<u32>(b.m_height, 1);
	const u32 end = std::min(_address + _bytes, bufEnd);
	if (end <= _address)
		return;
	const u32 off0 = _address - b.m_startAddress;
	const u32 off1 = end - b.m_startAddress;
	const u32 ya = off0 / stride, yb = (off1 - 1) / stride;
	const u32 y0 = std::max<u32>(ya, b.m_drnY0), y1 = std::min<u32>(yb + 1, b.m_drnY1);
	u32 x0 = b.m_drnX0, x1 = b.m_drnX1;
	if (ya == yb) {
		x0 = std::max<u32>(x0, (off0 % stride) / psz);
		x1 = std::min<u32>(x1, ((off1 - 1) % stride) / psz + 1);
	}
	if (y0 >= y1 || x0 >= x1)
		return;
	// which bytes the chip's pixels are newer than RDRAM's: those in this call's draws' box (the CPU does
	// not run during a call), and in the frame's box the texels whose RDRAM bytes still equal the buffer's
	// reference (FBByteCmp.h; none without one). A CPU write after the last chip draw wins
	const bool thisCall = b.m_drnSerial == FBSplit_CallSerial() && b.m_drnSX1 != 0;
	// no byte compare when this call's box holds the whole load
	const bool allInCall = thisCall && b.m_drnSX0 <= x0 && b.m_drnSX1 >= x1 && b.m_drnSY0 <= y0 && b.m_drnSY1 >= y1;
	const bool bytes = FBBc_Has(pBuffer);
	bool anyClean = false;
	if (bytes && !allInCall)
		for (u32 y = y0; y < y1 && !anyClean; ++y)
			for (u32 x = x0; x < x1 && !anyClean; ++x) {
				const u32 at = b.m_startAddress + y * stride + x * psz;
				anyClean = at >= _address && at + psz <= _address + _bytes && FBBc_TexelSame(pBuffer, at, psz);
			}
	const bool inCall = thisCall && b.m_drnSX0 < x1 && b.m_drnSX1 > x0 && b.m_drnSY0 < y1 && b.m_drnSY1 > y0;
	if (!anyClean && !inCall)
		return;
	const auto fromChip = [&](u32 _x, u32 _y, u32 _at) -> bool {
		if (thisCall && _x >= b.m_drnSX0 && _x < b.m_drnSX1 && _y >= b.m_drnSY0 && _y < b.m_drnSY1)
			return true;
		return bytes && FBBc_TexelSame(pBuffer, _at, psz);
	};

	// px: RGBA8 rows of texWidth texels from the buffer's (pxX, pxY)
	u32 texWidth = 0, pxX = 0, pxY = 0;
	const u8 * px = nullptr;
	FlatRect * flat = g_fbDrawnRects ? _findFlat(pBuffer, x0, y0, x1, y1) : nullptr;
	if (flat != nullptr && flat->px.empty())
		_fillFlat(*flat);	// its shape may have been learned since
	if (flat != nullptr && !flat->px.empty()) {
		px = flat->px.data();
		texWidth = flat->x1 - flat->x0;
		pxX = flat->x0;
		pxY = flat->y0;
	} else {
		px = _readBack(pBuffer, y0, y1, texWidth);
		if ((x1 - x0) * (y1 - y0) <= kFlatPixels)
			g_fbDrawnRects = true;
		if (flat != nullptr && px != nullptr && flat->y0 >= y0 && flat->y1 <= y1) {
			_learnFlat(*flat, px, texWidth);
			_fillFlat(*flat);
		}
	}
	if (px == nullptr)
		return;

	s_ov.start = _address;
	s_ov.bytes.assign(_bytes, 0);
	s_ov.mask.assign(_bytes, 0);
	bool any = false;
	for (u32 y = y0; y < y1; ++y) {
		const u8 * row = px + (y - pxY) * texWidth * 4;
		for (u32 x = x0; x < x1; ++x) {
			const u32 at = b.m_startAddress + y * stride + x * psz;
			if (at < _address || at + psz > _address + _bytes || !fromChip(x, y, at))
				continue;
			const u8 * c = row + (x - pxX) * 4;
			const u32 o = at - _address;
			if (psz == 2) {
				// as ColorBufferToRDRAM converts, without its dithering: a palette's entries must stay exact
				const u16 v = static_cast<u16>(((c[0] >> 3) << 11) | ((c[1] >> 3) << 6) | ((c[2] >> 3) << 1) | (c[3] == 0 ? 0 : 1));
				s_ov.bytes[o] = static_cast<u8>(v >> 8);
				s_ov.bytes[o + 1] = static_cast<u8>(v & 0xFF);
			} else {
				s_ov.bytes[o] = c[0]; s_ov.bytes[o + 1] = c[1]; s_ov.bytes[o + 2] = c[2]; s_ov.bytes[o + 3] = c[3];
			}
			std::memset(&s_ov.mask[o], 1, psz);
			any = true;
		}
	}
	s_ov.on = any;
}

// RMG-K exact load mapping (FBLoadMap.h): a load a frame buffer (or a copy of one) served, whose TMEM is decoded
// after all: every texel of _b in [_address, _address + _bytes) is read back at native size, as the console's RDRAM
// would hold it. Not in a re-run (its draws never reach the GPU), not for 8-bit buffers or depth images
bool FBDrawn_BeginNative(FrameBuffer * _b, u32 _padX, u32 _padY, u32 _address, u32 _bytes)
{
	s_ov.on = false;
	if (_b == nullptr || _bytes == 0 || g_fbSplitDrop || _b->m_size < G_IM_SIZ_16b || _b->m_isDepthBuffer ||
		_b->m_startAddress == gDP.depthImageAddress || _b->m_pTexture == nullptr || (config.video.multisampling != 0 && _b->m_lockCopy))
		return false;
	FrameBuffer & b = *_b;
	const u32 psz = b.m_size == G_IM_SIZ_32b ? 4 : 2;
	const u32 stride = b.m_width * psz;
	if (stride == 0 || _address < b.m_startAddress)
		return false;
	const u32 rowsHeld = b.m_lockCopy ? b.m_height : std::max<u32>(b.m_height, 1);
	const u32 bufEnd = b.m_startAddress + stride * rowsHeld;
	const u32 end = std::min(_address + _bytes, bufEnd);
	if (end <= _address)
		return false;
	const u32 off0 = _address - b.m_startAddress, off1 = end - b.m_startAddress;
	const u32 y0 = off0 / stride, y1 = (off1 - 1) / stride + 1;
	u32 x0 = 0, x1 = b.m_width;
	if (y1 == y0 + 1) {
		x0 = (off0 % stride) / psz;
		x1 = ((off1 - 1) % stride) / psz + 1;
	}
	u32 texWidth = 0;
	const u8 * px = _readBack(_b, y0, y1, texWidth, _padX, _padY);
	if (px == nullptr)
		return false;
	s_ov.start = _address;
	s_ov.bytes.assign(_bytes, 0);
	s_ov.mask.assign(_bytes, 0);
	bool any = false;
	for (u32 y = y0; y < y1; ++y) {
		const u8 * row = px + y * texWidth * 4;
		for (u32 x = x0; x < x1; ++x) {
			const u32 at = b.m_startAddress + y * stride + x * psz;
			if (at < _address || at + psz > _address + _bytes)
				continue;
			const u8 * c = row + x * 4;
			const u32 o = at - _address;
			if (psz == 2) {
				const u16 v = static_cast<u16>(((c[0] >> 3) << 11) | ((c[1] >> 3) << 6) | ((c[2] >> 3) << 1) | (c[3] == 0 ? 0 : 1));
				s_ov.bytes[o] = static_cast<u8>(v >> 8);
				s_ov.bytes[o + 1] = static_cast<u8>(v & 0xFF);
			} else {
				s_ov.bytes[o] = c[0]; s_ov.bytes[o + 1] = c[1]; s_ov.bytes[o + 2] = c[2]; s_ov.bytes[o + 3] = c[3];
			}
			std::memset(&s_ov.mask[o], 1, psz);
			any = true;
		}
	}
	s_ov.on = any;
	return any;
}

void FBDrawn_End()
{
	s_ov.on = false;
}

bool FBDrawn_Meets(u32 _address, u32 _bytes)
{
	return s_ov.on && _address < s_ov.start + s_ov.bytes.size() && _address + _bytes > s_ov.start;
}

void FBDrawn_Patch(u8 * _view, u32 _base, u32 _stop)
{
	if (!s_ov.on)
		return;
	const u32 from = std::max(_base, s_ov.start);
	const u32 to = std::min<u32>(_stop, s_ov.start + static_cast<u32>(s_ov.bytes.size()));
	for (u32 at = from; at < to; ++at) {
		const u32 o = at - s_ov.start;
		if (s_ov.mask[o] != 0)
			_view[(at - _base) ^ 3] = s_ov.bytes[o];	// RDRAM keeps bytes in 32-bit words, swapped
	}
}
