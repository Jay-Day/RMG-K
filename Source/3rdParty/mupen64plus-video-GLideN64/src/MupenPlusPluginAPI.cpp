#include "PluginAPI.h"
#include "Types.h"
#include "mupenplus/GLideN64_mupenplus.h"
#include "N64.h"
#include "RSP.h"
#include "FrameBuffer.h"
#include "CameraSmooth.h"
#include "FrameBufferSplit.h"
#include "FrameBufferLight.h"
#include "FrameBuffer.h"
#include "FBProv.h"
#include "BufferCopy/ColorBufferToRDRAM.h"
#include "GBI.h"
#include <algorithm>
#include "Config.h"
#include "FrameBufferTransitions.h"

extern "C" {

EXPORT int CALL RomOpen(void)
{
	if (rdram_size != nullptr)
		RDRAMSize = *rdram_size - 1;
	else
		RDRAMSize = 0;

	return api().RomOpen();
}

EXPORT m64p_error CALL PluginGetVersion(
	m64p_plugin_type * _PluginType,
	int * _PluginVersion,
	int * _APIVersion,
	const char ** _PluginNamePtr,
	int * _Capabilities
)
{
	return api().PluginGetVersion(_PluginType, _PluginVersion, _APIVersion, _PluginNamePtr, _Capabilities);
}

EXPORT m64p_error CALL PluginStartup(
	m64p_dynlib_handle CoreLibHandle,
	void *Context,
	void (*DebugCallback)(void *, int, const char *)
)
{
	// RMG-K: the split frame buffer switch (RMGK_FBSPLIT) is read once, here
	FBSplit_Enabled();
	return api().PluginStartup(CoreLibHandle, Context, DebugCallback);
}

#ifdef M64P_GLIDENUI
EXPORT m64p_error CALL PluginConfig(void* parent)
{
	return api().PluginConfig(parent);
}
#endif // M64P_GLIDENUI

EXPORT m64p_error CALL PluginShutdown(void)
{
	return api().PluginShutdown();
}

EXPORT void CALL ReadScreen2(void *dest, int *width, int *height, int front)
{
	api().ReadScreen2(dest, width, height, front);
}

EXPORT void CALL SetRenderingCallback(void (*callback)(int))
{
	api().SetRenderingCallback(callback);
}

EXPORT void CALL ResizeVideoOutput(int width, int height)
{
	api().ResizeVideoOutput(width, height);
}

// RMG-K: skips rendering display lists (see RSP_SetSkipRendering) and reports
// how many were skipped and how many still rendered since the last call
EXPORT void CALL RmgkSetSkipRendering(int skip, unsigned int * skipped, unsigned int * rendered)
{
	RSP_SetSkipRendering(skip != 0, skipped, rendered);
}

// RMG-K lockstep (RMGK_FBLOCK=1 with RMGK_FBSPLIT=1, see
// rmgk_gekko.cpp): the main colour buffers, five words each (start, end,
// width, height, size), at most max; none when lockstep is off
EXPORT int CALL RmgkGfxLockMainBuffers(unsigned int * out, int max)
{
	if (!FBSplit_Lock() || !(FBSplit_Active() || g_fbLight) || out == nullptr || max <= 0)
		return 0;
	return static_cast<int>(frameBufferList().lockMainBuffers(out, static_cast<u32>(max)));
}

// RMG-K: copies dropped during the last lists are freed (GL deletes); the frontend calls this at the
// frame end, before the pacing wait
EXPORT void CALL RmgkGfxLockReapCopies()
{
	FBLock_ReapCopies();
}

// Copies of the picture: _dest holds _rows rows of
// _width pixels taken from buffer _src at (_srcX, _srcY), rows going down the
// screen, or up when _flip. Drawn from a full-resolution snapshot taken now.
EXPORT int CALL RmgkGfxLockAddCopy(unsigned int _src, unsigned int _dest, unsigned int _width, unsigned int _rows,
	unsigned int _srcX, unsigned int _srcY, int _flip)
{
	FBLight_NoteUse();
	FBLight_Wake("copy");
	if (!FBSplit_Lock() || !FBSplit_Active())
		return 0;
	// _flip: bit 0 rows go up the picture, bit 1 the copy's alpha forced on
	return FBLock_AddCopy(_src, _dest, _width, _rows, _srcX, _srcY, (_flip & 1) != 0, (_flip & 2) != 0) ? 1 : 0;
}

// RMG-K lockstep: the game wrote [_start, _start + _bytes) with something that is not a
// copy of the picture (a dropped or refused copy): copies there go, images show RDRAM's texels there
EXPORT void CALL RmgkGfxLockUncover(unsigned int _start, unsigned int _bytes)
{
	if (!FBSplit_Lock() || !(FBSplit_Active() || g_fbLight))
		return;
	FBLock_Uncover(_start, _bytes);
	FBProv_Clear(_start, _bytes);   // RMG-K provenance: no picture provenance there either
}

// RMG-K provenance (FBProv.h): a journal record the frontend could not draw as a copy or image part:
// rows of _len bytes, destination _dst + k * _ds <- source _src + k * _ss, from the colour buffer at _srcStart,
// go to the provenance map with a snapshot of that buffer as it is now. Returns the texels mapped.
EXPORT unsigned int CALL RmgkProvAdd(unsigned int _srcStart, unsigned int _dst, unsigned int _src, unsigned int _len,
	unsigned int _rows, int _ds, int _ss)
{
	FBLight_NoteUse();
	FBLight_Wake("copy");
	if (!FBSplit_Lock() || !FBSplit_Active())
		return 0;
	return FBProv_Add(_srcStart, _dst, _src, _len, _rows, _ds, _ss);
}

// counters (texels mapped, loads composed, loads refused, blits, snapshots, texels cleared)
EXPORT void CALL RmgkProvStats(unsigned int * _out, int _n)
{
	if (_out != nullptr && _n > 0)
		FBProv_Stats(_out, static_cast<u32>(_n));
}

// RMG-K lockstep: the records handed over next came from the frame _back frames before the
// shown one; image parts are stamped with that frame's shown count (0 after the last record)
EXPORT void CALL RmgkGfxLockStampBack(unsigned int _back)
{
	FBLock_StampBack(_back);
}

// A part of a lock image (FBLock_AddImagePart): the picture's rectangle (_x, _y, _w, _rows)
// of the buffer at _src, copied by the game to _base plus the same offset; _flags bit 1: alpha forced on.
EXPORT int CALL RmgkGfxLockAddImagePart(unsigned int _src, unsigned int _base, unsigned int _x, unsigned int _y,
	unsigned int _w, unsigned int _rows, int _flags)
{
	FBLight_NoteUse();
	FBLight_Wake("copy");
	if (!FBSplit_Lock() || !FBSplit_Active())
		return 0;
	return FBLock_AddImagePart(_src, _base, _x, _y, _w, _rows, (_flags & 2) != 0) ? 1 : 0;
}

// Full-resolution copies of the main colour buffers as they are now, for
// RmgkGfxLockAddCopy. Returns how many.
EXPORT int CALL RmgkGfxLockSnapshotSources()
{
	FBLight_NoteUse();
	FBLight_Wake("copy");
	if (!FBSplit_Lock() || !FBSplit_Active())
		return 0;
	return static_cast<int>(FBLock_SnapshotSources());
}

// Keeps only the copies that lie inside one of the [start, end) ranges. Returns how many are left.
EXPORT int CALL RmgkGfxLockKeepCopies(const unsigned int * _ranges, int _count)
{
	if (!FBSplit_Lock())
		return 0;
	FBLock_KeepCopies(_ranges, _count < 0 ? 0 : static_cast<u32>(_count));
	if (_count <= 0)
		FBProv_Reset();   // RMG-K provenance: a new session keeps nothing
	return static_cast<int>(FBLock_CopyCount());
}

// Split mode: the CPU wrote inside these RDRAM pages (4 KB numbers). A main
// buffer holding one leaves the watched list (RmgkGfxLockMainBuffers) until the
// GPU draws into it again.
// RMG-K lockstep store gate: 1 when the game's own entry in the shipped per-game ini asks for
// frame buffer reads (copyFromRDRAM=1 or fbInfoDisabled=0), 2 in every other game (FBSplit_StoreGateMode);
// the frontend passes it to the core (RmgkLockStoreGate) before the session starts. Never the user's own settings.
EXPORT int CALL RmgkSplitStoreGate()
{
	return FBSplit_StoreGateMode();
}

// RMG-K lockstep: the core's draw records drawn over the pictures (the frontend's draw hook, on the
// emulation thread before a shown list or the frame's UpdateScreen)
EXPORT void CALL RmgkGfxLockTakeDraws()
{
	FBSplit_TakeDraws();
}

EXPORT void CALL RmgkGfxLockCpuWrote(const unsigned int * pages, int count)
{
	if (!FBSplit_Lock() || pages == nullptr || count <= 0)
		return;
	frameBufferList().lockCpuWrote(pages, static_cast<u32>(count));
}


// The core's view of the pages it keeps inaccessible (see g_fbLockArmed).
EXPORT void CALL RmgkGfxLockSetView(const unsigned char * armed, const unsigned char * shadow, int pages)
{
	const bool on = FBSplit_Lock() && armed != nullptr && shadow != nullptr && pages > 0;
	g_fbLockArmed = on ? armed : nullptr;
	g_fbLockShadow = on ? shadow : nullptr;
	g_fbLockPages = on ? static_cast<u32>(pages) : 0;
}

// RMG-K: the same for frames a rollback re-simulates and never shows (see
// RSP_SetSkipHiddenRendering)
EXPORT void CALL RmgkSetSkipHiddenRendering(int skip)
{
	RSP_SetSkipHiddenRendering(skip != 0);
}

// RMG-K: the session's number of the frame about to run, also when a rollback runs it again
// (after RmgkSetSkipHiddenRendering); -1 when the session ends
EXPORT void CALL RmgkSetSessionFrame(int frame)
{
	FBSplit_SetFrame(frame);
}

// RMG-K: 1 when the re-run frame about to run (RmgkSetSessionFrame) draws its main buffers for real, 2 when its lists
// are skipped and what its run before drew and copied stands
EXPORT int CALL RmgkRerunDraws()
{
	return FBSplit_FullRerun() ? 1 : (FBSplit_StandsRerun() ? 2 : 0);
}

// RMG-K: the session frame to re-run from once more, now drawing, because a picture was taken from a main buffer
// whose draws a re-run had dropped, or the VI holds one; -1: none. oldest: the first frame that can still run again
EXPORT int CALL RmgkTakeRedrawFrame(int oldest)
{
	return FBSplit_TakeRedrawFrame(oldest);
}

// RMG-K: the frames RmgkTakeRedrawFrame asked for could not be run
EXPORT void CALL RmgkRedrawNotRun()
{
	FBSplit_RedrawNotRun();
}

// RMG-K: where a waiting display list goes on, which the core keeps in rollback
// states (see RSP_SaveListState). The size is 0 while no list waits, and a load
// of 0 bytes says so. Save returns the bytes written, load 1 when it took the
// state.
EXPORT int CALL RmgkListStateSize(void)
{
	return static_cast<int>(RSP_ListStateSize());
}

EXPORT int CALL RmgkListStateSave(void * out, int size)
{
	return size > 0 && RSP_SaveListState(out, static_cast<unsigned int>(size)) ? size : 0;
}

EXPORT int CALL RmgkListStateLoad(const void * in, int size)
{
	return size >= 0 && RSP_LoadListState(in, static_cast<unsigned int>(size)) ? 1 : 0;
}

// RMG-K: the app's "Smash 64 camera smoothing" setting (Settings, Netplay,
// Enhancements), 1 = on, 0 = off (see CameraSmooth.cpp). Drawing only.
EXPORT void CALL RmgkSetCameraSmooth(int mode)
{
	CamSmooth_SetFromCore(mode);
}

// RMG-K: whether frame buffer emulation is on in the user's settings for the
// ROM that is open (the per-game custom settings included), 1 = on, 0 = off.
// The temporary forcing for Smash 64's results transition is not counted
// (see FrameBufferTransitions.cpp), nor is the enhanced frame buffer, which
// never writes to RDRAM. Read by the .rmgr recorder.
EXPORT int CALL RmgkGetFrameBufferEmulation(void)
{
	return (config.frameBufferEmulation.enable != 0 && !FBTransitions_IsForced() && !FBSplit_Private()) ? 1 : 0;
}

// RMG-K: on while a session has to stay in sync with other machines (netplay
// and replays). Frame buffer copies to RDRAM are synchronous then, whatever
// the copy setting (see FrameBuffer_CopyToRDRAM).
EXPORT void CALL RmgkSetNetplayTiming(int enabled)
{
	FrameBuffer_SetSyncCopies(enabled != 0);
}

} // extern "C"
