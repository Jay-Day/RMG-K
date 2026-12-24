#ifndef FBLOADMAP_H
#define FBLOADMAP_H

#include "Types.h"

struct FrameBuffer;
struct gDPTile;

// RMG-K exact load mapping (after RT64's TMEM regions). A texture load a frame buffer (or a copy) serves tags the
// TMEM words it filled with the buffer, its place there and its row layout; later TMEM writes cut the tags. A tile
// samples the buffer's texture only when what it can sample lies inside one whole tag of its texel size and row
// width; otherwise it is decoded from TMEM, whose served words first get the buffer's native picture. Picture
// only: nothing here reaches RDRAM or the core.

// one texture load's TMEM write, enough to run it again (gDPReloadTMEM)
struct FBLmLoad {
	u8 type = 0;		// 0 tile, 1 block
	u8 size = 0;		// texel size of the TMEM layout (the load tile's)
	u32 address = 0;	// RDRAM address of the first loaded byte
	u32 bpl = 0;		// tile: bytes from one loaded row to the next in RDRAM
	u32 bpr = 0;		// tile: bytes loaded per row (TMEM layout, rounded to 8)
	u32 rows = 0;		// tile: rows
	u32 cols = 0;		// tile: texels loaded per row
	u32 tmem = 0;		// first TMEM word
	u32 line = 0;		// tile: TMEM words per row
	u32 bytes = 0;		// block: bytes
	u32 dxt = 0;		// block
};

// the load map runs (split and lock modes). Off: GLideN64's rules (a load tile's frame buffer state copied to
// tiles at its first TMEM word, the buffer-wide load origin, the tile load width and size refusals)
bool FBLoadMap_On();
// every tag goes (buffers destroyed, new ROM)
void FBLoadMap_Reset();
// a TMEM write of _words words from word _tmem (wrapping); _rgba32: a 32-bit load (both TMEM halves, wrapping at 256)
void FBLoadMap_Discard(u32 _tmem, u32 _words, bool _rgba32);
// the load _ld, already discarded, was served by _buf (a copy when _fromCopy): _servedBytes of it from the buffer's
// byte _bufOffset on are the buffer's
void FBLoadMap_Insert(FrameBuffer * _buf, bool _fromCopy, const FBLmLoad & _ld, u32 _bufOffset, u32 _servedBytes);
// whether tile _t samples a buffer (sets its textureMode, buffer and offsets). _maxS/_maxT (>= 0): a texture
// rectangle samples tile texels [0, _maxS] x [0, _maxT] only
// Within a list (FBLoadMap_BeginList) an answer from the tile's size alone waits until something uses the tile:
// gDPTile's textureMode, frameBufferAddress, fbFromCopy, fbBufId and fbOffset are only right after
// FBLoadMap_SyncTile. The callers have set CHANGED_TILE or CHANGED_TMEM, so the wait is not seen there
void FBLoadMap_Resolve(u32 _t, s32 _maxS = -1, s32 _maxT = -1);
void FBLoadMap_ResolveAll();
// the answer of _tile (nullptr or a tile not in gDP.tiles: nothing) is worked out if it waits. For a draw's tiles
// (GraphicsDrawer::_syncTiles), and before other code sets or reads those fields
extern u32 g_fbLoadMapWaiting;	// one bit per tile
void FBLoadMap_SyncWaiting(const gDPTile * _tile);
inline void FBLoadMap_SyncTile(const gDPTile * _tile) { if (g_fbLoadMapWaiting != 0) FBLoadMap_SyncWaiting(_tile); }
// a texture rectangle with tile _t: texcoords from (_s, _t0) (texels) by _dsdx, _dtdy over _w x _h pixels (RT64's
// sampled-extent check: the tile may sample the buffer when the texels it reads fit what the load gave)
void FBLoadMap_Rect(u32 _t, f32 _s, f32 _t0, f32 _dsdx, f32 _dtdy, f32 _w, f32 _h, bool _flip);
// from here to FBLoadMap_EndRect a texture rectangle over pixels [_ulx, _lrx) x [_uly, _lry) is drawn: texels only its
// pixels outside the scissor would read do not count for FBLoadMap_Rect and FBLoadMap_DstFetch, and only the TMEM words
// it reads get a native picture. Where the scissor may not cut as the game set it, all of the rectangle counts
void FBLoadMap_BeginRect(f32 _ulx, f32 _uly, f32 _lrx, f32 _lry, f32 _s, f32 _t0, f32 _dsdx, f32 _dtdy, bool _flip);
void FBLoadMap_EndRect();
// before _tile is decoded from TMEM: the served words it can sample get the buffer's native picture
void FBLoadMap_Native(const gDPTile * _tile);
// destination fetch: true when tile _t (texture unit _unit) of a texture rectangle reads, at every pixel, that same
// pixel of the colour image being drawn. The shader then reads the fragment's own pixel at full resolution, with no
// read back. False: nothing changes
bool FBLoadMap_DstFetch(u32 _t, u32 _unit, f32 _ulx, f32 _uly, f32 _lrx, f32 _lry, f32 _s, f32 _t0, f32 _dsdx, f32 _dtdy,
	bool _flip);
// after the rectangle: tile _t reads normally again (_resolve: as its tile size gives, FBLoadMap_Resolve)
void FBLoadMap_DstFetchEnd(u32 _t, bool _resolve);
// a buffer's picture changes (a draw, a copy into it, a new texture): a later destination fetch is only for loads
// made after it
void FBLoadMap_NoteWrite();

// TMEM writes put off (split and lock modes, HLE lists): most loads a frame buffer serves are written over before
// anything reads them. Such a load waits, and is dropped when later loads wrote all of its words. Before anything
// else reads or writes TMEM, or the plugin writes RDRAM, it must call FBLoadMap_SettleTmem (a load that does not
// wait: FBLoadMap_BeforeLoad or FBLoadMap_SettlePalette). Nothing waits outside a list
void FBLoadMap_BeginList();
void FBLoadMap_EndList();
// the write of _ld waits (true), or the caller makes it now, after FBLoadMap_BeforeLoad. Only for a load of plain
// RDRAM bytes (no picture read back for it)
bool FBLoadMap_PutOff(const FBLmLoad & _ld);
void FBLoadMap_BeforeLoad(const FBLmLoad & _ld);
// before a palette load: it writes a part of each word and hashes the palette half
void FBLoadMap_SettlePalette();
void FBLoadMap_SettleTmem();
// the waiting TMEM writes and the answers of all tiles
void FBLoadMap_Settle();

// gDP.cpp: run the TMEM write of _ld again (through _rdramView)
void gDPReloadTMEM(const FBLmLoad & _ld);

#endif // FBLOADMAP_H
