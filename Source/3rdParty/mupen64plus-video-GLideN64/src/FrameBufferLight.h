#pragma once

// RMG-K split and lock modes: the light path. A game that does not use its frame buffers for a while is drawn as
// with frame buffer emulation off: one picture, no texture or draw tracking. The picture stays in the private
// buffer the game would have drawn into, so the full mode takes over again as soon as the game uses a buffer: a
// texture load or background from one, a colour image that is not a main buffer, a copy or a write by the CPU,
// other screen settings. Pictures only: nothing here reaches RDRAM, the core or a save.
// RMGK_FBLIGHT=1 (set by the Enhanced frame buffer setting): on for the games of the Smash transitions list. Needs a
// session with the lock mode.

#include "Types.h"

extern bool g_fbLight;			// the light path is on
extern bool g_fbLightDepth;		// and the colour image is the depth image

// The start of every display list, before anything of it is drawn.
void FBLight_Update(bool _hidden);
// The game used a frame buffer: the full mode stays for a while.
void FBLight_NoteUse();
// Back to the full mode. _bind: the current colour image is bound again (inside a list).
void FBLight_Wake(const char * _why, bool _bind = false, bool _flush = true);
// A colour image of the light path; false: the full mode took over.
bool FBLight_ColorImage(u32 _address, u32 _width, u32 _size);
// A texture load or background: rows of rowBytes bytes, stride apart
struct FBLightLoad {
	enum Kind { Block, Tile, Background, Sprite } kind;
	u32 address, bytes;	// bytes: the whole load as the full mode counts it
	u32 rowBytes, rows, stride;
	u32 width, size;	// the image's row width and texel size
};
// true: the full mode would take it from a buffer's or copy's picture (its own tests), and took over. A palette load
// is never served from one and needs no call.
bool FBLight_Load(const FBLightLoad & _load);
// A hidden list the light path draws whole starts or ends: the full mode drops the rest of its draws into main
// buffers when it takes over inside it.
void FBLight_HiddenRun(bool _on);
// A draw while the colour image is the depth image; false: nothing of it shows, no draw. One that also writes depth
// wakes the full mode.
bool FBLight_DepthDraw();
// The start of every screen update: other screen settings or an unknown origin wake the full mode.
void FBLight_CheckVi();
// A hidden list, not drawn: whether it draws into this colour image, no main buffer.
bool FBLight_UsesColorImage(u32 _address);
// The buffers go (FrameBufferList::destroy).
void FBLight_Reset();
