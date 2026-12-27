#include "PluginAPI.h"
#include "Types.h"
#include "mupenplus/GLideN64_mupenplus.h"
#include "N64.h"
#include "RSP.h"
#include "FrameBuffer.h"
#include "CameraSmooth.h"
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

// RMG-K: the same for frames a rollback re-simulates and never shows (see
// RSP_SetSkipHiddenRendering)
EXPORT void CALL RmgkSetSkipHiddenRendering(int skip)
{
	RSP_SetSkipHiddenRendering(skip != 0);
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
// (see FrameBufferTransitions.cpp). Read by the .rmgr recorder.
EXPORT int CALL RmgkGetFrameBufferEmulation(void)
{
	return (config.frameBufferEmulation.enable != 0 && !FBTransitions_IsForced()) ? 1 : 0;
}

// RMG-K: on while a session has to stay in sync with other machines (netplay
// and replays). Frame buffer copies to RDRAM are synchronous then, whatever
// the copy setting (see FrameBuffer_CopyToRDRAM).
EXPORT void CALL RmgkSetNetplayTiming(int enabled)
{
	FrameBuffer_SetSyncCopies(enabled != 0);
}

} // extern "C"
