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

// A texture load found a frame buffer (CheckForFrameBufferTexture). The depth
// image drawn as a colour image only matters for the picture if it is read as
// a texture; on a hidden frame, a list whose only other target is a depth image
// not read as a texture recently is skipped.
void FBSplit_NoteTexRead(u32 _bufferAddress);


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
bool FBSplit_TakeHoldScreen();	// after FBSplit_EarlyOrigin: this screen update presents nothing
// No buffer at VI_ORIGIN (VI.cpp calls it before making one from RDRAM): the
// origin of a whole picture finished at this or the previous screen update to
// show instead, or 0. When it returns an origin, no buffer is made.
u32 FBSplit_EarlyNoOrigin();
// The origin early presentation chose does not fit its buffer (the picture would read past the
// buffer's texture): the screen update shows the VI origin instead (renderBuffer), never dropping
// the buffer the lists drew
void FBSplit_EarlyFellBack(u32 _viOrigin);
// A window change (the buffers are made again): early presentation's per-buffer list counts restart
void FBSplit_WindowChanged();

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
