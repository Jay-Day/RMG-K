#pragma once

// RMG-K: split frame buffer mode (the Enhanced frame buffer setting).
// RMGK_FBSPLIT=1, read once at plugin start, runs frame
// buffer emulation internally but keeps everything it draws on the GPU side: the plugin writes to
// RDRAM exactly what it writes with frame buffer emulation off, and judges buffer validity from
// RDRAM snapshots it only reads. On hidden (rollback re-run) frames, a list that draws only into
// recently shown buffers is skipped; other lists run, but their draws into those buffers are dropped.
// RMGK_FBSPLIT_LOG=<file>: list and present log.

#include "Types.h"

struct Config;
class FrameBuffer;

bool FBSplit_Enabled();		// the switch, read once
bool FBSplit_Private();	// the split or lock mode draws the pictures, its light path (FrameBufferLight.h) included: RDRAM is never written
bool FBSplit_Active();		// enabled, and not handed over to FrameBufferTransitions
bool FBSplit_LogOn();

// Config::validate: keeps the user's frame buffer settings and puts the split
// mode's in their place.
void FBSplit_ApplyConfig(Config & _config);

// FrameBufferTransitions: what frame buffer emulation off would decide, and
// the hand-over (the user's settings with sync copies) and back.
bool FBSplit_TransitionsCanForce();
void FBSplit_SetTransitionsForced(bool _on);

// Frames: shown screen updates and hidden (re-simulated) frames.
void FBSplit_HiddenFrame(bool _start);
bool FBSplit_Hidden();		// a rollback re-run (hidden frame) is in progress
void FBSplit_EndVi();		// end of every screen update
u32 FBSplit_Frame();
u32 FBSplit_ShownVi();	// screen updates of shown frames only (not rollback re-runs)
u32 FBSplit_Vi();

// VI origin history, the plugin's idea of the main colour buffers.
void FBSplit_NoteOrigin(u32 _origin);
bool FBSplit_IsMain(u32 _address, u32 _width, u32 _size);

// Display list start, hidden frame: one walk of the list. Returns what
// _canSkipDList (RSP.cpp) returns for it, with the same _segments update, and
// sets *_splitSkip if, on top of that, the list draws only into main buffers
// (or only clears depth), so it can be skipped.
enum class FBSplitList { Shown, HiddenSkippedOff, HiddenSkipped, HiddenRun, HiddenFull };
bool FBSplit_WalkHidden(u32 * _segments, bool * _splitSkip);
void FBSplit_LogList(FBSplitList _what);
void FBSplit_BeginHiddenRun();
void FBSplit_EndList();
// a hidden run (FBSplit_BeginHiddenRun) is going on: its draws into main buffers are dropped
bool FBSplit_InHiddenRun();
void FBSplit_OnColorImage(u32 _address, u32 _width, u32 _size);

// A rollback's re-run drops the draws into main buffers, and leaves out the depth clears only main buffers used, as
// nothing would fill the depth again (each session frame records them; a frame without a record is re-run as a
// whole). While the game takes pictures from its main buffers, as a texture or by the CPU, a re-run draws everything
// instead, from the pictures the buffers held when its first frame started (FBRewind.h). When a frame turns out to
// take a picture whose draws were dropped, the frontend runs the frames since once more, drawing
// (FBSplit_TakeRedrawFrame).
// The session frame about to run, shown or hidden (after FBSplit_HiddenFrame); -1: no session
void FBSplit_SetFrame(int _frame);
// Each frame's lists are scanned for what they take from pictures into something off screen. A re-run then draws only
// from the first frame on that made such a picture once: the three frames with lists before did not make it, so it may
// stay, taken with a wrong guess. Its other lists are skipped whole, and what the frame's run before drew and copied
// stands. A list that makes something its last run did not has the frames run once more, drawing. After a list that
// can't be scanned, re-runs go by the rule above for a while.
bool FBSplit_Recording();		// this frame's lists are to be scanned (FBSplit_WalkHidden)
bool FBSplit_StandsRerun();		// this re-run frame is skipped, and what its run before made stands
void FBSplit_NoteUcode();		// a microcode became the current one
// The screen update of a frame without lists would show a buffer whose draws a re-run left out: the last picture stays
// until the game's next one is due. _cpuWrote: the CPU wrote what the buffer shows
bool FBSplit_KeepScreen(const FrameBuffer * _pBuffer, bool _cpuWrote);
void FBSplit_NoteDropped(FrameBuffer * _pBuffer);	// a re-run left out draws into this main buffer
// The VI origin lies in memory with no picture for this screen (_pOrigin: the buffer there): nothing is drawn there yet
// but the value of a depth clear, or it has another width than the screen, as around a change of the screen's size. The
// last picture stays, for a few screen updates at most: a game may also show a buffer of another width for good
bool FBSplit_NoPictureYet(const FrameBuffer * _pOrigin);
// A buffer from before a change of the screen's size: another picture (from the CPU) took its place, or the game shows
// its memory all the same
bool FBSplit_OutdatedPicture(const FrameBuffer * _pOrigin);
bool FBLock_CopyAt(u32 _address, u32 * _start);	// a copy the CPU made that holds the address
void FBSplit_ForgetKept();	// the frame buffers go: so do the pictures kept of them (FBRewind.h)
// a draw into the current buffer sampled a frame buffer texture
void FBSplit_NoteBufferRead();
// a picture was taken from a buffer in this frame, or _framesBack frames ago
void FBSplit_NoteMainRead(const FrameBuffer & _src, u32 _framesBack);
int FBSplit_RunFrame();		// the session frame that runs, -1: no session
u32 FBSplit_SwapsAt(int _frame);	// DisplayWindow::getBuffersSwapCount when that frame was shown, ~0: not known
bool FBSplit_FullRerun();	// a re-run that draws into main buffers is going on
u32 FBSplit_PictureSerial();	// changes with each shown frame and each re-run frame that draws
// The frame to re-run from once more, or -1; the next re-run then draws. _oldest: the first frame that can still run
// again
int FBSplit_TakeRedrawFrame(int _oldest);
// The VI shows this buffer. When a re-run dropped its draws and the game holds the picture longer than it takes to
// draw the next one, the frames from the one that drew it are run once more too
void FBSplit_NoteShownBuffer(const FrameBuffer * _pBuffer);
bool FBSplit_TakeShowAgain();	// the shown buffer was drawn again: present it even if the origin did not change
void FBSplit_RedrawNotRun();	// the frontend could not run it: nothing was drawn, and it is asked for again
extern bool g_fbSplitWatchDraws;	// the pictures before each frame's draws are kept
void FBSplit_BeforeDraws(FrameBuffer * _pBuffer, bool _new = false);	// the buffer became the colour image
void FBSplit_BeforeDepth(bool _clear);	// a draw into the current buffer is about to use its depth, or clear it
// the colour image is about to be filled with the depth clear colour: true when the re-run leaves it out
bool FBSplit_LeaveOutDepthClear();
void FBSplit_OnDepthImage(u32 _address);
bool FBSplit_DepthClearLeftOut();	// the last one was
extern bool g_fbSplitWatchDepth;	// a draw into the current buffer may use depth of a noted clear
void FBSplit_NoteDepthUse();
extern bool g_fbSplitClearOwed;		// the re-run left out a depth clear
// before a draw that reaches the GPU: makes a depth clear that was left out when the draw uses that depth after all
void FBSplit_MakeOwedDepthClear();

// A texture load found a frame buffer (CheckForFrameBufferTexture). The depth
// image drawn as a colour image only matters for the picture if it is read as
// a texture; on a hidden frame, a list whose only other target is a depth image
// not read as a texture recently is skipped.
void FBSplit_NoteTexRead(u32 _bufferAddress);


// Before a list runs (_walked: FBSplit_WalkHidden has seen it): it may draw without setting its own colour and depth
// image. They are the ones the last list set, also when that one was skipped
void FBSplit_BeginList(bool _walked);

// Early presentation. gDPFullSync of a shown list notes the colour image as finished. At a screen
// update, FBSplit_EarlyOrigin returns the origin to show instead of VI_ORIGIN (the same offset into
// the newest finished main buffer), or 0 to show VI_ORIGIN (see the checks in FrameBufferSplit.cpp).
// A picture drawn before the one shown at the last screen update is never shown after it. When lists draw over
// that one already and no newer picture is whole, the screen stays as it is (FBSplit_TakeHoldScreen), unless the
// game went to another picture itself.
void FBSplit_NoteFullSync();
// a hidden list was skipped whole after FBSplit_WalkHidden (early presentation counts it for the re-run)
void FBSplit_TaskHiddenSkipped();
void FBSplit_NoteDraw();		// FrameBufferList::setBufferChanged: a draw into the colour image
u32 FBSplit_EarlyOrigin(u32 _viOrigin, const FrameBuffer * _pOrigin);
// after FBSplit_EarlyOrigin: this screen update presents nothing. *_pNext: the finished picture that waits so that
// each stands as long as between the game's own swaps, or nullptr
bool FBSplit_TakeHoldScreen(const FrameBuffer ** _pNext);
// No buffer at VI_ORIGIN (VI.cpp calls it before making one from RDRAM): the
// origin of a whole picture finished at this or the previous screen update to
// show instead, or 0. When it returns an origin, no buffer is made.
u32 FBSplit_EarlyNoOrigin();
// Light path (FrameBufferLight.h): the main buffer that holds the newest whole picture (0: none), its start, and the
// origin that shows its picture with the VI origin's offset
u32 FBSplit_NewestMain();
void FBSplit_LightStarted();
// a hidden list of the light path was skipped; _draws: it draws the picture
void FBSplit_LightSkipped(bool _draws);
u32 FBSplit_LightOrigin();
// The origin early presentation chose does not fit its buffer (the picture would read past the
// buffer's texture): the screen update shows the VI origin instead (renderBuffer), never dropping
// the buffer the lists drew
void FBSplit_EarlyFellBack(u32 _viOrigin);
// A window change (the buffers are made again): early presentation's per-buffer list counts restart
void FBSplit_WindowChanged();

// RDRAM page write stamps from the core (RmgkPagesWrittenSince, picture only):
// anything that wrote a page (CPU, DMA, RSP, state loads) stamps it; the plugin
// never writes RDRAM in split mode. FBSplit_PagesStamp returns the stamp for now
// over the bytes [_start, _end] and, if _written, how many of their pages were
// written after _since. 0: unknown (other core, untracked, no rollback session).
typedef unsigned int (*ptr_RmgkPagesWrittenSince)(unsigned int _first, unsigned int _count, unsigned int _since, unsigned char * _out);
extern ptr_RmgkPagesWrittenSince g_rmgkPagesWrittenSince;
u32 FBSplit_PagesStamp(u32 _start, u32 _end, u32 _since, u32 * _written);
// The stamp for "the chip drew [_start, _end] now" (a buffer's m_fbsDrawnStamp): as
// FBSplit_PagesStamp, but a CPU write to those pages later in the same frame is newer than it
// (RmgkPagesMark; FBSplit_PagesStamp's per-frame stamps with an older core)
typedef unsigned int (*ptr_RmgkPagesMark)(unsigned int _first, unsigned int _count);
extern ptr_RmgkPagesMark g_rmgkPagesMark;
// both in one (RmgkPagesCheck): the written pages since _since, and a later write reads as newer than the
// stamp returned; nullptr with an older core
typedef unsigned int (*ptr_RmgkPagesCheck)(unsigned int _first, unsigned int _count, unsigned int _since, unsigned char * _out);
extern ptr_RmgkPagesCheck g_rmgkPagesCheck;
u32 FBSplit_PagesMark(u32 _start, u32 _end);
void FBSplit_LogText(const char * _text);	// one line in the split log, when it is on
// A texture load of [_address, _address + _bytes) from _pBuffer: true when
// anything wrote one of its RDRAM pages after the chip drew the buffer
// (m_fbsDrawnStamp). Logs each such load.
bool FBSplit_StaleTexture(const FrameBuffer * _pBuffer, u32 _address, u32 _bytes);
// The same for a main buffer the game has left: neither shown nor drawn for kIdleFrames shown updates (longer than a
// round of three buffers at 10 pictures a second). Its memory may hold other data by then, also the very bytes that
// were there before (Mario Tennis puts the letters of its VS screen there before every match). While the buffer is in
// use its picture is served: the CPU may write a few texels into it, and a page holds more than those. Judged by
// m_fbsPicStamp; pages the buffer shares with other data don't count.
bool FBSplit_IdleMainStale(const FrameBuffer * _pBuffer, u32 _address, u32 _bytes);
// The same for a buffer set aside (FrameBufferList::fbsFindAside), at any time
bool FBSplit_AsideStale(const FrameBuffer * _pBuffer, u32 _address, u32 _bytes);
// The buffer's pages (one byte each from its first page) anything wrote after _since, 1 = written;
// nullptr when not known (no stamp, no answer, over 512 pages). Valid until the next call (FBSplit_CallSerial)
const u8 * FBSplit_WrittenPages(const FrameBuffer * _pBuffer, u32 _since);
// A serial that changes at the start of every display list, RDP list and
// screen update: the CPU does not run within one, so RDRAM page stamps taken
// in it stay true until the next (one page query per buffer per call)
void FBSplit_NewCall();
u32 FBSplit_CallSerial();

// Lockstep store gate (RMGK_FBLOCK): on only when the game's shipped per-game ini entry asks for
// frame buffer reads (copyFromRDRAM=1 or fbInfoDisabled=0), never from the user's settings, so every
// player of a ROM agrees. The core then journals the CPU's stores into the picture, and
// FBSplit_TakeDraws draws those pixels from RDRAM over the buffers' pictures at full alpha.
// FBSplit_StoreGateIni: the ini's answer; FBSplit_StoreGate: that, and the session learns draw sites.
// In every other game the core hands over only what the CPU drew last into the buffer the VI scans, with no display
// list after it: a crash screen. FBSplit_StoreGateMode: 1 the ini's answer, 2 every other game, 0 no lockstep.
int FBSplit_StoreGateMode();
void FBSplit_SetStoreGate(bool _on);
bool FBSplit_StoreGateIni();
bool FBSplit_StoreGate();
void FBSplit_TakeDraws();
typedef int (*ptr_RmgkLockTakeDraws)(unsigned int * _out, int _max);
typedef unsigned int (*ptr_RmgkLockPagePathSince)(unsigned int _first, unsigned int _count, unsigned int _since, unsigned char * _out);
typedef int (*ptr_RmgkLockStoreOn)(void);
extern ptr_RmgkLockTakeDraws g_rmgkLockTakeDraws;
extern ptr_RmgkLockPagePathSince g_rmgkLockPagePathSince;
extern ptr_RmgkLockStoreOn g_rmgkLockStoreOn;

// Presents (split log). _shown: the buffer shown, if not the origin's.
void FBSplit_LogPresent(bool _fbe, u32 _origin, const FrameBuffer * _pBuffer);
void FBSplit_NoteListDrawn();

// True while a hidden list is processed and its current colour image is a main
// buffer: draws are dropped before any GPU work.
extern bool g_fbSplitDrop;
// split mode: a buffer that is no main buffer and whose last list drew it with frame buffer textures only (a
// saved copy of a picture the chip drew, loaded with its own width and pixel size): texture loads take its
// picture also after the CPU wrote its pages (gDP.cpp)
bool FBSplit_SavedCopy(const FrameBuffer * _pBuffer, u32 _address, u32 _bytes);
// the buffer half of FBSplit_SavedCopy: not main, and its last shown list drew it with frame buffer textures only.
// Diff-then-draw (FBBc_DiffAll) leaves such a buffer alone (FBByteCmp.h)
bool FBSplit_SavedCopyBuffer(const FrameBuffer * _pBuffer);
// split mode: a texture load read the buffer within the main buffer age (kMainAgeFrames VIs)
bool FBSplit_TexReadLately(const FrameBuffer * _pBuffer);

// RMG-K lockstep's plugin side (RMGK_FBLOCK=1, read once, only with the split
// mode; see rmgk_gekko.cpp): the transitions hack stays off and the frontend
// asks for the main colour buffers (RmgkGfxLockMainBuffers).
bool FBSplit_Lock();
// The core keeps the main colour buffers' RDRAM pages inaccessible between
// frames (lockstep's read trigger). The plugin reads those buffers through
// g_fbLockArmed / g_fbLockShadow (RmgkGfxLockSetView): an armed page's bytes are
// in the core's shadow copy, at the same offset. Null when lockstep is off.
extern const unsigned char* g_fbLockArmed;
extern const unsigned char* g_fbLockShadow;
extern u32 g_fbLockPages;
