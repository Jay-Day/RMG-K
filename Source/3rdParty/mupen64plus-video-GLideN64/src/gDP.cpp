#include <assert.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include "GLideN64.h"
#include "N64.h"
#include "GBI.h"
#include "RSP.h"
#include "RDP.h"
#include "gDP.h"
#include "gSP.h"
#include "Types.h"
#include "DebugDump.h"
#include "convert.h"
#include "CRC.h"
#include "FrameBuffer.h"
#include "DepthBuffer.h"
#include "FrameBufferInfo.h"
#include "TextureFilterHandler.h"
#include "VI.h"
#include "Config.h"
#include "Combiner.h"
#include "Performance.h"
#include "DisplayWindow.h"
#include "FrameBufferSplit.h"
#include "FrameBufferLight.h"
#include "FBByteCmp.h"
#include "FBProv.h"
#include "FBDrawnRead.h"
#include "FBLoadMap.h"
#include <Graphics/Context.h>
#include <vector>
#include <cstring>

// Lockstep (FrameBufferSplit.h): the bytes [_address, _address + _bytes) as the
// game sees them. RDRAM itself unless the range touches a page the core keeps
// inaccessible; then a copy that takes those pages from the core's shadow, so
// the load takes no fault. _address becomes the index into what is returned
// (same alignment within 8 bytes).
static const u8 * _lockView(u32 & _address, u32 _bytes);

// RMG-K drawn reads (FBDrawnRead.h): the view also holds what the chip drew there for the current load
static const u8 * _rdramView(u32 & _address, u32 _bytes)
{
	if (!FBDrawn_Meets(_address, _bytes))
		return _lockView(_address, _bytes);
	const u32 size = RDRAMSize + 1;
	const u32 orig = _address;
	const u32 base = orig & ~7u;
	const u32 stop = std::min<u32>(size, (orig + _bytes + 7) & ~7u);
	u32 at = orig;
	const u8 * src = _lockView(at, _bytes);
	static std::vector<u8> s_drawnView;
	s_drawnView.assign(stop - base + 8, 0);
	memcpy(s_drawnView.data(), src + at - (orig - base), stop - base);
	FBDrawn_Patch(s_drawnView.data(), base, stop);
	_address = orig - base;
	return s_drawnView.data();
}

static const u8 * _lockView(u32 & _address, u32 _bytes)
{
	const u32 size = RDRAMSize + 1;
	if (g_fbLockArmed == nullptr || _bytes == 0 || _address >= size)
		return RDRAM;
	const u32 end = std::min<u32>(size, _address + _bytes);
	bool armed = false;
	for (u32 page = _address >> 12; page <= ((end - 1) >> 12) && !armed; ++page)
		armed = page < g_fbLockPages && g_fbLockArmed[page] != 0;
	if (!armed)
		return RDRAM;
	static std::vector<u8> s_view;
	const u32 base = _address & ~7u;
	const u32 stop = std::min<u32>(size, (end + 7) & ~7u);
	s_view.assign(stop - base + 8, 0);
	for (u32 at = base; at < stop;) {
		const u32 page = at >> 12;
		const u32 n = std::min<u32>(((page + 1) << 12), stop) - at;
		const bool fromShadow = page < g_fbLockPages && g_fbLockArmed[page] != 0;
		memcpy(s_view.data() + (at - base), (fromShadow ? g_fbLockShadow : RDRAM) + at, n);
		at += n;
	}
	_address -= base;
	return s_view.data();
}

using namespace std;

gDPInfo gDP;

// angrylion's macro
#define SIGN(x, numb)	(((x) & ((1 << numb) - 1)) | -((x) & (1 << (numb - 1))))

bool isCurrentColorImageDepthImage()
{
	return (gDP.colorImage.address == gDP.depthImageAddress) ||
		(gDP.fillColor.color == DepthClearColor && gDP.otherMode.cycleType == G_CYC_FILL);
}

bool isDepthCompareEnabled()
{
	return gDP.otherMode.cycleType <= G_CYC_2CYCLE &&
		gDP.otherMode.depthCompare != 0 &&
		((gSP.geometryMode & G_ZBUFFER) || gDP.otherMode.depthSource == G_ZS_PRIM);
}

f32 calcShiftScaleS(const gDPTile & _tile, s16 * _s)
{
	if (_tile.shifts > 10) {
		const u32 shifts = 16 - _tile.shifts;
		if (_s != nullptr)
			*_s = static_cast<s16>(*_s << shifts);
		return static_cast<f32>(1 << shifts);
	} else if (_tile.shifts > 0) {
		const u32 shifts = _tile.shifts;
		if (_s != nullptr)
			*_s = static_cast<s16>(*_s >> shifts);
		return 1.0f / static_cast<f32>(1 << shifts);
	}
	return 1.0f;
}

f32 calcShiftScaleT(const gDPTile & _tile, s16 * _t)
{
	if (_tile.shiftt > 10) {
		const u32 shiftt = 16 - _tile.shiftt;
		if (_t != nullptr)
			*_t = static_cast<s16>(*_t << shiftt);
		return static_cast<f32>(1 << shiftt);
	} else if (_tile.shiftt > 0) {
		const u32 shiftt = _tile.shiftt;
		if (_t != nullptr)
			*_t = static_cast<s16>(*_t >> shiftt);
		return 1.0f / static_cast<f32>(1 << shiftt);
	}
	return 1.0f;
}

void gDPSetOtherMode( u32 mode0, u32 mode1 )
{
	gDP.otherMode.h = mode0;
	gDP.otherMode.l = mode1;

	gDP.changed |= CHANGED_RENDERMODE | CHANGED_CYCLETYPE | CHANGED_ALPHACOMPARE;

#ifdef DEBUG_DUMP
	DebugMsg( DEBUG_NORMAL, "gDPSetOtherMode( %s | %s | %s | %s | %s | %s | %s | %s | %s | %s | %s, %s | %s | %s%s%s%s%s | %s | %s%s%s );\n",
		AlphaDitherText[gDP.otherMode.alphaDither],
		ColorDitherText[gDP.otherMode.colorDither],
		CombineKeyText[gDP.otherMode.combineKey],
		TextureConvertText[gDP.otherMode.convert_one | (gDP.otherMode.bi_lerp1 << 1) | (gDP.otherMode.bi_lerp0 << 2)],
		TextureFilterText[gDP.otherMode.textureFilter],
		TextureLUTText[gDP.otherMode.textureLUT],
		TextureLODText[gDP.otherMode.textureLOD],
		TextureDetailText[gDP.otherMode.textureDetail],
		TexturePerspText[gDP.otherMode.texturePersp],
		CycleTypeText[gDP.otherMode.cycleType],
		PipelineModeText[gDP.otherMode.pipelineMode],
		AlphaCompareText[gDP.otherMode.alphaCompare],
		DepthSourceText[gDP.otherMode.depthSource],
		gDP.otherMode.AAEnable ? "AA_EN | " : "",
		gDP.otherMode.depthCompare ? "Z_CMP | " : "",
		gDP.otherMode.depthUpdate ? "Z_UPD | " : "",
		gDP.otherMode.imageRead ? "IM_RD | " : "",
		CvgDestText[gDP.otherMode.cvgDest],
		DepthModeText[gDP.otherMode.depthMode],
		gDP.otherMode.cvgXAlpha ? "CVG_X_ALPHA | " : "",
		gDP.otherMode.alphaCvgSel ? "ALPHA_CVG_SEL | " : "",
		gDP.otherMode.forceBlender ? "FORCE_BL" : "" );
#endif
}

void gDPSetPrimDepth( u16 z, u16 dz )
{
	gDP.primDepth.z = _FIXED2FLOAT(_SHIFTR(z, 0, 15), 15);
	gDP.primDepth.deltaZ = _FIXED2FLOAT(_SHIFTR(dz, 0, 15), 15);
	DebugMsg( DEBUG_NORMAL, "gDPSetPrimDepth( %f, %f );\n", gDP.primDepth.z, gDP.primDepth.deltaZ);
}

void gDPSetTexturePersp( u32 enable )
{
	gDP.otherMode.texturePersp = enable & 1;

#ifdef DEBUG_DUMP
	DebugMsg( DEBUG_NORMAL, "gDPSetTexturePersp( %s );\n", TexturePerspText[gDP.otherMode.texturePersp] );
#endif
}

void gDPSetTextureLUT( u32 mode )
{
	gDP.otherMode.textureLUT = mode & 3;

#ifdef DEBUG_DUMP
	DebugMsg( DEBUG_NORMAL, "gDPSetTextureLUT( %s );\n", TextureLUTText[gDP.otherMode.textureLUT] );
#endif
}

void gDPSetCombine( u32 muxs0, u32 muxs1 )
{
	gDP.combine.muxs0 = muxs0;
	gDP.combine.muxs1 = muxs1;

	gDP.changed |= CHANGED_COMBINE;

	DebugMsg(DEBUG_NORMAL, "gDPSetCombine\n");
#ifdef DEBUG_DUMP
	DebugMsg( DEBUG_NORMAL, "	%s, %s, %s, %s, %s, %s, %s, %s,\n",
		saRGBText[gDP.combine.saRGB0],
		sbRGBText[gDP.combine.sbRGB0],
		mRGBText[gDP.combine.mRGB0],
		aRGBText[gDP.combine.aRGB0],
		saAText[gDP.combine.saA0],
		sbAText[gDP.combine.sbA0],
		mAText[gDP.combine.mA0],
		aAText[gDP.combine.aA0] );

	DebugMsg( DEBUG_NORMAL, "	%s, %s, %s, %s, %s, %s, %s, %s );\n",
		saRGBText[gDP.combine.saRGB1],
		sbRGBText[gDP.combine.sbRGB1],
		mRGBText[gDP.combine.mRGB1],
		aRGBText[gDP.combine.aRGB1],
		saAText[gDP.combine.saA1],
		sbAText[gDP.combine.sbA1],
		mAText[gDP.combine.mA1],
		aAText[gDP.combine.aA1] );
#endif
}

void gDPSetColorImage( u32 format, u32 size, u32 width, u32 address )
{
	gDPSetColorImageAt(format, size, width, RSP_SegmentToPhysical(address));
}

void gDPSetColorImageAt(u32 format, u32 size, u32 width, u32 address)
{
	gDP.colorImage.format = format;
	gDP.colorImage.size = size;
	gDP.colorImage.width = width;
	gDP.colorImage.height = 0;
	gDP.colorImage.address = address;

	frameBufferList().saveBuffer(address, static_cast<u16>(format), static_cast<u16>(size), static_cast<u16>(width), false);
	if (!g_fbLight) {
		if (address != gDP.depthImageAddress && !FBSplit_IsMain(address, width, size))
			FBLight_NoteUse();
		FBSplit_OnColorImage(address, width, size);
	}

#ifdef DEBUG_DUMP
	DebugMsg( DEBUG_NORMAL, "gDPSetColorImage( %s, %s, %i, 0x%08X );\n",
		ImageFormatText[gDP.colorImage.format],
		ImageSizeText[gDP.colorImage.size],
		gDP.colorImage.width,
		gDP.colorImage.address );
#endif
}

void gDPSetTextureImage(u32 format, u32 size, u32 width, u32 address)
{
	gDP.textureImage.format = format;
	gDP.textureImage.size = size;
	gDP.textureImage.width = width;
	gDP.textureImage.address = RSP_SegmentToPhysical(address);
	gDP.textureImage.bpl = gDP.textureImage.width << gDP.textureImage.size >> 1;
	if (gSP.DMAOffsets.tex_offset != 0) {
		if (format == G_IM_FMT_RGBA) {
			u16 * t = reinterpret_cast<u16*>(RDRAM + gSP.DMAOffsets.tex_offset);
			gSP.DMAOffsets.tex_shift = t[gSP.DMAOffsets.tex_count ^ 1];
			gDP.textureImage.address += gSP.DMAOffsets.tex_shift;
		} else {
			gSP.DMAOffsets.tex_offset = 0;
			gSP.DMAOffsets.tex_shift = 0;
			gSP.DMAOffsets.tex_count = 0;
		}
	}
#ifdef DEBUG_DUMP
	DebugMsg( DEBUG_NORMAL, "gDPSetTextureImage( %s, %s, %i, 0x%08X );\n",
		ImageFormatText[gDP.textureImage.format],
		ImageSizeText[gDP.textureImage.size],
		gDP.textureImage.width,
		gDP.textureImage.address );
#endif
}

void gDPSetDepthImage( u32 address )
{
	gDPSetDepthImageAt(RSP_SegmentToPhysical(address));
}

void gDPSetDepthImageAt(u32 address)
{
	gDP.depthImageAddress = address;
	FBSplit_OnDepthImage(address);
	depthBufferList().saveBuffer(address);

	DebugMsg( DEBUG_NORMAL, "gDPSetDepthImage( 0x%08X );\n", gDP.depthImageAddress );
}

void gDPSetEnvColor( u32 r, u32 g, u32 b, u32 a )
{
	gDP.envColor.r = _FIXED2FLOATCOLOR( r, 8 );
	gDP.envColor.g = _FIXED2FLOATCOLOR( g, 8 );
	gDP.envColor.b = _FIXED2FLOATCOLOR( b, 8 );
	gDP.envColor.a = _FIXED2FLOATCOLOR( a, 8 );

	DebugMsg( DEBUG_NORMAL, "gDPSetEnvColor( %i, %i, %i, %i );\n", r, g, b, a );
}

void gDPSetBlendColor( u32 r, u32 g, u32 b, u32 a )
{
	gDP.blendColor.r = _FIXED2FLOATCOLOR( r, 8 );
	gDP.blendColor.g = _FIXED2FLOATCOLOR( g, 8 );
	gDP.blendColor.b = _FIXED2FLOATCOLOR( b, 8 );
	gDP.blendColor.a = _FIXED2FLOATCOLOR( a, 8 );

	gDP.changed |= CHANGED_BLENDCOLOR;

	DebugMsg( DEBUG_NORMAL, "gDPSetBlendColor( %i, %i, %i, %i );\n", r, g, b, a );
}

void gDPSetFogColor( u32 r, u32 g, u32 b, u32 a )
{
	gDP.fogColor.r = _FIXED2FLOATCOLOR( r, 8 );
	gDP.fogColor.g = _FIXED2FLOATCOLOR( g, 8 );
	gDP.fogColor.b = _FIXED2FLOATCOLOR( b, 8 );
	gDP.fogColor.a = _FIXED2FLOATCOLOR( a, 8 );

	gDP.changed |= CHANGED_FOGCOLOR;

	DebugMsg( DEBUG_NORMAL, "gDPSetFogColor( %i, %i, %i, %i );\n", r, g, b, a );
}

void gDPSetFillColor( u32 c )
{
	gDP.fillColor.color = c;
	gDP.fillColor.z = static_cast<f32>(_SHIFTR( c,  2, 14 ));
	gDP.fillColor.dz = static_cast<f32>(_SHIFTR( c, 0, 2 ));

	DebugMsg( DEBUG_NORMAL, "gDPSetFillColor( 0x%08X );\n", c );
}

static void getFillColor(u32 c, f32 _fillColor[4])
{
	if (gDP.colorImage.size < 3) {
		_fillColor[0] = _FIXED2FLOATCOLOR( _SHIFTR( c, 11, 5 ), 5 );
		_fillColor[1] = _FIXED2FLOATCOLOR( _SHIFTR( c,  6, 5 ), 5 );
		_fillColor[2] = _FIXED2FLOATCOLOR( _SHIFTR( c,  1, 5 ), 5 );
		_fillColor[3] = static_cast<f32>(_SHIFTR( c,  0, 1 ));
	} else {
		_fillColor[0] = _FIXED2FLOATCOLOR( _SHIFTR( c, 24, 8 ), 8 );
		_fillColor[1] = _FIXED2FLOATCOLOR( _SHIFTR( c, 16, 8 ), 8 );
		_fillColor[2] = _FIXED2FLOATCOLOR( _SHIFTR( c,  8, 8 ), 8 );
		_fillColor[3] = _FIXED2FLOATCOLOR( _SHIFTR( c,  0, 8 ), 8 );
	}
}

void gDPGetFillColor(f32 _fillColor[4])
{
	const u32 c = gDP.fillColor.color;
	return getFillColor(c, _fillColor);
}

void gDPSetPrimColor( u32 m, u32 l, u32 r, u32 g, u32 b, u32 a )
{
	gDP.primColor.m = _FIXED2FLOAT( m, 5 );
	gDP.primColor.l = _FIXED2FLOATCOLOR( l, 8 );
	gDP.primColor.r = _FIXED2FLOATCOLOR( r, 8 );
	gDP.primColor.g = _FIXED2FLOATCOLOR( g, 8 );
	gDP.primColor.b = _FIXED2FLOATCOLOR( b, 8 );
	gDP.primColor.a = _FIXED2FLOATCOLOR( a, 8 );

	DebugMsg( DEBUG_NORMAL, "gDPSetPrimColor( %i, %i, %i, %i, %i, %i );\n", m, l, r, g, b, a );
}

// plain frame buffer emulation (no load map, FBLoadMap_On): GLideN64's rules, out of line and cold so the split and
// lock paths keep their code layout
#if defined(__GNUC__)
#define GDP_COLD __attribute__((noinline, cold))
#else
#define GDP_COLD
#endif
static GDP_COLD void _legacySetTile(gDPTile & _tile, const gDPTile & _from)
{
	_tile.textureMode = _from.textureMode;
	_tile.loadType = _from.loadType;
	_tile.frameBufferAddress = _from.frameBufferAddress;
	_tile.fbFromCopy = _from.fbFromCopy;
	_tile.imageAddress = _from.imageAddress;
}

void gDPSetTile( u32 format, u32 size, u32 line, u32 tmem, u32 tile, u32 palette, u32 cmt, u32 cms, u32 maskt, u32 masks, u32 shiftt, u32 shifts )
{
	gDP.tiles[tile].format = format;
	gDP.tiles[tile].size = size;
	gDP.tiles[tile].line = line;
	gDP.tiles[tile].tmem = tmem;
	gDP.tiles[tile].palette = palette;
	gDP.tiles[tile].cmt = cmt;
	gDP.tiles[tile].cms = cms;
	gDP.tiles[tile].maskt = gDP.tiles[tile].originalMaskT = maskt;
	gDP.tiles[tile].masks = gDP.tiles[tile].originalMaskS = masks;
	gDP.tiles[tile].shiftt = shiftt;
	gDP.tiles[tile].shifts = shifts;

	if (!gDP.tiles[tile].masks) gDP.tiles[tile].clamps = 1;
	if (!gDP.tiles[tile].maskt) gDP.tiles[tile].clampt = 1;

	if (tile == gSP.texture.tile || tile == gSP.texture.tile + 1) {
		u32 nTile = gDP.loadTileIdx;
		while(gDP.tiles[nTile].tmem != tmem && nTile > gSP.texture.tile + 1)
			--nTile;
		if (nTile > gSP.texture.tile + 1 && !FBLoadMap_On()) {
			_legacySetTile(gDP.tiles[tile], gDP.tiles[nTile]);
		} else if (nTile > gSP.texture.tile + 1) {
			// (a background mode ends; whether the tile samples a frame buffer is the TMEM tags' answer)
			if (gDP.tiles[tile].textureMode != TEXTUREMODE_FRAMEBUFFER)
				gDP.tiles[tile].textureMode = TEXTUREMODE_NORMAL;
			gDP.tiles[tile].loadType = gDP.tiles[nTile].loadType;
			gDP.tiles[tile].imageAddress = gDP.tiles[nTile].imageAddress;
		}
	}
	// RMG-K exact load mapping (FBLoadMap.h)
	FBLoadMap_Resolve(tile);

	gDP.changed |= CHANGED_TILE;

#ifdef DEBUG_DUMP
	DebugMsg( DEBUG_NORMAL, "gDPSetTile( %s, %s, %i, %i, %i, %i, %s%s, %s%s, %i, %i, %i, %i );\n",
		ImageFormatText[format],
		ImageSizeText[size],
		line,
		tmem,
		tile,
		palette,
		cmt & G_TX_MIRROR ? "G_TX_MIRROR" : "G_TX_NOMIRROR",
		cmt & G_TX_CLAMP ? " | G_TX_CLAMP" : "",
		cms & G_TX_MIRROR ? "G_TX_MIRROR" : "G_TX_NOMIRROR",
		cms & G_TX_CLAMP ? " | G_TX_CLAMP" : "",
		maskt,
		masks,
		shiftt,
		shifts );
#endif
}


void gDPSetTileSize( u32 tile, u32 uls, u32 ult, u32 lrs, u32 lrt )
{
	gDP.tiles[tile].uls = _SHIFTR( uls, 2, 10 );
	gDP.tiles[tile].ult = _SHIFTR( ult, 2, 10 );
	gDP.tiles[tile].lrs = _SHIFTR( lrs, 2, 10 );
	gDP.tiles[tile].lrt = _SHIFTR( lrt, 2, 10 );

	gDP.tiles[tile].fuls = _FIXED2FLOAT( uls, 2 );
	gDP.tiles[tile].fult = _FIXED2FLOAT( ult, 2 );
	gDP.tiles[tile].flrs = _FIXED2FLOAT( lrs, 2 );
	gDP.tiles[tile].flrt = _FIXED2FLOAT( lrt, 2 );

	// RMG-K exact load mapping: what the tile samples depends on its size
	FBLoadMap_Resolve(tile);

	gDP.changed |= CHANGED_TILE;

	DebugMsg( DEBUG_NORMAL, "gDPSetTileSize( %i, %.2f, %.2f, %.2f, %.2f );\n",
		tile,
		gDP.tiles[tile].fuls,
		gDP.tiles[tile].fult,
		gDP.tiles[tile].flrs,
		gDP.tiles[tile].flrt );
}

// RMG-K exact load mapping: the TMEM words a load writes (32-bit loads: in each half)
static u32 _loadWords(const FBLmLoad & _ld)
{
	if (_ld.type == 0)
		return _ld.line * _ld.rows;
	return _ld.size == G_IM_SIZ_32b ? (_ld.bytes + 15) >> 4 : (_ld.bytes + 7) >> 3;
}

// RMG-K exact load mapping: a load whose bytes are a frame buffer's picture but which no buffer texture can serve
// (a tile load of another row width or texel size): TMEM gets the buffer's native picture (gDPLoadTile)
static FrameBuffer * s_nativeLoad = nullptr;

static GDP_COLD bool _legacyRefuse(const FrameBuffer * pBuffer, u32 _address, u32 _width, u32 _bytes)
{
	const u32 texEndAddress = _address + _bytes - 1;
	if (_address > pBuffer->m_startAddress &&
		std::abs(static_cast<s32>(pBuffer->m_width) - static_cast<s32>(_width)) > 1 &&
		texEndAddress > (pBuffer->m_endAddress + (pBuffer->m_width << pBuffer->m_size >> 1))) {
		return true;
	}
	if (gDP.loadTile->loadType == LOADTYPE_TILE &&
		gDP.textureImage.width != pBuffer->m_width &&
		gDP.textureImage.size != pBuffer->m_size) {
		return true;
	}
	return false;
}

static GDP_COLD void _legacyTag(FrameBuffer * pBuffer, bool lockCopy)
{
	if (pBuffer != nullptr) {
		pBuffer->m_loadType = gDP.loadTile->loadType;
		pBuffer->m_loadTileOrigin.uls = gDP.loadTile->uls;
		pBuffer->m_loadTileOrigin.ult = gDP.loadTile->ult;
		gDP.loadTile->frameBufferAddress = pBuffer->m_startAddress;
		gDP.loadTile->fbFromCopy = lockCopy ? 1U : 0U;
		gDP.loadTile->textureMode = TEXTUREMODE_FRAMEBUFFER;
	}
	for (u32 nTile = 0; nTile < 6; ++nTile) {
		if (gDP.tiles[nTile].tmem == gDP.loadTile->tmem) {
			gDPTile & curTile = gDP.tiles[nTile];
			curTile.textureMode = gDP.loadTile->textureMode;
			curTile.loadType = gDP.loadTile->loadType;
			curTile.frameBufferAddress = gDP.loadTile->frameBufferAddress;
			curTile.fbFromCopy = gDP.loadTile->fbFromCopy;
			curTile.imageAddress = gDP.loadTile->imageAddress;
		}
	}
}

static
bool CheckForFrameBufferTexture(u32 _address, u32 _width, u32 _bytes, const FBLmLoad & _ld)
{
	gDP.loadTile->textureMode = TEXTUREMODE_NORMAL;
	gDP.loadTile->frameBufferAddress = 0U;
	gDP.loadTile->fbFromCopy = 0U;
	gDP.loadTile->fbBufId = 0U;
	gDP.changed |= CHANGED_TMEM;
	s_nativeLoad = nullptr;
	// RMG-K exact load mapping (FBLoadMap.h): the load writes over the TMEM tags it meets
	FBLoadMap_Discard(_ld.tmem, _loadWords(_ld), _ld.size == G_IM_SIZ_32b);
	if (!config.frameBufferEmulation.enable) {
		if (!g_fbLight)
			return false;
		const bool tile = gDP.loadTile->loadType == LOADTYPE_TILE && gDP.loadTile->lrs >= gDP.loadTile->uls &&
			gDP.loadTile->lrt >= gDP.loadTile->ult;
		if (!FBLight_Load({ tile ? FBLightLoad::Tile : FBLightLoad::Block, _address, _bytes,
			tile ? ((gDP.loadTile->lrs - gDP.loadTile->uls + 1) << gDP.textureImage.size >> 1) : _bytes,
			tile ? gDP.loadTile->lrt - gDP.loadTile->ult + 1 : 1U, tile ? gDP.textureImage.bpl : 0U,
			gDP.textureImage.width, gDP.textureImage.size }))
			return false;
	}

	FrameBufferList & fbList = frameBufferList();
	// RMG-K lockstep: a load that lies inside a copy of the picture
	FrameBuffer *pBuffer = FBSplit_Lock() ? FBLock_FindCopy(_address, _bytes, 0,
		gDP.loadTile->loadType == LOADTYPE_TILE ? gDP.textureImage.width : 0) : nullptr;
	// RMG-K provenance (FBProv.h): no copy holds the load: one composed from the provenance map
	if (pBuffer == nullptr && FBSplit_Lock())
		pBuffer = FBProv_Compose(_address, _bytes);
	const bool lockCopy = pBuffer != nullptr;
	const bool tile = gDP.loadTile->loadType == LOADTYPE_TILE && gDP.loadTile->lrs >= gDP.loadTile->uls &&
		gDP.loadTile->lrt >= gDP.loadTile->ult;
	const u32 rowBytes = tile ? ((gDP.loadTile->lrs - gDP.loadTile->uls + 1) << gDP.textureImage.size >> 1) : _bytes;
	const u32 rows = tile ? gDP.loadTile->lrt - gDP.loadTile->ult + 1 : 1;
	// RMG-K split mode: a picture another colour image starts in, where nothing drew over it yet (fbsFindAside); what
	// was written there since is decided below
	const u32 span = tile ? (rows - 1) * gDP.textureImage.bpl + rowBytes : _bytes;
	if (!lockCopy)
		pBuffer = fbList.fbsFindAside(_address, span);
	const bool aside = !lockCopy && pBuffer != nullptr;
	if (!lockCopy && !aside)
		pBuffer = fbList.findBuffer(_address);
	// RMG-K split frame buffer mode: which buffers are read as textures
	if (pBuffer != nullptr && !lockCopy) {
		FBSplit_NoteTexRead(pBuffer->m_startAddress);
		pBuffer->m_fbsUsedShown = FBSplit_ShownVi();
	}
	bool bRes = pBuffer != nullptr && pBuffer->m_readable;
	while (bRes && !lockCopy) {
		if ((config.generalEmulation.hacks & hack_blurPauseScreen) != 0) {
			if (gDP.colorImage.address == gDP.depthImageAddress && pBuffer->m_copiedToRdram && !FBSplit_Private()) {
				memcpy(RDRAM + gDP.depthImageAddress,
					RDRAM + pBuffer->m_startAddress,
					(pBuffer->m_width*pBuffer->m_height) << pBuffer->m_size >> 1);
				pBuffer->m_copiedToRdram = false;
				fbList.getCurrent()->m_isPauseScreen = true;
			}
			if (pBuffer->m_isPauseScreen) {
				bRes = false;
				break;
			}
		}

		if (gDP.otherMode.textureLUT == G_TT_RGBA16 && (config.generalEmulation.hacks & hack_StarCraftBackgrounds) != 0) {
			bRes = false;
			break;
		}

		if (pBuffer->m_cfb) {
			fbList.removeBuffer(pBuffer->m_startAddress);
			bRes = false;
			break;
		}

		if ((config.generalEmulation.hacks & hack_noDepthFrameBuffers) != 0 && pBuffer->m_isDepthBuffer) {
			fbList.removeBuffer(pBuffer->m_startAddress);
			bRes = false;
			break;
		}

		// plain frame buffer emulation (no load map): GLideN64's rules
		if (!FBLoadMap_On()) {
			if (_legacyRefuse(pBuffer, _address, _width, _bytes)) {
				bRes = false;
				break;
			}
		} else
		// RMG-K exact load mapping: the rows of a tile load are rows of the buffer only at the buffer's row width and
		// texel size (a block load is decided per tile, FBLoadMap_Resolve). A load at another row width gets the buffer's
		// native picture when byte compare says the bytes are still the picture's. A load of another texel size reads
		// RDRAM (Mario Tennis's match results load 8-bit digits from RAM a 16-bit buffer used long before)
		if (gDP.loadTile->loadType == LOADTYPE_TILE &&
			(gDP.textureImage.width != pBuffer->m_width || gDP.textureImage.size != pBuffer->m_size)) {
			if (gDP.textureImage.size == pBuffer->m_size && FBBc_On() && !FBBc_LoadChanged(pBuffer, _address, _bytes, 1, 0))
				s_nativeLoad = pBuffer;
			bRes = false;
			break;
		}

		// RMG-K split mode: RDRAM under the buffer never gets the chip's picture,
		// so the snapshot cannot tell when the game puts other data there (DMA of
		// the same bytes as before included). The texture is stale once anything
		// wrote one of its pages after the chip drew the buffer: load it from
		// RDRAM, and keep the buffer for its other parts.
		pBuffer->m_fbsTexReadVi = FBSplit_Vi() + 1;
		// RMG-K split mode: a saved copy (FBSplit_SavedCopy) keeps its picture after the CPU wrote it (a filter
		// the game runs over the copy in place, on bytes that never held the picture here). The page stamp rule is for
		// buffers the screen does not show: a main buffer can carry a stamp from before it was shown or from a window
		// change's kept picture (Mario Tennis draws parts of its frame and reads them back). One the game has left has
		// its own (FBSplit_IdleMainStale)
		// (not one set aside: its memory has another use by now)
		const bool savedCopy = !aside && FBSplit_SavedCopy(pBuffer, _address, _bytes);
		// RMG-K byte compare (FBByteCmp.h): any byte of the load that differs from the buffer's reference was
		// written after the chip drew there, so RDRAM serves the load and the buffer stays for its other parts (in a
		// shown list diff-then-draw has drawn such changes already; this decides rollback re-runs). A saved copy is
		// served whatever the CPU wrote, and a same-bytes CPU write into a buffer that is not main is seen per page
		// (the page stamps; Dr. Mario 64's 2P menu panels)
		if (FBBc_On()) {
			if (aside && FBSplit_AsideStale(pBuffer, _address, span)) {
				bRes = false;
				break;
			}
			if (!savedCopy && FBBc_LoadChanged(pBuffer, _address, rowBytes, rows, tile ? gDP.textureImage.bpl : 0) ||
				(!savedCopy && (FBSplit_IsMain(pBuffer->m_startAddress, pBuffer->m_width, pBuffer->m_size) ?
				 FBSplit_IdleMainStale(pBuffer, _address, _bytes) :
				 pBuffer->m_fbsDrawnStamp != 0 && FBSplit_StaleTexture(pBuffer, _address, _bytes)))) {
				bRes = false;
				break;
			}
			break;
		}
		bRes = savedCopy || pBuffer->isValid(false);
		if (!bRes && pBuffer != fbList.getCurrent()) {
			fbList.removeBuffer(pBuffer->m_startAddress);
			break;
		}

		break;
	}

	if (bRes || s_nativeLoad != nullptr)
		FBLight_NoteUse();
	if (!FBLoadMap_On()) {
		// plain frame buffer emulation: the load tile samples the buffer from the load's origin, and every tile at the
		// load tile's first TMEM word takes its state (GLideN64's rules)
		_legacyTag(bRes ? pBuffer : nullptr, lockCopy);
		return bRes;
	}

	// RMG-K exact load mapping (FBLoadMap.h): a served load tags the TMEM words it filled with the buffer and its
	// place there (a block load: only the bytes inside the buffer); every tile then samples the buffer only where
	// the tags say it can
	if (bRes) {
		const u32 off = _address - pBuffer->m_startAddress;
		const u32 inBuffer = pBuffer->m_endAddress >= _address ? pBuffer->m_endAddress + 1 - _address : 0;
		FBLoadMap_Insert(pBuffer, lockCopy, _ld, off, _ld.type == 0 ? _bytes : std::min(_ld.bytes, inBuffer));
	}
	for (u32 nTile = 0; nTile < 8; ++nTile) {
		gDPTile & curTile = gDP.tiles[nTile];
		if (curTile.tmem == gDP.loadTile->tmem) {
			if (curTile.textureMode != TEXTUREMODE_FRAMEBUFFER)
				curTile.textureMode = TEXTUREMODE_NORMAL;
			curTile.loadType = gDP.loadTile->loadType;
			curTile.imageAddress = gDP.loadTile->imageAddress;
		}
	}
	FBLoadMap_ResolveAll();
	return bRes;
}

//****************************************************************
// LoadTile for 32bit RGBA texture
// Based on sources of angrylion's software plugin.
//
void gDPLoadTile32b(u32 uls, u32 ult, u32 lrs, u32 lrt)
{
	const u32 width = lrs - uls + 1;
	const u32 height = lrt - ult + 1;
	const u32 line = gDP.loadTile->line << 2;
	const u32 tbase = gDP.loadTile->tmem << 2;
	const u32 addr = gDP.textureImage.address >> 2;
	const u32 * src = reinterpret_cast<const u32*>(RDRAM);
	u16 * tmem16 = reinterpret_cast<u16*>(TMEM);
	u32 c, ptr, tline, s, xorval;

	for (u32 j = 0; j < height; ++j) {
		tline = tbase + line * j;
		s = ((j + ult) * gDP.textureImage.width) + uls;
		xorval = (j & 1) ? 3 : 1;
		for (u32 i = 0; i < width; ++i) {
			c = src[addr + s + i];
			ptr = ((tline + i) ^ xorval) & 0x3ff;
			tmem16[ptr] = c >> 16;
			tmem16[ptr | 0x400] = c & 0xffff;
		}
	}
}

// the TMEM write of a tile load of 4-, 8- or 16-bit texels (through _rdramView)
static void _loadTileRows(const FBLmLoad & _ld)
{
	u32 address = _ld.address;
	u32 tmemAddr = _ld.tmem;
	const u32 qwpr = _ld.bpr >> 3;
	for (u32 y = 0; y < _ld.rows && address < RDRAMSize; ++y) {
		const u32 rowBytes = address + _ld.bpl > RDRAMSize ? RDRAMSize - address : _ld.bpr;
		u32 at = address;
		const u8 * src = _rdramView(at, rowBytes);
		UnswapCopyWrap(src, at, reinterpret_cast<u8*>(TMEM), tmemAddr << 3, 0xFFF, rowBytes);
		if (y & 1)
			DWordInterleaveWrap(reinterpret_cast<u32*>(TMEM), tmemAddr << 1, 0x3FF, qwpr);

		address += _ld.bpl;
		tmemAddr += _ld.line;
	}
}

// the TMEM write of a block load of 4-, 8- or 16-bit texels (through _rdramView)
static void _loadBlockBytes(const FBLmLoad & _ld)
{
	u32 tmemAddr = _ld.tmem;
	u32 at = _ld.address;
	const u8 * src = _rdramView(at, _ld.bytes);
	UnswapCopyWrap(src, at, reinterpret_cast<u8*>(TMEM), tmemAddr << 3, 0xFFF, _ld.bytes);
	if (_ld.dxt != 0) {
		u32 dxtCounter = 0;
		u32 qwords = (_ld.bytes >> 3);
		u32 line = 0;
		while (true) {
			do {
				++tmemAddr;
				--qwords;
				if (qwords == 0)
					goto end_dxt_test;
				dxtCounter += _ld.dxt;
			} while ((dxtCounter & 0x800) == 0);
			do {
				++line;
				--qwords;
				if (qwords == 0)
					goto end_dxt_test;
				dxtCounter += _ld.dxt;
			} while ((dxtCounter & 0x800) != 0);
			DWordInterleaveWrap(reinterpret_cast<u32*>(TMEM), tmemAddr << 1, 0x3FF, line);
			tmemAddr += line;
			line = 0;
		}
		end_dxt_test:
			DWordInterleaveWrap(reinterpret_cast<u32*>(TMEM), tmemAddr << 1, 0x3FF, line);
	}
}

void gDPReloadTMEM(const FBLmLoad & _ld)
{
	if (_ld.type == 0)
		_loadTileRows(_ld);
	else
		_loadBlockBytes(_ld);
}

void gDPLoadTile(u32 tile, u32 uls, u32 ult, u32 lrs, u32 lrt)
{
	gDPSetTileSize( tile, uls, ult, lrs, lrt );
	gDP.loadTileIdx = tile;
	gDP.loadTile = &gDP.tiles[tile];
	gDP.loadTile->loadType = LOADTYPE_TILE;
	gDP.loadTile->imageAddress = gDP.textureImage.address;

	DebugMsg(DEBUG_NORMAL, "gDPLoadTile( %i, %i, %i, %i, %i );\n",
		tile, gDP.loadTile->uls, gDP.loadTile->ult, gDP.loadTile->lrs, gDP.loadTile->lrt);

	if (gDP.loadTile->lrs < gDP.loadTile->uls || gDP.loadTile->lrt < gDP.loadTile->ult) {
		DebugMsg(DEBUG_ERROR, "gDPLoadTile is skipped because of wrong tile sizes.\n");
		return;
	}

	const u32 width = (gDP.loadTile->lrs - gDP.loadTile->uls + 1) & 0x03FF;
	const u32 height = (gDP.loadTile->lrt - gDP.loadTile->ult + 1) & 0x03FF;
	const u32 bpl = gDP.loadTile->line << 3;

	u32 alignedWidth = width;
	u32 wmask = 0;
	switch (gDP.textureImage.size) {
	case G_IM_SIZ_8b:
		wmask = 7;
		break;
	case G_IM_SIZ_16b:
		wmask = 3;
		break;
	case G_IM_SIZ_32b:
		wmask = 1;
		break;
	}
	if ((width & wmask) != 0)
		alignedWidth = (width & (~wmask)) + wmask + 1;
	const u32 bpr = alignedWidth << gDP.loadTile->size >> 1;

	gDPLoadTileInfo &info = gDP.loadInfo[gDP.loadTile->tmem];
	info.texAddress = gDP.loadTile->imageAddress;
	info.uls = static_cast<u16>(gDP.loadTile->uls);
	info.ult = static_cast<u16>(gDP.loadTile->ult);
	info.lrs = static_cast<u16>(gDP.loadTile->lrs);
	info.lrt = static_cast<u16>(gDP.loadTile->lrt);
	info.width = static_cast<u16>(gDP.loadTile->masks != 0 ? min(width, 1U << gDP.loadTile->masks) : width);
	info.height = static_cast<u16>(gDP.loadTile->maskt != 0 ? min(height, 1U << gDP.loadTile->maskt) : height);
	info.texWidth = static_cast<u16>(gDP.textureImage.width);
	info.size = static_cast<u8>(gDP.textureImage.size);
	info.loadType = LOADTYPE_TILE;
	info.bytes = bpl * height;
	if (gDP.loadTile->size == G_IM_SIZ_32b)
		// 32 bit texture loaded into lower and upper half of TMEM, thus actual bytes doubled.
		info.bytes *= 2;

	if (gDP.loadTile->line == 0) {
		DebugMsg(DEBUG_ERROR, "gDPLoadTile is skipped because tile line is zero.\n");
		return;
	}

	if (gDP.loadTile->masks == 0)
		gDP.loadTile->loadWidth = max(gDP.loadTile->loadWidth, info.width);
	if (gDP.loadTile->maskt == 0) {
		if (gDP.otherMode.cycleType != G_CYC_2CYCLE && gDP.loadTile->tmem % gDP.loadTile->line == 0) {
			u16 theight = static_cast<u16>(info.height + gDP.loadTile->tmem / gDP.loadTile->line);
			gDP.loadTile->loadHeight = max(gDP.loadTile->loadHeight, theight);
		} else
			gDP.loadTile->loadHeight = max(gDP.loadTile->loadHeight, info.height);
	}

	u32 address = gDP.textureImage.address + gDP.loadTile->ult * gDP.textureImage.bpl + (gDP.loadTile->uls << gDP.textureImage.size >> 1);
	u32 bpl2 = bpl;
	if (gDP.loadTile->lrs > gDP.textureImage.width)
		bpl2 = (gDP.textureImage.width - gDP.loadTile->uls);
	u32 height2 = height;
	if (gDP.loadTile->lrt > gDP.scissor.lry)
		height2 = static_cast<u32>(gDP.scissor.lry) - gDP.loadTile->ult;

	FBLmLoad ld;
	ld.type = 0;
	ld.size = static_cast<u8>(gDP.loadTile->size);
	ld.address = address;
	ld.bpl = gDP.textureImage.bpl;
	ld.bpr = bpr;
	ld.rows = height;
	ld.cols = width;
	ld.tmem = gDP.loadTile->tmem;
	ld.line = gDP.loadTile->line;
	// RMG-K exact load mapping: TMEM is filled whether a frame buffer serves the load or not (tiles that cannot
	// sample the buffer decode TMEM, FBLoadMap.h)
	const bool served = CheckForFrameBufferTexture(address, info.width, bpl2*height2, ld);
	// plain frame buffer emulation: a served tile load leaves TMEM as it was (GLideN64)
	if (served && !FBLoadMap_On())
		return;

	if (address >= RDRAMSize) {
		DebugMsg(DEBUG_ERROR, "gDPLoadTile is skipped because load address is greater than RDRAM size.\n");
		return;
	}

	if (gDP.loadTile->size == G_IM_SIZ_32b) {
		FBLoadMap_SettleTmem();
		gDPLoadTile32b(gDP.loadTile->uls, gDP.loadTile->ult, gDP.loadTile->lrs, gDP.loadTile->lrt);
	} else if ((!served && !g_fbSplitDrop) || s_nativeLoad != nullptr || !FBLoadMap_PutOff(ld)) {
		FBLoadMap_BeforeLoad(ld);
		// RMG-K drawn reads: a small load no frame buffer texture serves; a load of a buffer's picture no buffer
		// texture can serve: the native picture
		if (s_nativeLoad != nullptr && height != 0)
			FBDrawn_BeginNative(s_nativeLoad, 0, 0, address, (height - 1) * gDP.textureImage.bpl + bpr);
		else if (!served && bpr * height <= kFBDrawnSmallBytes && height != 0)
			FBDrawn_Begin(address, (height - 1) * gDP.textureImage.bpl + bpr);
		_loadTileRows(ld);
		FBDrawn_End();
	}
	s_nativeLoad = nullptr;
}

//****************************************************************
// LoadBlock for 32bit RGBA texture
// Based on sources of angrylion's software plugin.
//
void gDPLoadBlock32(u32 uls,u32 lrs, u32 dxt)
{
	const u32 * src = reinterpret_cast<const u32*>(RDRAM);
	const u32 tb = gDP.loadTile->tmem << 2;
	const u32 line = gDP.loadTile->line << 2;

	u16 *tmem16 = reinterpret_cast<u16*>(TMEM);
	u32 addr = gDP.loadTile->imageAddress >> 2;
	u32 width = (lrs - uls + 1) << 2;
	if (width == 4) // lr_s == 0, 1x1 texture
		width = 1;
	else if (width & 7)
		width = (width & (~7U)) + 8;

	if (dxt != 0) {
		u32 j = 0;
		u32 t = 0;
		u32 oldt = 0;
		u32 ptr;

		u32 c = 0;
		for (u32 i = 0; i < width; i += 2) {
			oldt = t;
			t = ((j >> 11) & 1) ? 3 : 1;
			if (t != oldt)
				i += line;
			ptr = ((tb + i) ^ t) & 0x3ff;
			c = src[addr + i];
			tmem16[ptr] = c >> 16;
			tmem16[ptr | 0x400] = c & 0xffff;
			ptr = ((tb + i + 1) ^ t) & 0x3ff;
			c = src[addr + i + 1];
			tmem16[ptr] = c >> 16;
			tmem16[ptr | 0x400] = c & 0xffff;
			j += dxt;
		}
	} else {
		u32 c, ptr;
		for (u32 i = 0; i < width; i++) {
			ptr = ((tb + i) ^ 1) & 0x3ff;
			c = src[addr + i];
			tmem16[ptr] = c >> 16;
			tmem16[ptr | 0x400] = c & 0xffff;
		}
	}
}

void gDPLoadBlock(u32 tile, u32 uls, u32 ult, u32 lrs, u32 dxt)
{
	gDPSetTileSize( tile, uls, ult, lrs, dxt );
	gDP.loadTileIdx = tile;
	gDP.loadTile = &gDP.tiles[tile];
	gDP.loadTile->loadType = LOADTYPE_BLOCK;

	if (gSP.DMAOffsets.tex_offset != 0) {
		if (gSP.DMAOffsets.tex_shift % (((lrs>>2) + 1) << 3)) {
			gDP.textureImage.address -= gSP.DMAOffsets.tex_shift;
			gSP.DMAOffsets.tex_offset = 0;
			gSP.DMAOffsets.tex_shift = 0;
			gSP.DMAOffsets.tex_count = 0;
		} else
			++gSP.DMAOffsets.tex_count;
	}
	gDP.loadTile->imageAddress = gDP.textureImage.address;

	gDPLoadTileInfo &info = gDP.loadInfo[gDP.loadTile->tmem];
	info.texAddress = gDP.loadTile->imageAddress;
	info.uls = static_cast<u16>(gDP.loadTile->uls);
	info.ult = static_cast<u16>(gDP.loadTile->ult);
	info.lrs = static_cast<u16>(gDP.loadTile->lrs);
	info.lrt = static_cast<u16>(gDP.loadTile->lrt);
	info.width = static_cast<u16>(gDP.loadTile->lrs);
	info.dxt = dxt;
	info.size = static_cast<u8>(gDP.textureImage.size);
	info.loadType = LOADTYPE_BLOCK;

	const u32 width = (lrs - uls + 1) & 0x0FFF;
	u32 bytes = width << gDP.loadTile->size >> 1;
	if ((bytes & 7) != 0)
		bytes = (bytes & (~7U)) + 8;

	info.bytes = bytes;
	u32 address = gDP.textureImage.address + ult * gDP.textureImage.bpl + (uls << gDP.textureImage.size >> 1);

	if (bytes == 0 || (address + bytes) > RDRAMSize) {
		DebugMsg(DEBUG_NORMAL | DEBUG_ERROR, "// Attempting to load texture block out of range\n");
		DebugMsg(DEBUG_NORMAL, "gDPLoadBlock( %i, %i, %i, %i, %i );\n", tile, uls, ult, lrs, dxt );
		return;
	}

	gDP.loadTile->frameBufferAddress = 0;
	FBLmLoad ld;
	ld.type = 1;
	ld.size = static_cast<u8>(gDP.loadTile->size);
	ld.address = address;
	ld.bytes = bytes;
	ld.tmem = gDP.loadTile->tmem;
	ld.dxt = dxt;
	const bool served = CheckForFrameBufferTexture(address, info.width, bytes, ld); // Load data to TMEM even if FB texture is found. See comment to texturedRectDepthBufferCopy

	const u32 texLowerBound = gDP.loadTile->tmem;
	const u32 texUpperBound = gDP.loadTile->tmem + (bytes >> 3);
	for (u32 i = 0; i < tile; ++i) {
		if (gDP.tiles[i].tmem >= texLowerBound && gDP.tiles[i].tmem < texUpperBound) {
			gDPLoadTileInfo &info = gDP.loadInfo[gDP.tiles[i].tmem];
			info.loadType = LOADTYPE_BLOCK;
		}
	}

	// RMG-K drawn reads: a small load no frame buffer texture serves, or one into the palette half
	const bool drawnRead = bytes <= kFBDrawnSmallBytes && (!served || ld.tmem >= 256);
	if (gDP.loadTile->size == G_IM_SIZ_32b) {
		FBLoadMap_SettleTmem();
		gDPLoadBlock32(gDP.loadTile->uls, gDP.loadTile->lrs, dxt);
	} else if (gDP.loadTile->format == G_IM_FMT_YUV) {
		FBLoadMap_SettleTmem();
		memcpy(TMEM, &RDRAM[address], bytes); // HACK!
		FBLoadMap_Discard(0, (bytes + 7) >> 3, false);
		FBLoadMap_ResolveAll();
	} else if ((!g_fbSplitDrop && (!served || drawnRead)) || !FBLoadMap_PutOff(ld)) {
		FBLoadMap_BeforeLoad(ld);
		if (drawnRead)
			FBDrawn_Begin(address, bytes);
		_loadBlockBytes(ld);
		FBDrawn_End();
	}

	DebugMsg( DEBUG_NORMAL, "gDPLoadBlock( %i, %i, %i, %i, %i );\n", tile, uls, ult, lrs, dxt );
}

void gDPLoadTLUT( u32 tile, u32 uls, u32 ult, u32 lrs, u32 lrt )
{
	gDPSetTileSize( tile, uls, ult, lrs, lrt );
	if (gDP.tiles[tile].tmem < 256) {
		DebugMsg(DEBUG_NORMAL | DEBUG_ERROR, "gDPLoadTLUT wrong tile tmem addr: tile[%d].tmem=%04x;\n", tile, gDP.tiles[tile].tmem);
		return;
	}
	FBLoadMap_SettlePalette();
	u16 count = static_cast<u16>((gDP.tiles[tile].lrs - gDP.tiles[tile].uls + 1) * (gDP.tiles[tile].lrt - gDP.tiles[tile].ult + 1));
	u32 address = gDP.textureImage.address + gDP.tiles[tile].ult * gDP.textureImage.bpl + (gDP.tiles[tile].uls << gDP.textureImage.size >> 1);
	u16 pal = static_cast<u16>((gDP.tiles[tile].tmem - 256) >> 4);
	u16 * dest = reinterpret_cast<u16*>(TMEM);
	u32 destIdx = gDP.tiles[tile].tmem << 2;

	u32 at = address;
	FBDrawn_Begin(address, u32(count) << 1);	// RMG-K drawn reads
	const u8 * src = _rdramView(at, u32(count) << 1);
	FBDrawn_End();
	address = at;
	// RMG-K split frame buffer mode: the RDP stores each colour four times, once in each bank. Palettes are looked up in
	// the first one; a palette drawn as a texture (a sprite's light, picked by its colours' alpha) reads all four
	const bool allBanks = FBSplit_Private();
	int i = 0;
	while (i < count) {
		for (u16 j = 0; (j < 16) && (i < count); ++j, ++i) {
			const u16 color = swapword(*reinterpret_cast<const u16*>(src + (address ^ 2)));
			const u32 to = (destIdx | 0x0400) & 0x07FF;
			dest[to] = color;
			if (allBanks)
				dest[to + 1] = dest[to + 2] = dest[to + 3] = color;
			address += 2;
			destIdx += 4;
		}

		gDP.paletteCRC16[pal] = CRC_CalculatePalette(UINT64_MAX, &TMEM[256 + (pal << 4)], 16);
		pal = (pal + 1) & 0x0F;
	}

	gDP.paletteCRC256 = CRC_Calculate(UINT64_MAX, gDP.paletteCRC16, sizeof(u64) * 16);

	if (TFH.isInited()) {
		const u16 start = static_cast<u16>(gDP.tiles[tile].tmem) - 256; // starting location in the palettes
		u16 *spal = reinterpret_cast<u16*>(RDRAM + gDP.textureImage.address);
		memcpy(reinterpret_cast<u8*>(gDP.TexFilterPalette + start), spal, u32(count)<<1);
	}

	gDP.changed |= CHANGED_TMEM;
	// RMG-K exact load mapping: the palette words are no frame buffer's any more
	FBLoadMap_Discard(gDP.tiles[tile].tmem, count, false);
	FBLoadMap_ResolveAll();

	DebugMsg( DEBUG_NORMAL, "gDPLoadTLUT( %i, %i, %i, %i, %i );\n",
		tile, gDP.tiles[tile].uls, gDP.tiles[tile].ult, gDP.tiles[tile].lrs, gDP.tiles[tile].lrt );
}

void gDPSetScissor(u32 mode, s16 xh, s16 yh, s16 xl, s16 yl)
{
	gDP.scissor.mode = mode;
	gDP.scissor.xh = xh;
	gDP.scissor.yh = yh;
	gDP.scissor.xl = xl;
	gDP.scissor.yl = yl;
	gDP.scissor.ulx = _FIXED2FLOAT(xh, 2);
	gDP.scissor.uly = _FIXED2FLOAT(yh, 2);
	gDP.scissor.lrx = _FIXED2FLOAT(xl, 2);
	gDP.scissor.lry = _FIXED2FLOAT(yl, 2);

	gDP.changed |= CHANGED_SCISSOR | CHANGED_REJECT_BOX;

#ifdef DEBUG_DUMP
	DebugMsg( DEBUG_NORMAL, "gDPSetScissor( %s, %.2f, %.2f, %.2f, %.2f );\n",
		ScissorModeText[gDP.scissor.mode],
		gDP.scissor.ulx,
		gDP.scissor.uly,
		gDP.scissor.lrx,
		gDP.scissor.lry );
#endif
}

// This performs the same thing action as gDPFillRectangle but explicitly specifying what to overwrite
void gDPMemset(u32 value, u32 addr, u32 length)
{
	FBLoadMap_SettleTmem();
	u32 uly = 0U, lry = 0U;
	u32 fillColor = value;

	auto calculateParams = [&](u32 imageAddr, u32 imageSize, u32 imageWidth)
	{
		if (imageSize == G_IM_SIZ_16b)
			fillColor |= value << 16;
		else if (imageSize == G_IM_SIZ_8b)
			fillColor |= (value << 24) | (value << 16) | (value << 8);
		getFillColor(fillColor, &gDP.rectColor.r);

		// Deduce ulx, uly, lrx, lry from addr, size, and colorImageStart
		// Currently I am assuming a simple letterbox case - top and bottom are not cleared
		// ulx = 0;
		// lrx = screenWidth;
		const u32 lineSize = imageWidth << imageSize >> 1;
		uly = (addr - imageAddr) / lineSize;
		lry = uly + length / lineSize;
	};

	GraphicsDrawer& drawer = dwnd().getDrawer();

	u32 imageWidth = VI.width;
	u32 imageHeight = VI.height;
	const u32 depthImageStart = gDP.depthImageAddress;
	const u32 depthImageEnd = gDP.depthImageAddress + imageWidth * imageHeight * 2;
	if (depthImageStart <= addr && addr < depthImageEnd) {
		ValueKeeper<u32> backupColorImageSize(gDP.colorImage.size, G_IM_SIZ_16b);
		calculateParams(gDP.depthImageAddress, G_IM_SIZ_16b, imageWidth);

		// HACK: this usually replaces gDPSetColorImage for zb so save zb
		frameBufferList().saveBuffer(gDP.depthImageAddress, (u16)G_IM_FMT_RGBA, (u16)G_IM_SIZ_16b, (u16)imageWidth, false);

		if (config.generalEmulation.enableFragmentDepthWrite == 0)
			drawer.clearDepthBuffer();
		else
			depthBufferList().setCleared(true);

		if (config.generalEmulation.enableFragmentDepthWrite != 0) {
			// Pretend that we are drawing the rectangle over ZB with fill mode
			ValueKeeper<u32> backupColorImageAddress(gDP.colorImage.address, gDP.depthImageAddress);
			ValueKeeper<u32> backupWidth(gDP.colorImage.width, imageWidth);
			gDPInfo::OtherMode otherMode = gDP.otherMode;
			otherMode.cycleType = G_CYC_FILL;
			ValueKeeper<gDPInfo::OtherMode> backupOtherMode(gDP.otherMode, otherMode);
			drawer.drawRect(0, uly, imageWidth, lry);
			frameBufferList().setBufferChanged(f32(lry));
		}
	}
	else if (0 == config.frameBufferEmulation.enable) {
		// FB clear
		// This heavily assume "niceness" of developers to bind color buffer before memset...
		imageWidth = gDP.colorImage.width;
		const u32 colorImageStart = gDP.colorImage.address;
		const u32 colorImageEnd = gDP.colorImage.address + ((imageWidth * imageHeight) << gDP.colorImage.size >> 1);
		if (colorImageStart <= addr && addr < colorImageEnd) {
			calculateParams(gDP.colorImage.address, gDP.colorImage.size, imageWidth);
			ValueKeeper<u32> backupFillColor(gDP.fillColor.color, fillColor);
			gDPInfo::OtherMode otherMode = gDP.otherMode;
			otherMode.cycleType = G_CYC_FILL;
			ValueKeeper<gDPInfo::OtherMode> backupOtherMode(gDP.otherMode, otherMode);
			drawer.drawRect(0, uly, imageWidth, lry);
		}
	}
	else if (const auto pBuffer = frameBufferList().findBuffer(addr)) {
		imageWidth = pBuffer->m_width;
		calculateParams(pBuffer->m_startAddress, pBuffer->m_size, imageWidth);
		{
			ValueKeeper<u32> backupFillColor(gDP.fillColor.color, fillColor);
			gDPInfo::OtherMode otherMode = gDP.otherMode;
			otherMode.cycleType = G_CYC_FILL;
			ValueKeeper<gDPInfo::OtherMode> backupOtherMode(gDP.otherMode, otherMode);
			const auto backupCurr = frameBufferList().getCurrent();
			frameBufferList().setCurrent(pBuffer);

			drawer.drawRect(0, uly, imageWidth, lry);

			pBuffer->setBufferClearParams(gDP.fillColor.color, 0, uly, imageWidth, lry);
			frameBufferList().setBufferChanged(f32(lry));
			frameBufferList().setCurrent(backupCurr);
		}
	}

	// Memset
	u32* pDest = reinterpret_cast<u32*>(RDRAM + addr);
	u32 lengthInDwords = length >> 2;
	for (u32 i = 0; i < lengthInDwords; i++) {
		pDest[i] = fillColor;
	}
}

void gDPFillRectangle( s32 ulx, s32 uly, s32 lrx, s32 lry )
{
	GraphicsDrawer & drawer = dwnd().getDrawer();
	if (gDP.otherMode.cycleType == G_CYC_FILL) {
		++lrx;
		++lry;
	} else if (lry == uly)
		++lry;

	enum {
		dbNone,
		dbFound,
		dbCleared
	} depthBuffer = dbNone;
	if (gDP.depthImageAddress == gDP.colorImage.address) {
		// Game may use depth texture as auxilary color texture. Example: Mario Tennis
		// If color is not depth clear color, that is most likely the case
		if (gDP.fillColor.color == DepthClearColor) {
			// RMG-K split mode: a rollback's re-run drops the draws that would fill the depth again
			if (FBSplit_LeaveOutDepthClear()) {
				frameBufferList().setBufferChanged(f32(lry), -2, f32(uly));
				gSP.tri_num += 2;
				return;
			}
			depthBuffer = dbFound;
			if (config.generalEmulation.enableFragmentDepthWrite == 0) {
				drawer.clearDepthBuffer();
				depthBuffer = dbCleared;
			} else
				depthBufferList().setCleared(true);
		}
	} else if (gDP.fillColor.color == DepthClearColor && gDP.otherMode.cycleType == G_CYC_FILL) {
		if (FBSplit_LeaveOutDepthClear()) {
			frameBufferList().setBufferChanged(f32(lry), -1, f32(uly));
			gSP.tri_num += 2;
			return;
		}
		depthBuffer = dbFound;
		depthBufferList().saveBuffer(gDP.colorImage.address);
		if (config.generalEmulation.enableFragmentDepthWrite == 0 ||
			(config.generalEmulation.hacks & hack_Snap) != 0) {
			drawer.clearDepthBuffer();
			depthBuffer = dbCleared;
		} else
			depthBufferList().setCleared(true);
	}

	if (depthBuffer != dbCleared) {
		if (gDP.otherMode.cycleType == G_CYC_FILL) {
			f32 fillColor[4];
			gDPGetFillColor(fillColor);
			gDP.rectColor.r = fillColor[0];
			gDP.rectColor.g = fillColor[1];
			gDP.rectColor.b = fillColor[2];
			gDP.rectColor.a = fillColor[3];
		} else {
			gDP.rectColor = gDPInfo::Color();
		}
		drawer.drawRect(ulx, uly, lrx, lry);
	}

	if (gDP.otherMode.cycleType == G_CYC_FILL)
		frameBufferList().fillRDRAM(ulx, uly, lrx, lry);

	// RMG-K split mode: a depth clear through the depth image as colour image is no draw of a picture there
	// (FBSplit_SavedCopy: Mickey's Speedway USA clears it every frame while its pause shows the copy it saved there)
	frameBufferList().setBufferChanged(f32(lry),
		depthBuffer != dbNone && gDP.depthImageAddress == gDP.colorImage.address ? -2 : -1, f32(uly));
	if (depthBuffer != dbNone && !g_fbSplitDrop && frameBufferList().getCurrent() != nullptr)
		frameBufferList().getCurrent()->m_fbsDepthClear = true;

	DebugMsg( DEBUG_NORMAL, "gDPFillRectangle #%i- #%i ( %i, %i, %i, %i );\n", gSP.tri_num, gSP.tri_num +1, ulx, uly, lrx, lry );
	gSP.tri_num += 2;
}

void gDPSetConvert( s32 k0, s32 k1, s32 k2, s32 k3, s32 k4, s32 k5 )
{
	gDP.convert.k0 = static_cast<s32>(static_cast<u32>(SIGN(k0, 9) << 1)) + 1;
	gDP.convert.k1 = static_cast<s32>(static_cast<u32>(SIGN(k1, 9) << 1)) + 1;
	gDP.convert.k2 = static_cast<s32>(static_cast<u32>(SIGN(k2, 9) << 1)) + 1;
	gDP.convert.k3 = static_cast<s32>(static_cast<u32>(SIGN(k3, 9) << 1)) + 1;
	gDP.convert.k4 = k4;
	gDP.convert.k5 = k5;

	DebugMsg( DEBUG_NORMAL, "gDPSetConvert( %i, %i, %i, %i, %i, %i );\n", k0, k1, k2, k3, k4, k5);
}

void gDPSetKeyR( u32 cR, u32 sR, u32 wR )
{
	gDP.key.center.r = 	_FIXED2FLOATCOLOR( cR, 8 );
	gDP.key.scale.r = 	_FIXED2FLOATCOLOR( sR, 8 );
	gDP.key.width.r = 	_FIXED2FLOATCOLOR( wR, 8 );
	DebugMsg( DEBUG_NORMAL, "gDPSetKeyR( %u, %u, %u );\n", cR, sR, wR );
}

void gDPSetKeyGB(u32 cG, u32 sG, u32 wG, u32 cB, u32 sB, u32 wB )
{
	gDP.key.center.g = 	_FIXED2FLOATCOLOR( cG, 8 );
	gDP.key.scale.g = 	_FIXED2FLOATCOLOR( sG, 8 );
	gDP.key.width.g = 	_FIXED2FLOATCOLOR( wG, 8 );
	gDP.key.center.b = 	_FIXED2FLOATCOLOR( cB, 8 );
	gDP.key.scale.b = 	_FIXED2FLOATCOLOR( sB, 8 );
	gDP.key.width.b = 	_FIXED2FLOATCOLOR( wB, 8 );
	DebugMsg( DEBUG_NORMAL, "gDPSetKeyGB( %u, %u, %u, %u, %u, %u );\n",
			  cG, sG, wG, cB, sB, wB );
}

// RMG-K split frame buffer mode: in one-cycle mode the RDP's TEXEL1 is TEXEL0 of the next pixel on the line. The
// combiner shaders take the pixel's own TEXEL0 for it (glsl_CombinerProgramBuilder.cpp). True when the combiner
// (one-cycle mode uses the second cycle's equations) reads TEXEL1 alone, so the whole rectangle can move by that pixel
static bool _readsNextTexel()
{
	if (gDP.otherMode.cycleType != G_CYC_1CYCLE)
		return false;
	const gDPCombine & c = gDP.combine;
	u32 texels = 0;		// bit 1: TEXEL0, bit 2: TEXEL1
	const auto note = [&texels](u32 _mux) {
		if (_mux == G_CCMUX_TEXEL0 || _mux == G_CCMUX_TEXEL1)
			texels |= 1U << _mux;
	};
	if (c.mRGB1 < 16 && c.saRGB1 != c.sbRGB1) {		// (a - b) * c is not zero
		note(c.saRGB1);
		note(c.sbRGB1);
		note(c.mRGB1 == G_CCMUX_TEXEL0_ALPHA || c.mRGB1 == G_CCMUX_TEXEL1_ALPHA ? c.mRGB1 - 7 : c.mRGB1);
	}
	note(c.aRGB1);
	if (c.mA1 != G_ACMUX_0 && c.saA1 != c.sbA1) {
		note(c.saA1);
		note(c.sbA1);
		note(c.mA1);
	}
	note(c.aA1);
	return texels == 1U << G_CCMUX_TEXEL1;
}

// At a higher resolution than the console's, the texture filter also reads the texel after the last one the rectangle
// reads there. Some games make the tile a texel larger than what they load (Mario Party 2's Lights Out). TMEM holds
// something else then, which shows as a line at the end of the rectangle. In that direction the coordinates end where
// the console's do. _uls ... _lrt: the first and last coordinates read there
static
void _limitToLoadedTexels(const gDPTile & _tile, f32 _uls, f32 _ult, f32 _lrs, f32 _lrt)
{
	if (gDP.otherMode.cycleType == G_CYC_COPY || gDP.otherMode.textureFilter == G_TF_POINT ||
		_tile.textureMode != TEXTUREMODE_NORMAL || _tile.line == 0)
		return;

	auto missing = [](f32 _last, u32 _ul, u32 _lr, u32 _shift, u32 _mask, u32 _clamp, u32 _loaded) -> bool {
		if (_shift > 10)
			_last *= static_cast<f32>(1U << (16U - _shift));
		else if (_shift > 0)
			_last /= static_cast<f32>(1U << _shift);
		const s32 next = static_cast<s32>(floorf(_last)) + 1 - static_cast<s32>(_ul);
		if (next <= 0 || static_cast<u32>(next) != _loaded)
			return false;
		if ((_clamp != 0 || _mask == 0) && next > static_cast<s32>(_lr) - static_cast<s32>(_ul))
			return false;		// the tile ends before it
		return _mask == 0 || static_cast<u32>(next) < (1U << _mask);
	};

	// 32 bit texels: half of each in either half of TMEM
	const bool wide = _tile.size == G_IM_SIZ_32b;
	const gDPLoadTileInfo & info = gDP.loadInfo[_tile.tmem & (gDP.otherMode.textureLUT == G_TT_NONE ? 0x1FF : 0xFF)];
	const u32 columns = (_tile.line << 4) >> (wide ? static_cast<u32>(G_IM_SIZ_16b) : _tile.size);
	const u32 rows = (wide ? info.bytes >> 1 : info.bytes) / (_tile.line << 3);
	const bool s = missing(_lrs, _tile.uls, _tile.lrs, _tile.shifts, _tile.masks, _tile.clamps, columns);
	const bool t = missing(_lrt, _tile.ult, _tile.lrt, _tile.shiftt, _tile.maskt, _tile.clampt, rows);
	if (!s && !t)
		return;
	const f32 noLimit = 65536.0f;
	gDP.m_texCoordBounds.valid = true;
	gDP.m_texCoordBounds.uls = s ? _uls : -noLimit;
	gDP.m_texCoordBounds.lrs = s ? _lrs : noLimit;
	gDP.m_texCoordBounds.ult = t ? _ult : -noLimit;
	gDP.m_texCoordBounds.lrt = t ? _lrt : noLimit;
}

// Is the alpha of a pixel 0 where that of the texel is?
static
bool _hasTexelAlpha()
{
	const gDPCombine & c = gDP.combine;
	auto input = [](u32 _v, bool _combined) { return _v == G_ACMUX_0 || _v == G_ACMUX_TEXEL0 || (_v == G_ACMUX_COMBINED && _combined); };
	auto stage = [&](u32 _a, u32 _b, u32 _m, u32 _d, bool _combined) {
		return input(_d, _combined) && (_m == G_ACMUX_0 || _m == G_ACMUX_TEXEL0 || _a == _b ||
			(input(_a, _combined) && input(_b, _combined)));
	};
	const bool first = stage(c.saA0, c.sbA0, c.mA0, c.aA0, false);
	return gDP.otherMode.cycleType == G_CYC_2CYCLE ? stage(c.saA1, c.sbA1, c.mA1, c.aA1, first) : first;
}

// At the edge of a cut-out the console multiplies the coverage of a pixel by its alpha. If the coverage is stored, the video
// output lets what is around the pixel show through by that, so the colour of the texels without alpha is hardly ever seen
// there. Here such a pixel is drawn or not, and the colour showed as an outline (Mario Party 1's Tipsy Tourney). With the
// blender forced on, the pixel counts as fully covered, and the outline belongs to the picture (Pokemon Snap)
static
bool _weakensEdges()
{
	return gDP.otherMode.cvgXAlpha != 0 &&
		(gDP.otherMode.cvgDest == 1 || (gDP.otherMode.cvgDest == 0 && gDP.otherMode.forceBlender == 0));
}

// Triangles with a cut-out texture
bool gDPIsCutOutTriangle()
{
	return _weakensEdges() && gDP.otherMode.cycleType <= G_CYC_2CYCLE &&
		gDP.otherMode.textureFilter != G_TF_POINT && gSP.textureTile[0]->textureMode == TEXTUREMODE_NORMAL && _hasTexelAlpha();
}

// Does a rectangle read whole texels only on the console? _uls, _ult: the first coordinates read
static
bool _readsWholeTexels(const gDPTile & _tile, f32 _uls, f32 _ult, f32 _dsdx, f32 _dtdy)
{
	auto whole = [](f32 _v) { return floorf(_v) == _v; };
	return whole(_uls) && whole(_ult) && whole(_tile.fuls) && whole(_tile.fult) && whole(_dsdx) && whole(_dtdy) &&
		_tile.shifts == 0 && _tile.shiftt == 0;
}

// Does the rectangle leave out the texels without alpha, and is their colour never seen on the console, as it reads whole
// texels only? At a higher resolution the texture filter mixes it in, which shows as an outline (Mario Party 2's Bumper
// Balloon Cars)
static
bool _isCutOut(const gDPTile & _tile, bool _wholeTexels)
{
	if (gDP.otherMode.cycleType > G_CYC_2CYCLE || gDP.otherMode.textureFilter == G_TF_POINT ||
		_tile.textureMode != TEXTUREMODE_NORMAL || !_hasTexelAlpha())
		return false;

	if (_weakensEdges())
		return true;
	if (!_wholeTexels)
		return false;

	// is a pixel without alpha left out?
	if (gDP.otherMode.cvgXAlpha != 0)
		return true;
	if (gDP.otherMode.alphaCvgSel != 0)
		return false;
	if ((gDP.otherMode.alphaCompare & G_AC_THRESHOLD) != 0 && gDP.blendColor.a > 0.0f)
		return true;
	// color * alpha + memory * (1 - alpha)
	if (gDP.otherMode.forceBlender == 0)
		return false;
	return gDP.otherMode.cycleType == G_CYC_2CYCLE ?
		gDP.otherMode.c2_m1a == 0 && gDP.otherMode.c2_m1b == 0 && gDP.otherMode.c2_m2a == 1 && gDP.otherMode.c2_m2b == 0 :
		gDP.otherMode.c1_m1a == 0 && gDP.otherMode.c1_m1b == 0 && gDP.otherMode.c1_m2a == 1 && gDP.otherMode.c1_m2b == 0;
}

// Is a texel drawn opaque or not at all, by a limit to its alpha?
static
bool _isAllOrNothing()
{
	const gDPCombine & c = gDP.combine;
	// (noise as the limit lets a picture fade)
	if (gDP.otherMode.cycleType != G_CYC_1CYCLE || gDP.otherMode.alphaCompare != G_AC_THRESHOLD ||
		gDP.otherMode.alphaCvgSel != 0 || gDP.otherMode.cvgXAlpha != 0)
		return false;
	// the alpha of the pixel is that of the texel times a constant
	if (c.mA0 == G_ACMUX_TEXEL0 && (c.saA0 == G_ACMUX_TEXEL0 || c.sbA0 == G_ACMUX_TEXEL0))
		return false;
	// color * a + color * (1 - a) or color * 0 + color * 1
	return gDP.otherMode.forceBlender == 0 || (gDP.otherMode.c1_m1a == 0 && gDP.otherMode.c1_m2a == 0 &&
		(gDP.otherMode.c1_m2b == 0 || (gDP.otherMode.c1_m1b == 3 && gDP.otherMode.c1_m2b == 2)));
}

// The alpha below which a pixel of a cut-out is left out, 0: as the game says. A texture with one bit of alpha has its edges
// halfway between two texels then. With the game's own limit, often near 0, everything gets half a texel thicker.
// A texture with more bits gets such edges, too, if only the limit counts (the menu texts of Vigilante 8: 2nd Offense):
// _texelAlpha is the least alpha (of 255) of a visible texel then, otherwise 0
static
f32 _cutOutAlpha(const gDPTile & _tile, u32 & _texelAlpha)
{
	const bool oneBit = gDP.otherMode.textureLUT == G_TT_RGBA16 ? _tile.size <= G_IM_SIZ_8b :
		gDP.otherMode.textureLUT == G_TT_NONE && ((_tile.format == G_IM_FMT_RGBA && _tile.size == G_IM_SIZ_16b) ||
			(_tile.format == G_IM_FMT_IA && _tile.size == G_IM_SIZ_4b));
	const bool threshold = (gDP.otherMode.alphaCompare & G_AC_THRESHOLD) != 0;
	if (oneBit ? !threshold && gDP.otherMode.cvgXAlpha == 0 : !_isAllOrNothing())
		return 0.0f;

	// the alpha of a visible texel
	bool known = true;
	auto input = [&known](u32 _v, bool _factor) {
		switch (_v) {
		case G_ACMUX_TEXEL0:		return 1.0f;
		case G_ACMUX_PRIMITIVE:		return gDP.primColor.a;
		case G_ACMUX_ENVIRONMENT:	return gDP.envColor.a;
		case G_ACMUX_0:				return 0.0f;
		}
		known = known && _v == G_ACMUX_1 && !_factor;
		return 1.0f;
	};
	const gDPCombine & c = gDP.combine;
	const f32 alpha = (input(c.saA0, false) - input(c.sbA0, false)) * input(c.mA0, true) + input(c.aA0, false);
	if (!known || alpha < (threshold ? gDP.blendColor.a : 0.125f))
		return 0.0f;
	if (!oneBit) {
		// (a higher limit makes nothing thicker)
		if (gDP.blendColor.a >= alpha * 0.5f)
			return 0.0f;
		_texelAlpha = static_cast<u32>(ceilf(gDP.blendColor.a / alpha * 255.0f - 0.01f));
	}
	return alpha * 0.5f;
}

// The RDP draws every pixel that a rectangle touches, so many games end the pieces of a picture a quarter of a pixel
// early. At higher resolutions a line stayed open there. A piece that starts on a whole pixel also ends on one. Only a
// scaled picture that ends with its texture keeps its exact size.
static
f32 _pieceEnd(f32 _ul, f32 _lr, f32 _st, f32 _step, f32 _tileUl, f32 _tileLr, u32 _clamp, u32 _mask)
{
	const f32 end = ceilf(_lr);
	if (end == _lr || _ul != floorf(_ul))
		return _lr;
	const f32 from = _st + (_lr - _ul) * _step - _tileUl;
	const f32 to = _st + (end - _ul) * _step - _tileUl;
	if (fabsf(_step) != 1.0f && (_clamp != 0 || _mask == 0) && (to < 0.0f || to > _tileLr - _tileUl + 1.0f))
		return _lr;
	if (_mask != 0) {
		// (not into the next repeat)
		const f32 size = static_cast<f32>(1U << _mask);
		if (_step > 0.0f ? ceilf(to / size) > ceilf(from / size) : floorf(to / size) < floorf(from / size))
			return _lr;
	}
	return end;
}

// Pieces of a translucent picture often share a column or a row of pixels, where the earlier one ends inside the pixel. The
// console blends both there. But it also keeps how much of the pixel is covered, and its video output filters such a line
// out again (Mario Party 3's Ridiculous Relay). Here the later piece starts where the earlier one ends.
class TranslucentPieces
{
public:
	void clear() { m_num = 0; }

	void add(f32 & _ulx, f32 & _uly, f32 _lrx, f32 _lry, bool _partX, bool _partY, s16 & _s, s16 & _t, f32 _dsdx, f32 _dtdy, const gDPTile & _tile)
	{
		// (coverage that wraps around is what leaves the pixel partly covered)
		if (gDP.otherMode.AAEnable == 0 || gDP.otherMode.forceBlender == 0 || gDP.otherMode.imageRead == 0 ||
			gDP.otherMode.cvgDest != 1)
			return;
		const gDPLoadTileInfo & info = gDP.loadInfo[_tile.tmem & (gDP.otherMode.textureLUT == G_TT_NONE ? 0x1FF : 0xFF)];
		const f32 s = _FIXED2FLOAT(_s, 5), t = _FIXED2FLOAT(_t, 5);
		const Piece now = { _ulx, _uly, _lrx, _lry, s, t, _dsdx, _dtdy, _partX, _partY, gDP.colorImage.address, info.texAddress,
			gDP.otherMode.h, gDP.otherMode.l, gDP.combine.mux };
		const f32 width = static_cast<f32>((static_cast<u32>(info.texWidth) << info.size) >> _tile.size);
		for (u32 i = 0; i < std::min(m_num, static_cast<u32>(m_pieces.size())); ++i) {
			const Piece & p = m_pieces[(m_num - 1 - i) % m_pieces.size()];
			if (p.image != now.image || p.texture != now.texture || p.modeH != now.modeH || p.modeL != now.modeL ||
				p.mux != now.mux || p.dsdx != _dsdx || p.dtdy != _dtdy)
				continue;
			if (p.partX && p.uly == now.uly && p.lry == now.lry && p.ulx < _ulx && _ulx < p.lrx && p.lrx - _ulx <= 1.0f && p.lrx < _lrx &&
				fabsf(p.t - t) < 0.5f && _goesOn(p.s + (_ulx - p.ulx) * _dsdx, s, width)) {
				_s = static_cast<s16>(_s + static_cast<s32>((p.lrx - _ulx) * _dsdx * 32.0f));
				_ulx = p.lrx;
				break;
			}
			if (p.partY && p.ulx == now.ulx && p.lrx == now.lrx && p.uly < _uly && _uly < p.lry && p.lry - _uly <= 1.0f && p.lry < _lry &&
				fabsf(p.s - s) < 0.5f && _goesOn(p.t + (_uly - p.uly) * _dtdy, t, 0.0f)) {
				_t = static_cast<s16>(_t + static_cast<s32>((p.lry - _uly) * _dtdy * 32.0f));
				_uly = p.lry;
				break;
			}
		}
		m_pieces[m_num++ % m_pieces.size()] = now;
	}

private:
	struct Piece {
		f32 ulx, uly, lrx, lry, s, t, dsdx, dtdy;
		bool partX, partY;	// ends inside a pixel on the console
		u32 image, texture, modeH, modeL;
		u64 mux;
	};

	// the same texel, or the first one of a picture that starts again
	static bool _goesOn(f32 _there, f32 _st, f32 _width)
	{
		return fabsf(_there - _st) < 0.5f || (_width > 0.0f && fabsf(_st) < 0.5f && fabsf(_there + 1.0f - _width) < 0.5f);
	}

	std::array<Piece, 64> m_pieces;
	u32 m_num = 0;
};

static TranslucentPieces s_translucentPieces;

void gDPTextureRectangle(f32 ulx, f32 uly, f32 lrx, f32 lry, s32 tile, s16 s, s16 t, f32 dsdx, f32 dtdy , bool flip)
{
	if (gDP.otherMode.cycleType == G_CYC_COPY) {
		dsdx /= 4.0f;
		lrx += 1.0f;
		lry += 1.0f;
	} else {
		if (lry - uly < 1.0f)
			lry = ceil(lry);
		const f32 endX = lrx, endY = lry;
		const gDPTile & piece = gDP.tiles[tile];
		const f32 scaleS = calcShiftScaleS(piece), scaleT = calcShiftScaleT(piece);
		auto endS = [&](f32 _ul, f32 _lr) {
			return _pieceEnd(_ul, _lr, _FIXED2FLOAT(s, 5) * scaleS, dsdx * scaleS, piece.fuls, piece.flrs, piece.clamps, piece.masks);
		};
		auto endT = [&](f32 _ul, f32 _lr) {
			return _pieceEnd(_ul, _lr, _FIXED2FLOAT(t, 5) * scaleT, dtdy * scaleT, piece.fult, piece.flrt, piece.clampt, piece.maskt);
		};
		lrx = flip ? endT(ulx, lrx) : endS(ulx, lrx);
		lry = flip ? endS(uly, lry) : endT(uly, lry);
		if (!flip)
			s_translucentPieces.add(ulx, uly, lrx, lry, endX != ceilf(endX), endY != ceilf(endY), s, t, dsdx, dtdy, piece);
	}

	gDPTile *textureTileOrg[2];
	textureTileOrg[0] = gSP.textureTile[0];
	textureTileOrg[1] = gSP.textureTile[1];
	gSP.textureTile[0] = &gDP.tiles[tile];
	gSP.textureTile[1] = needReplaceTex1ByTex0() ? &gDP.tiles[tile] : &gDP.tiles[(tile + 1) & 7];

	// HACK ALERT!
	if (s == 0x4000 && (gDP.colorImage.width + gSP.textureTile[0]->uls < 512))
		s = 0;

	// (Paper Mario draws the picture behind its pause menu so, from s = -1)
	if (FBSplit_Private() && _readsNextTexel()) {
		if (flip)
			t = static_cast<s16>(t + static_cast<s32>(dtdy * 32.0f));
		else
			s = static_cast<s16>(s + static_cast<s32>(dsdx * 32.0f));
	}

	// RMG-K exact load mapping (FBLoadMap.h): whether the tile samples a frame buffer for the texels this rectangle reads
	FBLoadMap_BeginRect(ulx, uly, lrx, lry, _FIXED2FLOAT(s, 5), _FIXED2FLOAT(t, 5), dsdx, dtdy, flip);
	FBLoadMap_Rect(static_cast<u32>(tile), _FIXED2FLOAT(s, 5), _FIXED2FLOAT(t, 5), dsdx, dtdy, lrx - ulx, lry - uly, flip);
	// RMG-K destination fetch (FBLoadMap.h): a tile that reads each pixel's own pixel of the image being drawn
	bool dstFetch1 = false;
	if (FBLoadMap_On()) {
		FBLoadMap_DstFetch(static_cast<u32>(tile), 0, ulx, uly, lrx, lry, _FIXED2FLOAT(s, 5), _FIXED2FLOAT(t, 5), dsdx, dtdy, flip);
		if (gDP.otherMode.cycleType == G_CYC_2CYCLE && gSP.textureTile[1] != gSP.textureTile[0])
			dstFetch1 = FBLoadMap_DstFetch(static_cast<u32>((tile + 1) & 7), 1, ulx, uly, lrx, lry, _FIXED2FLOAT(s, 5),
				_FIXED2FLOAT(t, 5), dsdx, dtdy, flip);
		// RMG-K: the t coordinates the rectangle can reach, widened by the shader's texture rectangle offsets (at most
		// one pixel's step and a texel), for decoding only those rows of a tile bigger than TMEM (TextureCache::update)
		const f32 T = _FIXED2FLOAT(t, 5), T1 = T + dtdy * (flip ? lrx - ulx : lry - uly);
		const f32 m = std::max(std::fabs(dsdx), std::fabs(dtdy)) + 2.0f;
		textureCache().setRectSpan(std::min(T, T1) - m, std::max(T, T1) + m);
	}

	gDP.rectColor = gDPInfo::Color();

	gDP.lastTexRectInfo.ulx = ulx;
	gDP.lastTexRectInfo.lrx = lrx;
	gDP.lastTexRectInfo.uly = uly;
	gDP.lastTexRectInfo.lry = lry;
	gDP.lastTexRectInfo.s = !flip ? s : t;
	gDP.lastTexRectInfo.t = !flip ? t : s;
	gDP.lastTexRectInfo.dsdx = !flip ? dsdx : dtdy;
	gDP.lastTexRectInfo.dtdy = !flip ? dtdy : dsdx;

	{
		f32 S = _FIXED2FLOAT(!flip ? s : t, 5);
		f32 T = _FIXED2FLOAT(!flip ? t : s, 5);
		f32 DSDX = !flip ? dsdx : dtdy;
		f32 DTDY = !flip ? dtdy : dsdx;
		f32 uls = S + (ceilf(ulx) - ulx) * DSDX;
		f32 lrs = S + (ceilf(lrx) - ulx - 1.0f) * DSDX;
		f32 ult = T + (ceilf(uly) - uly) * DTDY;
		f32 lrt = T + (ceilf(lry) - uly - 1.0f) * DTDY;

		if (config.graphics2D.enableTexCoordBounds != 0) {
			gDP.m_texCoordBounds.valid = true;
			gDP.m_texCoordBounds.uls = fmin(uls, lrs);
			gDP.m_texCoordBounds.ult = fmin(ult, lrt);
			gDP.m_texCoordBounds.lrs = fmax(uls, lrs);
			gDP.m_texCoordBounds.lrt = fmax(ult, lrt);
		} else if (!flip)
			_limitToLoadedTexels(gDP.tiles[tile], fmin(uls, lrs), fmin(ult, lrt), fmax(uls, lrs), fmax(ult, lrt));

		const bool wholeTexels = _readsWholeTexels(gDP.tiles[tile], uls, ult, DSDX, DTDY);
		const bool cutOut = _isCutOut(gDP.tiles[tile], wholeTexels);
		const bool shrunk = fabsf(DSDX) > 1.0f || fabsf(DTDY) > 1.0f;
		u32 texelAlpha = 0;
		gDP.m_cutOutAlpha = cutOut && (wholeTexels || !shrunk) ? _cutOutAlpha(gDP.tiles[tile], texelAlpha) : 0.0f;
		if (texelAlpha != 0 && gDP.tiles[tile].format != G_IM_FMT_I) {
			// The texture has a colour of its own where it is transparent: the dark outline of a text, which stays the
			// same wherever the text lies (Smash Remix's training mode)
			gDP.m_cutOutAlpha = 0.0f;
			textureCache().setCutOut(0);
		} else
			textureCache().setCutOut(cutOut ? 4 : 0, texelAlpha);
	}

	GraphicsDrawer & drawer = dwnd().getDrawer();
	GraphicsDrawer::TexturedRectParams params(ulx, uly, lrx, lry, dsdx, dtdy, s, t,
		flip, false, true, frameBufferList().getCurrent());
	if (config.graphics2D.enableNativeResTexrects == 0 && config.graphics2D.correctTexrectCoords != Config::tcDisable)
		drawer.correctTexturedRectParams(params);
	drawer.drawTexturedRect(params);
	textureCache().clearRectSpan();
	FBLoadMap_EndRect();
	// (tile + 1 goes back to what its tile size gives)
	FBLoadMap_DstFetchEnd(static_cast<u32>(tile), false);
	if (dstFetch1)
		FBLoadMap_DstFetchEnd(static_cast<u32>((tile + 1) & 7), true);
	gDP.m_texCoordBounds.valid = false;	// (still set if it was not drawn: the next draw is not to take it)
	gDP.m_cutOutAlpha = 0.0f;

	// RMG-K split mode: whether the rectangle sampled a frame buffer texture (its own tile, not the restored one)
	const int fbTex = gDP.otherMode.cycleType != G_CYC_FILL && gSP.textureTile[0] != nullptr &&
		gSP.textureTile[0]->textureMode == TEXTUREMODE_FRAMEBUFFER ? 1 : 0;
	gSP.textureTile[0] = textureTileOrg[0];
	gSP.textureTile[1] = textureTileOrg[1];

	frameBufferList().setBufferChanged(lry, fbTex, uly);

	if (flip)
		DebugMsg( DEBUG_NORMAL, "gDPTextureRectangleFlip( %f, %f, %f, %f, %i, %f, %f, %f, %f);\n",
				  ulx, uly, lrx, lry, tile, s/32.0f, t/32.0f, dsdx, dtdy );
	else
		DebugMsg( DEBUG_NORMAL, "gDPTextureRectangle( %f, %f, %f, %f, %i, %f, %f, %f, %f );\n",
				  ulx, uly, lrx, lry, tile, s/32.0f, t/32.0f, dsdx, dtdy);
	gSP.tri_num += 2;
}

void gDPFullSync()
{
	s_translucentPieces.clear();
	enum
	{
		DPC_STATUS_XBUS_DMEM_DMA = 0x001,	// Bit  0: xbus_dmem_dma
		DPC_STATUS_FREEZE = 0x002,			// Bit  1: Freeze
		DPC_STATUS_FLUSH = 0x004,			// Bit  2: Flush
		DPC_STATUS_START_GCLK = 0x008,		// Bit  3: Start GCLK
		DPC_STATUS_TMEM_BUSY = 0x010,		// Bit  4: TMEM busy
		DPC_STATUS_PIPE_BUSY = 0x020,		// Bit  5: Pipe busy
		DPC_STATUS_CMD_BUSY = 0x040,		// Bit  6: CMD busy
		DPC_STATUS_CBUF_READY = 0x080,		// Bit  7: CBUF ready
		DPC_STATUS_DMA_BUSY = 0x100,		// Bit  8: DMA busy
		DPC_STATUS_END_VALID = 0x200,		// Bit  9: End valid
		DPC_STATUS_START_VALID = 0x400,		// Bit 10: Start valid
	};

	if (config.frameBufferEmulation.copyAuxToRDRAM != 0) {
		frameBufferList().copyAux();
		frameBufferList().removeAux();
	}

	dwnd().getDrawer().flush();
	dwnd().getDrawer().dropRenderState();

	frameBufferList().updateCurrentBufferEndAddress();
	// RMG-K split mode: the colour image is finished (early presentation)
	FBSplit_NoteFullSync();

	FrameBuffer * pCurrentBuffer = frameBufferList().getCurrent();
	if (pCurrentBuffer != nullptr)
		pCurrentBuffer->copyDepthTexture();
	if ((config.frameBufferEmulation.copyToRDRAM != Config::ctDisable || (config.generalEmulation.hacks & hack_subscreen) != 0) &&
		!FBInfo::fbInfo.isSupported() &&
		pCurrentBuffer != nullptr &&
		!pCurrentBuffer->isAuxiliary()
	)
		FrameBuffer_CopyToRDRAM(gDP.colorImage.address, config.frameBufferEmulation.copyToRDRAM == Config::ctSync);

	if (RSP.LLE) {
		if (config.frameBufferEmulation.copyDepthToRDRAM != Config::cdDisable && !FBInfo::fbInfo.isSupported())
			FrameBuffer_CopyDepthBuffer(gDP.colorImage.address);
	}

	*REG.MI_INTR |= MI_INTR_DP;
	*REG.DPC_STATUS &= ~(DPC_STATUS_PIPE_BUSY | DPC_STATUS_CMD_BUSY | DPC_STATUS_START_GCLK);
	CheckInterrupts();

	DebugMsg( DEBUG_NORMAL, "gDPFullSync();\n" );
}

void gDPTileSync()
{
	DebugMsg( DEBUG_NORMAL | DEBUG_IGNORED, "gDPTileSync();\n" );
}

void gDPPipeSync()
{
	DebugMsg( DEBUG_NORMAL | DEBUG_IGNORED, "gDPPipeSync();\n" );
}

void gDPLoadSync()
{
	DebugMsg( DEBUG_NORMAL | DEBUG_IGNORED, "gDPLoadSync();\n" );
}

void gDPNoOp()
{
	DebugMsg( DEBUG_NORMAL | DEBUG_IGNORED, "gDPNoOp();\n" );
}

LLETriangle::LLETriangle()
{
	m_textureTileOrg[0] = gSP.textureTile[0];
	m_textureTileOrg[1] = gSP.textureTile[1];
	m_textureScaleOrg[0] = m_textureScaleOrg[1] = 1.0f;
}

LLETriangle& LLETriangle::get()
{
	static LLETriangle lleTriangle;
	return lleTriangle;
}

void LLETriangle::start(u32 _tile)
{
	if (!m_flushed)
		return;
	m_textureTileOrg[0] = gSP.textureTile[0];
	m_textureTileOrg[1] = gSP.textureTile[1];
	m_textureScaleOrg[0] = gSP.texture.scales;
	m_textureScaleOrg[1] = gSP.texture.scalet;
	gSP.texture.tile = _tile;
	gSP.textureTile[0] = &gDP.tiles[_tile];
	gSP.textureTile[1] = needReplaceTex1ByTex0() ? &gDP.tiles[_tile] : &gDP.tiles[(_tile + 1) & 7];
	gSP.texture.scales = 1.0f;
	gSP.texture.scalet = 1.0f;
	m_flushed = false;
}

void LLETriangle::flush(u32 _cmd)
{
	if (_cmd >= 0x08 && _cmd <= 0x0f)
		return;

	GraphicsDrawer & drawer = dwnd().getDrawer();
	if (drawer.getDMAVerticesCount() > 0) {
		drawer.drawScreenSpaceTriangle(drawer.getDMAVerticesCount(), graphics::drawmode::TRIANGLES);
	}
	gSP.textureTile[0] = m_textureTileOrg[0];
	gSP.textureTile[1] = m_textureTileOrg[1];
	gSP.texture.scales = m_textureScaleOrg[0];
	gSP.texture.scalet = m_textureScaleOrg[1];
	m_flushed = true;
}

void LLETriangle::draw(bool _shade, bool _texture, bool _zbuffer, u32 * _pData)
{
	DebugMsg(DEBUG_NORMAL, "gDPLLETriangle shade: %d, texture: %d, zbuffer: %d\n",
		int(_shade), int(_texture), int(_zbuffer));

	gSP.texture.level = _SHIFTR(_pData[0], 19, 3);
	const u32 tile = _SHIFTR(_pData[0], 16, 3);
	if (tile != m_tile)
		flush(0);
	m_tile = tile;
//	const int flip = (_pData[0] & 0x800000) >> 23; // unused
	start(tile);

	s32* pDataSigned = reinterpret_cast<s32*>(_pData);
	int yl = SIGN(pDataSigned[0], 14);
	int ym = pDataSigned[1] >> 16;
	ym = SIGN(ym, 14);
	int yh = SIGN(pDataSigned[1], 14);

	int xl = SIGN(pDataSigned[2], 28);
	int xh = SIGN(pDataSigned[4], 28);
	int xm = SIGN(pDataSigned[6], 28);

	const int dxldy = SIGN(pDataSigned[3], 30);
	const int dxhdy = SIGN(pDataSigned[5], 30);
	const int dxmdy = SIGN(pDataSigned[7], 30);

	yh &= ~3;

	int r = 0xff, g = 0xff, b = 0xff, a = 0xff;
	int drdx = 0, dgdx = 0, dbdx = 0, dadx = 0;
	int drde = 0, dgde = 0, dbde = 0, dade = 0;

	if (_shade) {
		r = static_cast<int>((_pData[8] & 0xffff0000) | ((_pData[12] >> 16) & 0x0000ffff));
		g = static_cast<int>(((_pData[8] << 16) & 0xffff0000) | (_pData[12] & 0x0000ffff));
		b = static_cast<int>((_pData[9] & 0xffff0000) | ((_pData[13] >> 16) & 0x0000ffff));
		a = static_cast<int>(((_pData[9] << 16) & 0xffff0000) | (_pData[13] & 0x0000ffff));
		drdx = static_cast<int>((_pData[10] & 0xffff0000) | ((_pData[14] >> 16) & 0x0000ffff));
		dgdx = static_cast<int>(((_pData[10] << 16) & 0xffff0000) | (_pData[14] & 0x0000ffff));
		dbdx = static_cast<int>((_pData[11] & 0xffff0000) | ((_pData[15] >> 16) & 0x0000ffff));
		dadx = static_cast<int>(((_pData[11] << 16) & 0xffff0000) | (_pData[15] & 0x0000ffff));
		drde = static_cast<int>((_pData[16] & 0xffff0000) | ((_pData[20] >> 16) & 0x0000ffff));
		dgde = static_cast<int>(((_pData[16] << 16) & 0xffff0000) | (_pData[20] & 0x0000ffff));
		dbde = static_cast<int>((_pData[17] & 0xffff0000) | ((_pData[21] >> 16) & 0x0000ffff));
		dade = static_cast<int>(((_pData[17] << 16) & 0xffff0000) | (_pData[21] & 0x0000ffff));
	}

	int s = 0, t = 0, w = 0x30000;
	int dsdx = 0, dtdx = 0, dwdx = 0;
	int dsde = 0, dtde = 0, dwde = 0;
	if (_texture) {
		s = static_cast<int>((_pData[24] & 0xffff0000) | ((_pData[28] >> 16) & 0x0000ffff));
		t = static_cast<int>(((_pData[24] << 16) & 0xffff0000) | (_pData[28] & 0x0000ffff));
		w = static_cast<int>((_pData[25] & 0xffff0000) | ((_pData[29] >> 16) & 0x0000ffff));
		dsdx = static_cast<int>((_pData[26] & 0xffff0000) | ((_pData[30] >> 16) & 0x0000ffff));
		dtdx = static_cast<int>(((_pData[26] << 16) & 0xffff0000) | (_pData[30] & 0x0000ffff));
		dwdx = static_cast<int>((_pData[27] & 0xffff0000) | ((_pData[31] >> 16) & 0x0000ffff));
		dsde = static_cast<int>((_pData[32] & 0xffff0000) | ((_pData[36] >> 16) & 0x0000ffff));
		dtde = static_cast<int>(((_pData[32] << 16) & 0xffff0000) | (_pData[36] & 0x0000ffff));
		dwde = static_cast<int>((_pData[33] & 0xffff0000) | ((_pData[37] >> 16) & 0x0000ffff));
	}

	int z = 0xffff0000;
	int dzdx = 0, dzde = 0;
	if (_zbuffer) {
		z = pDataSigned[40];
		dzdx = pDataSigned[41];
		dzde = pDataSigned[42];
	}

	std::array<SPVertex, 8> vertices;

	auto cscale = [](int c) {
		return _FIXED2FLOATCOLOR((((c) > 0x3ff0000 ? 0x3ff0000 : ((c) < 0 ? 0 : (c))) >> 18), 8);
	};

	f32 rf = cscale(r << 2);
	f32 gf = cscale(g << 2);
	f32 bf = cscale(b << 2);
	f32 af = cscale(a << 2);
	f32 wf = f32(w) / f32(0xffff0000);
	f32 zf = f32(z) / f32(0xffff0000);
	f32 sf = f32(s) / f32(1 << 18);
	f32 tf = f32(t) / f32(1 << 18);

	f32 drdef = _FIXED2FLOAT(((drde >> 2) & ~1), 16) / 255.0f;
	f32 dgdef = _FIXED2FLOAT(((dgde >> 2) & ~1), 16) / 255.0f;
	f32 dbdef = _FIXED2FLOAT(((dbde >> 2) & ~1), 16) / 255.0f;
	f32 dadef = _FIXED2FLOAT(((dade >> 2) & ~1), 16) / 255.0f;
	f32 dwdef = f32(dwde >> 2) / f32(0xffff0000);
	f32 dzdef = f32(dzde >> 2) / f32(0xffff0000);

	f32 dsdef = f32(dsde >> 2) / f32(1 << 18);
	f32 dtdef = f32(dtde >> 2) / f32(1 << 18);

	f32 drdxf = _FIXED2FLOAT(drdx, 16) / 255.0f;
	f32 dgdxf = _FIXED2FLOAT(dgdx, 16) / 255.0f;
	f32 dbdxf = _FIXED2FLOAT(dbdx, 16) / 255.0f;
	f32 dadxf = _FIXED2FLOAT(dadx, 16) / 255.0f;

	f32 dwdxf = f32(dwdx >> 2) / f32(0xffff0000);
	f32 dzdxf = f32(dzdx >> 2) / f32(0xffff0000);

	f32 dsdxf = _FIXED2FLOAT(((dsdx >> 2) & ~1), 16);
	f32 dtdxf = _FIXED2FLOAT(((dtdx >> 2) & ~1), 16);

	f32 xhf = _FIXED2FLOAT((xh & ~0x1), 16);
	f32 xmf = _FIXED2FLOAT((xm & ~0x1), 16);

	f32 yhf = f32(yh);
	f32 ymf = f32(ym);
	f32 ylf = f32(yl);
	f32 hk = _FIXED2FLOAT(((dxhdy >> 2) & ~0x1), 16);
	f32 mk = _FIXED2FLOAT(((dxmdy >> 2) & ~0x1), 16);
	f32 hc = xhf - hk * yhf;
	f32 mc = xmf - mk * yhf;

	auto updateVtx = [&](SPVertex * vtx, f32 diffY, f32 diffx)
	{
		if (_shade) {
			auto colorClamp = [](f32 c) -> f32
			{
				f32 res;
				if (c < 0.0f)
					res = 0.0f;
				else if (c > 1.0f)
					res = 1.0f;
				else
					res = static_cast<f32>(c);
				return res;
			};

			vtx->r = colorClamp(rf + drdef * diffY + drdxf * diffx);
			vtx->g = colorClamp(gf + dgdef * diffY + dgdxf * diffx);
			vtx->b = colorClamp(bf + dbdef * diffY + dbdxf * diffx);
			vtx->a = colorClamp(af + dadef * diffY + dadxf * diffx);
		}

		if (_zbuffer) {
			//((gDP.otherMode.depthSource == G_ZS_PRIM) ? gDP.primDepth.z : f32(u32(z)) / 0xffff0000)
			vtx->z = (gDP.otherMode.depthSource == G_ZS_PRIM) ?
				gDP.primDepth.z :
				static_cast<f32>((zf + dzdef * diffY + dzdxf * diffx * 4.0f)*2.0f);
			//if (vtx->z < 0.0f)
			//	vtx->z = 1.0f + vtx->z - ceil(vtx->z);
		} else
			vtx->z = 0.0f;

		if (_texture) {
			if (gDP.otherMode.texturePersp != 0) {
				f32 vw = wf + dwdef * diffY + dwdxf * diffx * 4.0f;
				vtx->w = static_cast<f32>(1.0f / (vw > 0.0f ? vw : (1.0f + vw - ceil(vw))));
				//vtx->w = static_cast<f32>(1.0f / vw);
				if (vw <= 0.0f) {
					// TODO fix with proper coords
					vtx->s = static_cast<f32>(1 << gSP.textureTile[0]->masks);
					vtx->t = static_cast<f32>(1 << gSP.textureTile[0]->maskt);
				} else {
					vtx->s = static_cast<f32>((sf + dsdef * diffY + dsdxf*diffx) / vw * 0.0625f);
					vtx->t = static_cast<f32>((tf + dtdef * diffY + dtdxf*diffx) / vw * 0.0625f);
				}
			} else {
				vtx->w = 1.0f;
				vtx->s = static_cast<f32>((sf + dsdef * diffY + dsdxf*diffx) * 0.125f);
				vtx->t = static_cast<f32>((tf + dtdef * diffY + dtdxf*diffx) * 0.125f);
			}
		} else
			vtx->w = 1.0f;
		//assert(!isnan(vtx->x));
	};

	u32 vtxCount = 0;
	if (fabs(hk - mk) < 0.00000001f) {
		SPVertex * vtx = &vertices[vtxCount++];
		vtx->x = static_cast<f32>(hk * yhf + hc);
		vtx->y = static_cast<f32>(yhf * 0.25f);
		updateVtx(vtx, 0.0f, 0.0f);

		if (mc != hc) {
			vtx = &vertices[vtxCount++];
			vtx->x = static_cast<f32>(mk * yhf + mc);
			vtx->y = static_cast<f32>(yhf * 0.25f);
			updateVtx(vtx, 0.0f, (mc - hc));
		}

		f32 diffym = (ymf - yhf);
		f32 xhym = (hk * ymf + hc);
		f32 xmym = (mk * ymf + mc);
		f32 diffxm = (xmym - xhym);

#if 1
		f32 vw = wf + dwdef * diffym + dwdxf * diffxm * 4.0f;
		if (vw <= 0.0f) {
			f32 xhyf, xmyf, diffyf, diffxf;
			f32 yf = ymf;
			do {
				yf -= 1.0f;
				diffyf = (yf - yhf);
				xhyf = hk * yf + hc;
				xmyf = mk * yf + mc;
				diffxf = xmyf - xhyf;
				vw = wf + dwdef * diffyf + dwdxf * diffxf * 4.0f;
			} while (vw <= 0.0f && yf > yhf);

			SPVertex * vtx = &vertices[vtxCount++];
			vtx->x = static_cast<f32>(xhyf);
			vtx->y = static_cast<f32>(yf * 0.25f);
			updateVtx(vtx, diffyf, 0.0f);

			vtx = &vertices[vtxCount++];
			vtx->x = static_cast<f32>(xmyf);
			vtx->y = static_cast<f32>(yf * 0.25f);
			updateVtx(vtx, diffyf, diffxf);
		}
#endif

		vtx = &vertices[vtxCount++];
		vtx->x = static_cast<f32>(xhym);
		vtx->y = static_cast<f32>(ymf * 0.25f);
		updateVtx(vtx, diffym, 0.0f);

		vtx = &vertices[vtxCount++];
		vtx->x = static_cast<f32>(xmym);
		vtx->y = static_cast<f32>(ymf * 0.25f);
		updateVtx(vtx, diffym, diffxm);

		if (dxldy != dxmdy && ym < yl) {
			f32 xlf = _FIXED2FLOAT((xl & ~1), 16);
			f32 lk = _FIXED2FLOAT(((dxldy >> 2) & ~1), 16);
			f32 lc = xlf - lk * ym;
			f32 y4f = (lc - hc) / (hk - lk);
			vtx = &vertices[vtxCount++];
			vtx->x = static_cast<f32>(hk * y4f + hc);
			vtx->y = static_cast<f32>(y4f * 0.25f);
			updateVtx(vtx, (y4f - yhf), 0.0f);
		}
	} else {
		f32 y0f = (mc - hc) / (hk - mk);

		SPVertex * vtx = &vertices[vtxCount++];
		vtx->x = static_cast<f32>(hk * y0f + hc);
		vtx->y = static_cast<f32>(y0f * 0.25f);
		updateVtx(vtx, (y0f - yhf), 0.0f);

		f32 y1f = ymf;
		f32 xlf = _FIXED2FLOAT((xl & ~1), 16);
		f32 lk = _FIXED2FLOAT(((dxldy >> 2) & ~1), 16);
		f32 lc = xlf - lk * y1f;

		//f32 lc = xt - lk * yf;
		//if ((dxldy >> 2) == (dxmdy >> 2))
		//	y1f = (lc - hc) / (hk - lk);
		//else
		//	y1f = (lc - mc) / (mk - lk);

		//if (y1f < ymf)
		//	y1f = ymf;

		vtx = &vertices[vtxCount++];
		vtx->x = static_cast<f32>(xlf);
		vtx->y = static_cast<f32>(y1f * 0.25f);

		f32 x1f = hk * y1f + hc;
		f32 diffx1 = xlf - x1f;

#if 0
		if ((dxldy >> 2) == (dxmdy >> 2))
			y1f = (lc - hc) / (hk - lk);
		else
			y1f = (lc - mc) / (mk - lk);
#endif

		f32 diffy1 = (y1f - yhf);
		updateVtx(vtx, diffy1, diffx1);

#if 1
		f32 vw1 = wf + dwdef * diffy1 + dwdxf * diffx1 * 4.0f;
		if (vw1 <= 0.0f) {
			f32 y1_1f = y1f;
			f32 vw1_1 = vw1;
			f32 x1_1f = x1f;
			f32 x1_2f = xlf;
			f32 diffy1_1 = diffy1;
			f32 diffx1_1 = diffx1;
			do {
				y1_1f += 1.0f;
				diffy1_1 = (y1_1f - yhf);
				x1_1f = hk * y1_1f + hc;
				x1_2f = lk * y1_1f + lc;
				diffx1_1 = x1_2f - x1_1f;
				vw1_1 = wf + dwdef * diffy1_1 + dwdxf * diffx1_1 * 4.0f;
			} while (vw1_1 <= 0.0f && y1_1f < ylf);

			vtx = &vertices[vtxCount++];
			vtx->x = static_cast<f32>(x1_1f);
			vtx->y = static_cast<f32>(y1_1f * 0.25f);
			updateVtx(vtx, diffy1_1, 0.0f);

			vtx = &vertices[vtxCount++];
			vtx->x = static_cast<f32>(x1_2f);
			vtx->y = static_cast<f32>(y1_1f * 0.25f);
			updateVtx(vtx, diffy1_1, diffx1_1);

		}
#endif

		if (hk == lk) {
			f32 lrx = lk * ylf + lc;
			vtx = &vertices[vtxCount++];
			vtx->x = static_cast<f32>(lrx);
			vtx->y = static_cast<f32>(ylf * 0.25f - (vertices[1].y - vertices[0].y));
			f32 ydiff = (vtx->y*4.0f - yhf);
			updateVtx(vtx, ydiff, diffx1);

			vtx = &vertices[vtxCount++];
			vtx->x = static_cast<f32>(lrx);
			vtx->y = static_cast<f32>(ylf*0.25f);
			ydiff = (ylf - yhf);

			f32 x2f = hk * ylf + hc;
			f32 diffx2 = vtx->x - x2f;
			updateVtx(vtx, ydiff, diffx2);
		} else if (mk == lk) {
			vtx = &vertices[vtxCount++];
			vtx->x = static_cast<f32>(hk * ylf + hc);
			vtx->y = static_cast<f32>(ylf * 0.25f);
			updateVtx(vtx, (ylf - yhf), 0.0f);
		} else {
			f32 y2f = ylf;

			if (yl == ym) {
				y2f = (lc - mc) / (mk - lk);
			} else {
				y2f = (lc - hc) / (hk - lk);
			}

			vtx = &vertices[vtxCount++];
			vtx->x = static_cast<f32>(hk * y2f + hc);
			vtx->y = static_cast<f32>(y2f * 0.25f);
			updateVtx(vtx, (y2f - yhf), 0.0f);
		}
	}

	if (_texture)
		gDP.changed |= CHANGED_TILE;
	if (_zbuffer)
		gSP.geometryMode |= G_ZBUFFER;

	GraphicsDrawer & drawer = dwnd().getDrawer();

	for (u32 i = 0; i < vtxCount - 2; ++i) {
		for (u32 j = 0; j < 3; ++j) {
			SPVertex & v = drawer.getCurrentDMAVertex();
			v = vertices[i + j];
		}
	}
}

void gDPTriFill(u32 w0, u32 w1)
{
	u32 ewdata[44];
	memcpy(&ewdata[0], RDP.cmd_data + RDP.cmd_cur, 8 * sizeof(s32));
	memset(&ewdata[8], 0, 36 * sizeof(s32));
	LLETriangle::get().draw(0, 0, 0, ewdata);
	DebugMsg( DEBUG_NORMAL, "trifill\n");
}

void gDPTriShade(u32 w0, u32 w1)
{
	u32 ewdata[44];
	memcpy(&ewdata[0], RDP.cmd_data + RDP.cmd_cur, 24 * sizeof(s32));
	memset(&ewdata[24], 0, 20 * sizeof(s32));
	LLETriangle::get().draw(1, 0, 0, ewdata);
	DebugMsg( DEBUG_NORMAL, "trishade\n");
}

void gDPTriTxtr(u32 w0, u32 w1)
{
	u32 ewdata[44];
	memcpy(&ewdata[0], RDP.cmd_data + RDP.cmd_cur, 8 * sizeof(s32));
	memset(&ewdata[8], 0, 16 * sizeof(s32));
	memcpy(&ewdata[24], RDP.cmd_data + RDP.cmd_cur + 8, 16 * sizeof(s32));
	memset(&ewdata[40], 0, 4 * sizeof(s32));
	LLETriangle::get().draw(0, 1, 0, ewdata);
	DebugMsg(DEBUG_NORMAL, "tritxtr\n");
}

void gDPTriShadeTxtr(u32 w0, u32 w1)
{
	u32 ewdata[44];
	memcpy(&ewdata[0], RDP.cmd_data + RDP.cmd_cur, 40 * sizeof(s32));
	memset(&ewdata[40], 0, 4 * sizeof(s32));
	LLETriangle::get().draw(1, 1, 0, ewdata);
	DebugMsg( DEBUG_NORMAL, "trishadetxtr\n");
}

void gDPTriFillZ(u32 w0, u32 w1)
{
	u32 ewdata[44];
	memcpy(&ewdata[0], RDP.cmd_data + RDP.cmd_cur, 8 * sizeof(s32));
	memset(&ewdata[8], 0, 32 * sizeof(s32));
	memcpy(&ewdata[40], RDP.cmd_data + RDP.cmd_cur + 8, 4 * sizeof(s32));
	LLETriangle::get().draw(0, 0, 1, ewdata);
	DebugMsg( DEBUG_NORMAL, "trifillz\n");
}

void gDPTriShadeZ(u32 w0, u32 w1)
{
	u32 ewdata[44];
	memcpy(&ewdata[0], RDP.cmd_data + RDP.cmd_cur, 24 * sizeof(s32));
	memset(&ewdata[24], 0, 16 * sizeof(s32));
	memcpy(&ewdata[40], RDP.cmd_data + RDP.cmd_cur + 24, 4 * sizeof(s32));
	LLETriangle::get().draw(1, 0, 1, ewdata);
	DebugMsg( DEBUG_NORMAL, "trishadez\n");
}

void gDPTriTxtrZ(u32 w0, u32 w1)
{
	u32 ewdata[44];
	memcpy(&ewdata[0], RDP.cmd_data + RDP.cmd_cur, 8 * sizeof(s32));
	memset(&ewdata[8], 0, 16 * sizeof(s32));
	memcpy(&ewdata[24], RDP.cmd_data + RDP.cmd_cur + 8, 16 * sizeof(s32));
	memcpy(&ewdata[40], RDP.cmd_data + RDP.cmd_cur + 24, 4 * sizeof(s32));
	LLETriangle::get().draw(0, 1, 1, ewdata);
	DebugMsg( DEBUG_NORMAL, "tritxtrz\n");
}

void gDPTriShadeTxtrZ(u32 w0, u32 w1)
{
	u32 ewdata[44];
	memcpy(&ewdata[0], RDP.cmd_data + RDP.cmd_cur, 44 * sizeof(s32));
	LLETriangle::get().draw(1, 1, 1, ewdata);
	DebugMsg( DEBUG_NORMAL, "trishadetxtrz\n");
}
