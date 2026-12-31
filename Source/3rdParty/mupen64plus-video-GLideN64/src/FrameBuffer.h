#ifndef FRAMEBUFFER_H
#define FRAMEBUFFER_H

#include <list>
#include <vector>
#include <memory>

#include "gDP.h"
#include "Textures.h"
#include "Graphics/ObjectHandle.h"

struct gDPTile;
struct DepthBuffer;

const u32 fingerprint[4] = { 2, 6, 4, 3 };

namespace graphics {
	class ColorBufferReader;
}

struct FrameBuffer
{
	FrameBuffer();
	~FrameBuffer();
	void init(u32 _address, u16 _format, u16 _size, u16 _width, bool _cfb);
	void updateEndAddress();
	void resolveMultisampledTexture(bool _bForce = false);
	void copyDepthTexture();
	CachedTexture * getTexture(u32 _t);
	CachedTexture * getTextureBG();
	void setBufferClearParams(u32 _fillcolor, s32 _ulx, s32 _uly, s32 _lrx, s32 _lry);
	void copyRdram();
	void setDirty();
	bool isValid(bool _forceCheck) const;
	// RMG-K split mode: percent of the snapshot's words (sampled or all) that
	// differ in RDRAM now; 100 when there is no snapshot
	bool isAuxiliary() const;
	CachedTexture * getColorFbTexture();
	graphics::ObjectHandle getColorFbFbo();
	const u8 * readPixels(s32 _x0, s32 _y0, u32 _width, u32 _height, u32 _size, bool _sync);
	void cleanUp();
	// RMG-K window change (FrameBufferList::fbsHoldBuffers): the textures made when needed go before the
	// rebuild frees them; fbsRescale makes the texture again at _scale, for at least _rows rows, with its picture
	void fbsReleaseExtras();
	void fbsRescale(float _scale, u32 _rows = 0);
	float newScale() const;	// the scale a buffer made now gets
	bool lockCopyFrom(FrameBuffer & _src, u32 _dest, u32 _width, u32 _rows, u32 _srcX, u32 _srcY, bool _flip, bool _alpha);
	// lock images (see FrameBuffer.cpp)
	bool lockImageInit(const FrameBuffer & _src, u32 _base);
	bool lockImagePart(FrameBuffer & _src, u32 _x, u32 _y, u32 _w, u32 _rows, bool _alpha);
	bool lockImageRam(u32 _x, u32 _y, u32 _w, u32 _rows);
	bool lockImageUpload(u32 _x, u32 _y, u32 _w, u32 _rows);
	void lockImageBlit(u32 _x, u32 _y, u32 _w, u32 _rows);
	void lockImageKeep(u32 _t, u32 _n);
	bool lockStagingFit(u32 _width, u32 _height);
	std::vector<u8> m_lockBytes;   // lock copy: the destination's RDRAM bytes when it was drawn
	std::vector<u8> m_lockCover;   // lock image: 1 where a texel is the picture's, 0 where it is RDRAM's
	bool m_lockImage = false;
	u32 m_lockPartFrame = 0;   // lock image: the frame its last part came
	u32 m_lockUsedFrame = 0;   // lock image: the frame it last served a load or took a part (expiry)
	bool m_lockCopy = false;
	bool m_lockAllocated = false;   // lock copy: texture and FBO set up (reused when the size matches)
	u32 m_lockPadLeft = 0;   // picture texels kept left of / above the copy
	u32 m_lockPadTop = 0;

	u32 m_startAddress = 0;
	u32 m_endAddress = 0;
	u32 m_size = 0;
	u32 m_width = 0;
	u32 m_height = 0;
	u32 m_originX = 0;
	u32 m_originY = 0;
	u32 m_swapCount = 0;
	// split: the session frames that had it as the colour image: the last one, and bit n for the one n before (fbsRewindUses)
	int m_fbsUsedAt = -1;
	u32 m_fbsUsedIn = 0;
	float m_scale = 0.0f;
	bool m_copiedToRdram = false;
	bool m_fingerprint = false;
	bool m_cleared = false;
	bool m_changed = false;
	bool m_cfb = false;
	bool m_isDepthBuffer = false;
	bool m_isPauseScreen = false;
	bool m_isOBScreen = false;
	bool m_isMainBuffer = false;
	bool m_readable = false;
	bool m_copied = false;
	// RMG-K split mode log (FrameBufferSplit.cpp): frame and screen update of the last draw
	u32 m_fbsLastDraw = 0;
	u32 m_fbsCpuWrote = 0;	// split: the frame the CPU last wrote inside it (RmgkGfxLockCpuWrote)
	u32 m_fbsCpuDrew = 0;	// split: the frame that last showed what the CPU drew into it (FBSplit_TakeDraws)
	u32 m_fbsLastDrawVi = 0;
	// split: the last session frame that drew into it (-1: none), and whether a re-run dropped draws since, so the
	// picture is not the one the game drew (FBSplit_NoteMainRead)
	int m_fbsFrame = -1;
	bool m_fbsLost = false;
	bool m_fbsStands = false;	// a re-run left out draws into it, and what it holds stays (FBSplit_KeepScreen)
	int m_fbsStandsFrame = -1;	// the last frame whose draws were left out so
	int m_fbsKeptFrame = -1;	// the last frame whose first picture was kept (FBRewind.h)
	// split: RDRAM page write stamp when the chip last drew it (left by a list;
	// FBSplit_PagesStamp), 0 = none: texture loads judge staleness by it (gDP.cpp)
	u32 m_fbsDrawnStamp = 0;
	// split: the CPU does not run during one list or screen update
	// (FBSplit_CallSerial), so one page query per buffer per call is enough: the
	// call the stamp was taken in, and the written pages since m_fbsDrawnStamp
	// (one byte per page from the buffer's first) for the call m_fbsStaleSerial
	u32 m_fbsStampSerial = 0;
	// split: the page stamp of the picture as it is, taken at the start of the list that last drew it: every write
	// newer than it came after the picture. 0: not known until the next check (FBBc_DiffAll). FBSplit_IdleMainStale
	u32 m_fbsPicStamp = 0;
	u32 m_fbsLastDrawShown = 0;	// FBSplit_ShownVi of the last draw, a dropped one included
	bool m_fbsOldSize = false;	// the size of the screen changed since the last draw (fbsSizeChanged)
	bool m_fbsDepthClear = false;	// split: the last draw filled it with the value of a depth clear
	// split: set aside (FrameBufferList::m_fbsAside)
	bool m_fbsAside = false;
	bool m_fbsHiddenKept = false;	// by a hidden run: back at its end (fbsHiddenRunEnd)
	int m_fbsMadeFrame = -1;		// the session frame it was made in
	int m_fbsAsideFrame = -1;		// and set aside in
	// the bytes [start, end] of its memory drawn over since, as each frame that added some left them; the last one counts
	struct DrawnOver { int frame; u32 start, end; };
	std::vector<DrawnOver> m_fbsDrawnOver;
	mutable u32 m_fbsStaleSerial = 0;
	mutable u32 m_fbsStaleSince = 0;
	mutable std::vector<u8> m_fbsStalePages;
	mutable bool m_fbsStaleKnown = false;	// the query for m_fbsStalePages answered
	// split: the VI (+1) a texture load last read the buffer (FBSplit_TexReadLately)
	mutable u32 m_fbsTexReadVi = 0;
	u32 m_fbsUsedShown = 0;		// split: FBSplit_ShownVi when last read or shown, made or set aside (fbsLimit)
	// split: the shown draws of the last list that drew it (m_fbsKindSerial): those that sampled a frame buffer
	// texture, and the others (fills, plain textures). Only the former: a saved copy of a picture the chip drew
	// (Ocarina of Time's pause-menu Link: the preview copied by texture rectangles), which the CPU may filter
	// in place afterwards (FBSplit_SavedCopy)
	u32 m_fbsKindSerial = 0;
	u32 m_fbsFbTexDraws = 0;
	u32 m_fbsOtherDraws = 0;
	// RMG-K split mode: the pixel size the texture was made for, and whether
	// m_RdramCopy holds every 16th word only (FrameBuffer.cpp)
	// RMG-K drawn reads (FBDrawnRead.h): the native box the chip drew in frame m_drnFrame (union of the
	// draws' scissor boxes, m_drnX1 0: none) and the call (FBSplit_CallSerial) of its last draw, with the box
	// of that call's draws alone (m_drnS*): the CPU did not run since those, but it may have since the others
	u32 m_drnFrame = 0;
	u32 m_drnSerial = 0;
	u16 m_drnX0 = 0, m_drnY0 = 0, m_drnX1 = 0, m_drnY1 = 0;
	u16 m_drnSX0 = 0, m_drnSY0 = 0, m_drnSX1 = 0, m_drnSY1 = 0;
	u16 m_fbsAllocSize = 0;
	bool m_fbsSampled = false;
	// RMG-K byte compare (FBByteCmp.h): the reference (RDRAM bytes as the game saw them, from m_startAddress;
	// empty: none) and the row stride it was taken with; the box this call (m_bcBoxSerial) drew, native
	// texels, m_bcX1 0: none
	std::vector<u8> m_bcRef;
	u32 m_bcStride = 0;
	// RMG-K byte compare: one bit per 32-bit word of m_bcRef that a DMA or the RSP wrote (RmgkDmaWrites) since
	// the reference took it: changed whatever its bytes (the same bytes written again included)
	std::vector<u32> m_bcDma;
	bool m_bcDmaAny = false;
	u32 m_bcBoxSerial = 0;
	u16 m_bcX0 = 0, m_bcY0 = 0, m_bcX1 = 0, m_bcY1 = 0;
	bool m_bcBoxDropped = false;	// every draw of that box was a re-run's dropped draw (FBBc_NoteDraw)
	// RMG-K diff-then-draw (FBBc_DiffAll): the core's page stamp of its last check (RmgkPagesCheck), 0: none
	u32 m_bcCheckStamp = 0;
	u32 m_bcCheckSerial = 0;	// FBSplit_CallSerial of that check
	bool m_bcPending = false;	// diff-then-draw left changes undrawn (FBBc_DiffAll): its next drawn check compares every page

	// plain frame buffer emulation (no load map, FBLoadMap_On): the last load's origin, for the texture offset
	struct {
		u32 uls = 0;
		u32 ult = 0;
	} m_loadTileOrigin;
	u32 m_loadType = LOADTYPE_BLOCK;
	// RMG-K exact load mapping (FBLoadMap.h): names this buffer in TMEM tags and tiles, never reused
	u32 m_lmId = 0;

	graphics::ObjectHandle m_FBO;
	CachedTexture *m_pTexture = nullptr;

	graphics::ObjectHandle m_depthFBO;
	CachedTexture *m_pDepthTexture = nullptr;

	std::unique_ptr<graphics::ColorBufferReader> m_bufferReader;
	graphics::ObjectHandle m_ColorBufferFBO;
	CachedTexture *m_pColorBufferTexture = nullptr;

	DepthBuffer *m_pDepthBuffer = nullptr;

	// multisampling
	graphics::ObjectHandle m_resolveFBO;
	CachedTexture *m_pResolveTexture = nullptr;
	bool m_resolved = false;

	// subtexture
	graphics::ObjectHandle m_SubFBO;
	CachedTexture *m_pSubTexture = nullptr;

	// copy FBO
	graphics::ObjectHandle m_copyFBO;
	CachedTexture * m_pFrameBufferCopyTexture = nullptr;

	std::vector<u8> m_RdramCopy;

private:
	struct {
		u32 fillcolor = 0;
		s32 ulx = 0;
		s32 uly = 0;
		s32 lrx = 0;
		s32 lry = 0;
	} m_clearParams;

	void _initTexture(u16 _width, u16 _height, u16 _format, u16 _size, CachedTexture *_pTexture);
	void _setAndAttachTexture(graphics::ObjectHandle _fbo, CachedTexture *_pTexture, u32 _t, bool _multisampling);
	bool _initSubTexture(u32 _t);
	void _initCopyTexture();
	CachedTexture * _copyFrameBufferTexture();
	CachedTexture * _copyFrameBufferRect();
	CachedTexture * _getSubTexture(u32 _t);
	void _initColorFBTexture(int _width);
	void _destroyColorFBTexure();

	mutable u32 m_validityChecked = false;
};

struct FBLightLoad;
class FrameBufferList
{
public:
	void init();
	void destroy();
	void saveBuffer(u32 _address, u16 _format, u16 _size, u16 _width, bool _cfb);
	void removeAux();
	void copyAux();
	void removeBuffer(u32 _address);
	void removeBuffers(u32 _width);
	void attachDepthBuffer();
	void clearDepthBuffer(DepthBuffer * _pDepthBuffer);
	FrameBuffer * findBuffer(u32 _startAddress);
	FrameBuffer * getBuffer(u32 _startAddress);
	FrameBuffer * findById(u32 _id);
	FrameBuffer * findTmpBuffer(u32 _address);
	FrameBuffer * getCurrent() const {return m_pCurrent;}
	u32 fbsLastShown() const { return m_fbsLastShown; }	// split: start of the buffer the last present showed
	void setCurrent(FrameBuffer * _pCurrent) { m_pCurrent = _pCurrent; }
	void updateCurrentBufferEndAddress();
	// RMG-K: _origin, if not 0, replaces VI_ORIGIN (split mode early presentation)
	void renderBuffer(u32 _origin = 0);
	// _fbTex (RMG-K split mode): 1 the draw samples a frame buffer texture, 0 it does not, -1 from the current tile,
	// -2 a depth clear of the depth image used as colour image (no picture drawn: the kinds of draws stay)
	// _minY (RMG-K split mode): the top of the draw, -1 the scissor's
	void setBufferChanged(f32 _maxY, int _fbTex = -1, f32 _minY = -1.0f);
	void clearBuffersChanged();
	void setCurrentDrawBuffer() const;
	void fillRDRAM(s32 ulx, s32 uly, s32 lrx, s32 lry);

	FrameBuffer * getCopyBuffer() const { return m_pCopy; }
	void setCopyBuffer(FrameBuffer * _pBuffer) { m_pCopy = _pBuffer; }
	void depthBufferCopyRdram();

	void fillBufferInfo(void * _pinfo, u32 _size);

	// RMG-K lockstep: the main colour buffers, five words each
	// (start, end, width, height, size); returns how many
	u32 lockMainBuffers(u32 * _out, u32 _max) const;
	// a rollback runs the frames from _frame on again: pictures of those frames lose their page stamp (m_fbsPicStamp)
	void fbsRerunFrom(int _frame);
	void lockCpuWrote(const u32 * _pages, u32 _count);

	// RMG-K window change (DisplayWindow::changeWindow, resizeWindow): the GL context stays, but every
	// buffer and cached texture is made again. fbsHoldBuffers (before) takes every buffer out of the list
	// with its texture and FBO; fbsRestoreBuffers (after) puts them back, each texture made again at the
	// new scale with its picture. Frame buffer emulation modes only, no multisampling; GPU only.
	void fbsHoldBuffers();
	void fbsRestoreBuffers();
	void fbsDropHeld();
	// RMG-K split mode: the size of the screen changes. The buffers stay with their pictures, as a game can draw one
	// just before the change and show or read it after (Vigilante 8: 2nd Offense's menus); each gets the new scale
	// when the game draws into it again
	void fbsSizeChanged();
	// RMG-K split mode, hidden runs (rollback re-runs, FBSplit_BeginHiddenRun): their draws into main buffers are
	// dropped, so a main buffer they would remove (another width or size at its address: Ocarina of Time's pause
	// draws Link into a 64-wide buffer at the main buffer's address) is kept aside and comes back when the list
	// sets it as the colour image again, or at the list's end where nothing took its place.
	void fbsHiddenRunEnd();
	// RMG-K split mode: a picture stays readable until its memory is drawn over or written. A buffer that has to go as
	// another colour image starts in its memory is set aside: texture loads still find what nothing drew over since
	// (Vigilante 8: 2nd Offense shrinks its menu picture into the picture's own memory).
	// The buffer set aside that holds all of [_address, _address + _bytes), or nullptr
	FrameBuffer * fbsFindAside(u32 _address, u32 _bytes);
	// between lists: those not read for a while go, and those drawn over as a whole before frame _oldest, which no
	// rollback needs any more
	void fbsTrimAside(int _oldest);
	// after a shown screen update: the pictures and their copies may hold so much graphics memory together. Past that,
	// those the game has not drawn, read or shown for a while go, the longest unused first (Vigilante 8: 2nd Offense
	// draws the cars of its menus at new addresses in each frame)
	void fbsLimit();
	// frame _frame runs again and draws: the buffers set aside since come back, for those made since in their place
	void fbsRewindAside(int _frame);
	// A re-run draws from _frame on: what the frames since used is not in use by the picture the game draws there
	// (m_swapCount)
	void fbsRewindUses(int _frame);
	void fbsRemoveUnmade(u32 _id);	// a buffer that did not exist yet
	// the main buffers drawn into in frame _frame or later do not hold what they held when it started
	// (_stands: until they are drawn again, what they hold stays)
	void fbsNoteLost(int _frame, bool _stands);
	void fbsTakeLost();	// no buffer counts as lost any more
	void fbsNewSession();	// frame numbers start again: what the buffers hold was drawn before them all
	bool fbsDrewMain(int _frame) const;	// frame _frame drew into a main buffer
	// the screen update after the one that restored buffers, plus one (0 none): the rebuild sets every
	// gDP.changed bit, the CPU frame buffer write too, and that update would copy RDRAM over the restored
	// picture of the shown buffer (black in split mode, whose RDRAM never gets the picture)
	static u32 fbsRestoredVi;

	// RMG-K light path (FrameBufferLight.h): one buffer stays in the list with the picture, the others wait aside.
	// lightEnter: _address holds the newest picture; _pages gets the buffers' RDRAM pages. lightImage: the game
	// draws into _address now, so the picture moves there (no pixels copied). lightLeave: the buffers come back,
	// the main ones with the newest picture
	bool lightEnter(u32 _address, u32 (& _pages)[64]);
	bool lightImage(u32 _address, u32 _width, u32 _size);
	void lightLeave();
	FrameBuffer * lightFind(u32 _address);
	bool lightIsBuffer(u32 _address) const;
	const FrameBuffer * lightUsed(const FBLightLoad & _load) const;

	static FrameBufferList & get();

private:
	FrameBufferList() : m_pCurrent(nullptr), m_pCopy(nullptr), m_prevColorImageHeight(0) {}
	FrameBufferList(const FrameBufferList &) = delete;

	void removeIntersections();
	void _removeBuffer(u32 _address, bool _setAside);
	bool _fbsKeepHidden(std::list<FrameBuffer>::iterator _it);
	bool _fbsSetAside(std::list<FrameBuffer>::iterator _it, u32 _start = 1, u32 _end = 0);
	void _fbsMoveAside(std::list<FrameBuffer>::iterator _it);
	void _fbsMoveBack(std::list<FrameBuffer>::iterator _it, std::list<FrameBuffer>::iterator _to);
	std::list<FrameBuffer>::iterator _fbsDropAside(std::list<FrameBuffer>::iterator _it);
	void _fbsDropAllAside();
	void _fbsDrawnOver(FrameBuffer & _b, u32 _start, u32 _end);
	void _fbsNoteDrawnOver(f32 _minY, f32 _maxY);
	void _fbsFit(FrameBuffer & _buffer);

	void _createScreenSizeBuffer();
	void _renderScreenSizeBuffer();

	class OverscanBuffer
	{
	public:
		void init();
		void destroy();

		void setInputBuffer(const FrameBuffer *  _pBuffer);
		void activate();
		void draw(u32 _fullHeight, bool _PAL);

		s32 getHOffset() const;
		s32 getVOffset() const;
		f32 getScaleX() const;
		f32 getScaleY(u32 _fullHeight) const;
		u32 getDrawingWidth() const { return m_drawingWidth; }
		u32 getBufferWidth() const { return m_bufferWidth; }
		u32 getBufferHeight() const { return m_bufferHeight; }

	private:
		s32 m_hOffset = 0;
		s32 m_vOffset = 0;
		f32 m_scale = 1.0f;
		u32 m_drawingWidth = 0U;
		u32 m_bufferWidth = 0U;
		u32 m_bufferHeight = 0U;
		bool m_enabled = false;

		graphics::ObjectHandle m_FBO;
		CachedTexture *m_pTexture = nullptr;
		CachedTexture *m_pDepthTexture = nullptr;
	};

	typedef std::list<FrameBuffer> FrameBuffers;
	FrameBuffers m_list;
	FrameBuffers m_fbsAside;	// RMG-K split mode: buffers set aside, the last one last (fbsFindAside, fbsHiddenRunEnd)
	FrameBuffers m_light;	// RMG-K light path: the buffers set aside (lightEnter)
	bool m_lightNew = false;	// the picture moved to another buffer and nothing is drawn yet
	FrameBuffer * m_pCurrent;
	FrameBuffer * m_pCopy;
	u32 m_prevColorImageHeight;
	OverscanBuffer m_overscan;

	struct RdpUpdateResult {
		u32 vi_vres;
		u32 vi_hres;
		u32 vi_v_start;
		u32 vi_h_start;
		u32 vi_x_start;
		u32 vi_y_start;
		u32 vi_x_add;
		u32 vi_y_add;
		u32 vi_width;
		u32 vi_origin;
		u32 vi_minhpass;
		u32 vi_maxhpass;
		bool vi_lowerfield;
		bool vi_fsaa;
		bool vi_divot;
		bool vi_ispal;
	};

	class RdpUpdate
	{
	public:
		void init();
		bool update(RdpUpdateResult & _result);

	private:
		s32 oldvstart = 0;
		u32 prevvicurrent = 0U;
		bool prevwasblank = false;
		bool prevserrate = false;
		bool oldlowerfield = false;
		s32 emucontrolsvicurrent = -1;
	} m_rdpUpdate;

	// RMG-K split mode: the VI geometry of the last screen update that had a
	// picture, for a picture a list just finished while the VI shows none
	struct {
		RdpUpdateResult res;
		u32 xScale = 0, hStart = 0;
		u32 vi = 0;		// that screen update, and its session frame (-1: none)
		int frame = -1;
		bool valid = false;
	} m_fbsLastRdp;
	u32 m_fbsLastShown = 0;	// split: start of the buffer the last present showed
};

inline
FrameBufferList & frameBufferList()
{
	return FrameBufferList::get();
}

u32 cutHeight(u32 _address, u32 _height, u32 _stride);
void calcCoordsScales(const FrameBuffer * _pBuffer, f32 & _scaleX, f32 & _scaleY);

void FrameBuffer_Init();
void FrameBuffer_Destroy();
void FrameBuffer_SetSyncCopies(bool _on);
void FrameBuffer_CopyToRDRAM( u32 _address , bool _sync );
void FrameBuffer_CopyChunkToRDRAM(u32 _address);
void FrameBuffer_CopyFromRDRAM(u32 address, bool bUseAlpha);
void FrameBuffer_AddAddress(u32 address, u32 _size);
bool FrameBuffer_CopyDepthBuffer(u32 address);
bool FrameBuffer_CopyDepthBufferChunk(u32 address);
// RMG-K lockstep: copies of the picture that game code made in RDRAM,
// drawn from a full-resolution snapshot of the frame buffer they came from.
// A copy is used only while RDRAM at its address still holds what lockstep
// found there (sampled).
u32 FBLock_SnapshotSources();
// Snapshots kept under an id (FBLock_SnapshotSources uses id 0). While one is in
// use, the main buffers and the copies' sources are the snapshot's.
u32 FBLock_Snapshot(u32 _id);
bool FBLock_UseSnapshot(u32 _id);
FrameBuffer * FBLock_SnapshotBuffer(u32 _address);
bool FBLock_AddCopy(u32 _srcAddress, u32 _dest, u32 _width, u32 _rows, u32 _srcX, u32 _srcY, bool _flip, bool _alpha = false);
// part of a lock image: the picture's rectangle (_x, _y, _w, _rows) that the game copied to
// _base + the same offset (same row stride as the picture's buffer); _alpha: its 5551 alpha forced on
bool FBLock_AddImagePart(u32 _srcAddress, u32 _base, u32 _x, u32 _y, u32 _w, u32 _rows, bool _alpha);
void FBLock_KeepCopies(const u32 * _ranges, u32 _count);
// _imageBytes, _imageWidth: a background's bytes, and the row width a tile load needs, for lock images
FrameBuffer * FBLock_FindCopy(u32 _address, u32 _bytes, u32 _imageBytes = 0, u32 _imageWidth = 0, bool _imagesOnly = false);
FrameBuffer * FBLock_GetCopy(u32 _start);
// the buffer a tile in frame buffer mode samples: a copy at the address, else, for a tile loaded from a copy
// (_fromCopy), that copy if it was retired in this frame or nothing; else the list's buffer
FrameBuffer * FBLock_TileBuffer(u32 _address, bool _fromCopy);
// RMG-K exact load mapping: the buffer (a copy when _fromCopy, retired ones of this frame included) of id _id, or nullptr
FrameBuffer * FBLock_TileBufferById(u32 _id, bool _fromCopy);
// RMG-K provenance (FBProv.cpp): the copy list's entry for a composed copy of [_start, _end] (a plain copy of
// exactly that range is reused, else a new one is added at the end), and dropping one that failed
FrameBuffer * FBLock_AdoptCopy(u32 _start, u32 _end);
void FBLock_DropCopy(FrameBuffer * _c);
// split mode: the chip drew into RDRAM [_start, _end] on a shown frame: copies there go
void FBLock_ChipDrew(u32 _start, u32 _end);
// RMG-K provenance, composition from copies (FBProv.cpp): the plain 16-bit copies that meet [_lo, _hi)
// (at most _max), and a count that changes whenever a copy or image is added
u32 FBLock_PlainCopiesIn(u32 _lo, u32 _hi, FrameBuffer ** _out, u32 _max);
// sets the bit of each page a copy lies in
void FBLock_CopyPages(u32 (& _pages)[64]);
u32 FBLock_CopyGen();
// RDRAM [_start, _start + _bytes) holds no copy of the picture now
void FBLock_Uncover(u32 _start, u32 _bytes);
// image parts handed over next come from _back frames before the shown one
void FBLock_StampBack(u32 _back);
u32 FBLock_StampedBack();
void FBLock_ClearCopies();
// a window change (the GL context stays): the copies outlive the rebuild (hold before, restore after)
void FBLock_HoldCopies();
void FBLock_RestoreCopies();
void FBLock_ReapCopies();
u32 FBLock_CopyCount();

// _fromCopy: the tile was loaded from a copy of the picture (gDPTile::fbFromCopy, FBLock_TileBuffer)
// RMG-K exact load mapping: the buffer of id _bufId (FBLoadMap.h); false: none, decode the tile from TMEM
bool FrameBuffer_ActivateBufferTexture(u32 t, u32 _bufId, bool _fromCopy = false);
// plain frame buffer emulation (no load map): the buffer at the tile's frameBufferAddress (GLideN64)
void FrameBuffer_ActivateBufferTextureByAddress(u32 t, u32 _frameBufferAddress);
void FrameBuffer_ActivateBufferTextureBG(u32 t, u32 _frameBufferAddress, bool _fromCopy = false);

#endif
