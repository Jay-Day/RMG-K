#ifndef FBPROV_H
#define FBPROV_H

#include "Types.h"

struct FrameBuffer;

// RMG-K pixel provenance: a map from destination texels in RDRAM to the picture texels the game's CPU
// copied there, for copies the frontend could not turn into a plain copy or a lock image. Records come at
// the shown frame's end (RmgkProvAdd) with a snapshot of their source buffer; a texture load no copy serves
// is composed from the map (FBProv_Compose). Picture only: nothing here writes RDRAM or reaches the core.

// a record: rows of len bytes, destination dst + k * ds <- source src + k * ss, from the colour buffer
// at _srcStart (16-bit texels only). Returns the texels mapped.
u32 FBProv_Add(u32 _srcStart, u32 _dst, u32 _src, u32 _len, u32 _rows, s32 _ds, s32 _ss);
// the game wrote [_start, _start + _bytes) with something else (a dropped or refused copy): no provenance there
void FBProv_Clear(u32 _start, u32 _bytes);
bool FBProv_Holds(u32 _address);	// the map has a picture for the texel there
// the chip drew into [_start, _end]: what the map holds there is no longer the picture
void FBProv_ChipDrew(u32 _start, u32 _end);
// a new session or ROM: everything goes
void FBProv_Reset();
// the plugin's frame buffers go (FrameBufferList::destroy): the snapshots' textures are freed
void FBProv_Destroy();
// in CheckForFrameBufferTexture when no copy serves the load: a lock copy composed from the map (kept
// with the other copies, so later loads of the same bytes are served by FBLock_FindCopy), or nullptr
FrameBuffer * FBProv_Compose(u32 _address, u32 _bytes);
// whether FBProv_Compose may serve a load of _rows rows of _rowBytes bytes, _stride apart: it holds copied texels, and
// none whose bytes changed since. Only reads
bool FBProv_Holds(u32 _address, u32 _rowBytes, u32 _rows, u32 _stride);
// the snapshots' textures, in bytes. _free: those the map doesn't name are freed first
u64 FBProv_Bytes(bool _free);
// sets the bit of each page with mapped texels
void FBProv_Pages(u32 (& _pages)[64]);
// counters for the lockstep log line (texels mapped, loads composed / refused, blits)
void FBProv_Stats(u32 * _out, u32 _n);

#endif // FBPROV_H
