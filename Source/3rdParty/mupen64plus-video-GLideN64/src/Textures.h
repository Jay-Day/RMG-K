#ifndef TEXTURES_H
#define TEXTURES_H

#include <array>
#include <list>
#include <map>
#include <unordered_map>
#include <vector>
#include <stddef.h> // for size_t

#include "CRC.h"
#include "convert.h"
#include "Graphics/ObjectHandle.h"
#include "Graphics/Parameter.h"

typedef u32 (*GetTexelFunc)(u16 offset, u16 x, u16 i, u8 palette);
typedef u32 (*GetTexelFuncBG)(u64 *src, u16 x, u16 i, u8 palette);
struct GHQTexInfo;
struct gDPTile;

struct CachedTexture
{
	CachedTexture(graphics::ObjectHandle _name) : name(_name), max_level(0), frameBufferTexture(fbNone), bHDTexture(false) {}

	graphics::ObjectHandle name;
	u64		crc = 0;
//	float	fulS, fulT;
//	WORD	ulS, ulT, lrS, lrT;
	float	offsetS{ 0 }, offsetT{ 0 };
	u8		maskS{ 0 }, maskT{ 0 };
	u8		clampS{ 0 }, clampT{ 0 };
	u8		mirrorS{ 0 }, mirrorT{ 0 };
	u16		line{ 0 };
	u16		size{ 0 };
	u16		format{ 0 };
	u32		tMem{ 0 };
	u32		palette{ 0 };
	u16		width{ 0 }, height{ 0 };			  // N64 width and height
	u16		clampWidth{ 0 }, clampHeight{ 0 };  // Size to clamp to
	f32		scaleS{ 0 }, scaleT{ 0 };			  // Scale to map to 0.0-1.0
	f32     hdRatioS{ 0 }, hdRatioT{ 0 };       // HD / N64 width and height
	f32		shiftScaleS{ 0 }, shiftScaleT{ 0 }; // Scale to shift
	u32		textureBytes{ 0 };

	u32		address{ 0 };
	u8		max_level;
	u16		mipmapAtlasWidth{ 0 };
	u16		mipmapAtlasHeight{ 0 };
	enum {
		fbNone = 0,
		fbOneSample = 1,
		fbMultiSample = 2
	} frameBufferTexture;
	bool bHDTexture;
};

struct TextureCache
{
	CachedTexture * current[2];

	void init();
	void destroy();
	void clear();
	CachedTexture * addFrameBufferTexture(graphics::Parameter _target);
	void removeFrameBufferTexture(CachedTexture * _pTexture);
	// RMG-K split mode: frame buffer textures kept through a window change (the GL context stays):
	// held out of the cache while it is destroyed, then put back (the textures keep their addresses)
	void holdFrameBufferTexture(CachedTexture * _pTexture);
	void restoreHeldTextures();
	void activateTexture(u32 _t, CachedTexture *_pTexture);
	void activateDummy(u32 _t);
	// RMG-K: the dummy texture bound and made current (a frame buffer texture that no longer exists)
	void activateDummyCurrent(u32 _t) { activateDummy(_t); current[_t] = m_pDummy; }
	void activateMSDummy(u32 _t);
	void update(u32 _t);
	// is what is drawn next a cut-out (gDPTextureRectangle, gDPIsCutOutTriangle)?
	// _quarters: how much of the colour of its transparent texels is replaced (0: none, 4: all)
	// _alpha: if all is replaced, texels with less alpha (of 255) than this get none, the others all (0: they keep theirs)
	void setCutOut(u32 _quarters, u32 _alpha = 0);
	void toggleDumpTex();
	// RMG-K split and lock modes: the t coordinates the texture rectangle being drawn can reach ([_t0, _t1] before the
	// tile shift, the shader's offsets included); cleared after the draw
	void setRectSpan(f32 _t0, f32 _t1) { m_rectSpan = { true, _t0, _t1 }; }
	void clearRectSpan();
	// RMG-K split and lock modes: texel (_x, _y) of the tile bound to _t, decoded from TMEM as RGBA8 (red in the low
	// byte). Not for 32-bit or YUV tiles
	u32 texel(u32 _t, u32 _x, u32 _y) const;

	static TextureCache & get();

private:
	TextureCache()
		: m_pDummy(nullptr)
		, m_pMSDummy(nullptr)
		, m_hits(0)
		, m_misses(0)
		, m_curUnpackAlignment(4)
		, m_toggleDumpTex(false)
	{
		current[0] = nullptr;
		current[1] = nullptr;
		CRC_Init();
	}
	TextureCache(const TextureCache &) = delete;

	void _checkCacheSize();
	void _checkHdTexLimit();
	CachedTexture * _addTexture(u64 _crc64);
	void _loadFast(u32 _tile, CachedTexture *_pTexture);
	void _loadAccurate(u32 _tile, CachedTexture *_pTexture);
	bool _loadHiresTexture(u32 _tile, CachedTexture *_pTexture, u64 & _ricecrc, u64 & _strongcrc);
	void _loadBackground(CachedTexture *pTexture);
	bool _loadHiresBackground(CachedTexture *_pTexture, u64 & _ricecrc);
	void _loadDepthTexture(CachedTexture * _pTexture, u16* _pDest);
	void _updateBackground();
	void _initDummyTexture(CachedTexture * _pDummy);
	void _getTextureDestData(CachedTexture& tmptex, u32* pDest, graphics::Parameter glInternalFormat, GetTexelFunc GetTexel, u16* pLine,
		u16 _y0 = 0, u16 _h = 0);
	bool _rectRows(u32 _t, const gDPTile & _tile, u32 _width, u32 _height, u32 (&_rows)[2]) const;
	u64 _decodeRectRows(u32 _t, const gDPTile & _tile, const void * _params, u32 _paramsSize, u32 _width, u32 _height,
		u32 _clampWidth, u32 _clampHeight, const u32 (&_rows)[2], graphics::Parameter & _format, graphics::Parameter & _type);
	void _updateCachedTexture(const GHQTexInfo & _info, CachedTexture *_pTexture, u16 widthOrg, u16 heightOrg);

	typedef std::list<CachedTexture> Textures;
	typedef std::unordered_map<u64, Textures::iterator> Texture_Locations;
	typedef std::unordered_map<u32, CachedTexture> FBTextures;
	Textures m_textures;
	Texture_Locations m_lruTextureLocations;
	FBTextures m_fbTextures;
	std::vector<FBTextures::node_type> m_heldFbTextures;
	CachedTexture * m_pDummy;
	CachedTexture * m_pMSDummy;
	u32 m_hits, m_misses;
	s32 m_curUnpackAlignment;
	bool m_toggleDumpTex;
	u32 m_cutOut = 0;	// the quarters, more than 4: and the alpha
	std::vector<u32> m_tempTextureHolder;
	struct RectSpan { bool valid; f32 t0, t1; } m_rectSpan = { false, 0.0f, 0.0f };
	bool m_rectRowsBound = false;

#ifdef VC
	const size_t m_maxCacheSize = 1500u;
#else
	const size_t m_maxCacheSize = 8000u;
#endif
	const u64 m_maxCacheBytes = 256u * 1024u * 1024u;
	u64 m_hdTexCacheSize = 0u;
	u64 m_texCacheSize = 0u;
};

void getTextureShiftScale(u32 tile, const TextureCache & cache, f32 & shiftScaleS, f32 & shiftScaleT);

// Check for situation when Tex0 is used instead of Tex1
bool needReplaceTex1ByTex0();

inline TextureCache & textureCache()
{
	return TextureCache::get();
}

inline u32 pow2( u32 dim )
{
	u32 i = 1;

	while (i < dim) i <<= 1;

	return i;
}

inline u32 powof( u32 dim )
{
	u32 num = 1;
	u32 i = 0;

	while (num < dim)
	{
		num <<= 1;
		i++;
	}

	return i;
}
#endif
