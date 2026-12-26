#ifndef CAMERA_SMOOTH_H
#define CAMERA_SMOOTH_H

// RMG-K: Smash 64 camera smoothing for Super Smash Bros. (U), Smash Remix and
// the Japanese release (see CameraSmooth.cpp). After a rollback the battle camera jumps to where the
// corrected game puts it; this draws the main camera as if its eye and focal
// point had stayed frozen during the rollback and then eased back with the
// game's own camera easing. Drawing only: the plugin reads the game's camera
// from RDRAM and never writes it.

#include <atomic>

#include "Types.h"

// 1 = on, 0 = off. RSP thread only: it changes at the start of a display list
// (CamSmooth_Poll), never in the middle of one.
extern int g_camSmoothMode;

// The mode asked for by the app's setting (CamSmooth_SetFromCore). Any thread.
extern std::atomic<int> g_camSmoothRequested;

// RSP thread: switches g_camSmoothMode to g_camSmoothRequested.
void CamSmooth_ApplyRequested();

// Start of every display list, before anything else reads g_camSmoothMode
// for it. Off and unchanged: one relaxed load and a compare.
inline void CamSmooth_Poll()
{
	if (g_camSmoothRequested.load(std::memory_order_relaxed) != g_camSmoothMode)
		CamSmooth_ApplyRequested();
}

// RmgkSetCameraSmooth: the app's setting, 1 = on, anything else = off. Any
// thread.
void CamSmooth_SetFromCore(int _mode);

// Start of every display list, also of frames a rollback re-simulates (before
// the hidden-rendering skip), after FBTransitions_Update.
void CamSmooth_BeginDList(bool _hidden);

// G_MTX_PROJECTION | G_MTX_LOAD, before the matrix is copied into
// gSP.matrix.projection. May replace _mtx with the presented camera's matrix.
void CamSmooth_OnProjectionLoad(f32 _mtx[4][4]);

// RSP_SetSkipHiddenRendering(true): the next frame is a re-simulated one,
// i.e. a rollback is under way.
void CamSmooth_NoteHidden();

// Renderer stops: forget the camera state.
void CamSmooth_Reset();

#endif // CAMERA_SMOOTH_H
