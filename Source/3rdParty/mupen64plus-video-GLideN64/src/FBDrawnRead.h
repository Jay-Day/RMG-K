#ifndef FBDRAWNREAD_H
#define FBDRAWNREAD_H

#include "Types.h"

struct FrameBuffer;

// RMG-K drawn reads (split and lock modes, FrameBufferSplit.h). A game may draw into a colour image and load
// it straight back into TMEM as a palette or small texture (some games load a sprite's shaded palette
// this way); RDRAM never holds the drawn pixels in these modes. A load whose bytes lie in this frame's
// draw boxes, with no write to those RDRAM pages since, gets those pixels read back from the GPU at native size
// into the plugin's private view of the load (gDP.cpp _rdramView). Main buffers and depth images are left out;
// tile and block loads only when small and no frame buffer texture serves them.

// FrameBufferList::setBufferChanged: a draw into _pBuffer that reaches the GPU
void FBDrawn_NoteDraw(FrameBuffer * _pBuffer, f32 _maxY);
// read backs are kept per buffer until its picture changes: a draw changes the rows it can reach (scissor top to
// _maxY), anything else (a copy into the buffer, a new texture, the buffer made again or gone) all of it
void FBDrawn_ForgetDrawn(const FrameBuffer * _pBuffer, f32 _maxY);
void FBDrawn_ForgetRows(const FrameBuffer * _pBuffer, s32 _y0, s32 _y1);
void FBDrawn_Forget(const FrameBuffer * _pBuffer);
// _pBuffer stops being the colour image, or the list ends: if a drawn read has read it back and it was drawn over
// since, its read back starts now and the next read takes it unless rows were dropped in between, so it waits less
// for the GPU. Not in hidden (rollback) frames. Needs pixel buffers (else reads wait as before).
// A buffer whose last one no read has asked for yet gets no other one, also across hidden frames.
void FBDrawn_Leave(FrameBuffer * _pBuffer);
// A rectangle that gives each pixel one of two constant colours, chosen by a texel's alpha of 0 or 1 (a sprite's palette
// between a light's two colours): which pixels get which is read back once per texture and geometry; after that the
// colours are filled in here, and a load of its pixels needs no read back.
// g_fbDrawnRects: a small load was read back, so rectangles are looked at. FBDrawn_NoteRect: one was just drawn, its
// textures still bound; FBDrawn_NoteDraw follows
extern bool g_fbDrawnRects;
void FBDrawn_NoteRect(const FrameBuffer * _pBuffer, f32 _ulx, f32 _uly, f32 _lrx, f32 _lry, s16 _s, s16 _t, f32 _dsdx, f32 _dtdy);
// _on false: no load by address reads a drawn buffer back. For a game whose drawn palettes a special case writes to
// RDRAM instead (texturedRectPaletteMod): the buffer has nothing to read, and what that case takes from texture memory
// must not come from the GPU
void FBDrawn_Allow(bool _on);
// the frame buffers go (FrameBuffer_Destroy): read backs and pixel buffers too
void FBDrawn_Destroy();
// a load of the RDRAM bytes [_address, _address + _bytes) starts: reads back what applies
void FBDrawn_Begin(u32 _address, u32 _bytes);
void FBDrawn_End();
// RMG-K exact load mapping (FBLoadMap.h): the native picture of every texel of _b (texture texel (x + _padX, y + _padY))
// in [_address, _address + _bytes) for the next _rdramView; ended by FBDrawn_End. false: nothing read
bool FBDrawn_BeginNative(FrameBuffer * _b, u32 _padX, u32 _padY, u32 _address, u32 _bytes);
// _rdramView: whether [_address, _address + _bytes) meets the current load's drawn bytes, and
// patching a view (RDRAM byte order) of [_base, _stop), _base a multiple of 8
bool FBDrawn_Meets(u32 _address, u32 _bytes);
void FBDrawn_Patch(u8 * _view, u32 _base, u32 _stop);

// loads at most this many bytes count as small (a 16x16 16-bit texture)
const u32 kFBDrawnSmallBytes = 512;

#endif // FBDRAWNREAD_H
