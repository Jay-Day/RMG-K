#ifndef FBBYTECMP_H
#define FBBYTECMP_H

#include <vector>
#include "Types.h"

struct FrameBuffer;

// RMG-K byte compare (split and lock modes, FrameBufferSplit.h). RDRAM under a buffer never gets the chip's
// picture, so each buffer keeps a reference: the RDRAM bytes as the game saw them when the chip last drew each
// texel, or when RDRAM was last copied into the picture. A texel whose bytes now differ (written by the CPU, DMA,
// RSP or a state load) is newer in RDRAM; equal bytes: the picture is. The core's DMA write ranges (RmgkDmaWrites;
// PI, SP, SI DMA and the HLE RSP) mark the words they cover as changed whatever their bytes. Texture loads also
// use the page stamps (CPU writes of the same bytes) and serve saved copies the CPU filters in place
// (FBSplit_SavedCopy). Picture only: RDRAM is never written.
bool FBBc_On();
// the core's DMA write ranges (picture only; nullptr with an older core)
struct RmgkDmaRange { unsigned int start, length; };
typedef unsigned int (*ptr_RmgkDmaWrites)(unsigned int _since, RmgkDmaRange * _out, unsigned int _max, unsigned int * _now);
extern ptr_RmgkDmaWrites g_rmgkDmaWrites;
// the pages whose DMA writes the core notes (one byte per 4 KB page of RDRAM, kept up to date here)
typedef void (*ptr_RmgkDmaWatch)(const unsigned char * _pages, unsigned int _count);
extern ptr_RmgkDmaWatch g_rmgkDmaWatch;
// takes the ranges written since the last call into the references they meet; at every list start (the CPU,
// DMA and RSP do not run within a list) and before the consumers that run outside lists
void FBBc_PullDma();
bool FBBc_Has(const FrameBuffer * _pBuffer);
// saveBuffer: a buffer was made and seeded from RDRAM
void FBBc_Created(FrameBuffer * _pBuffer);
// setBufferChanged: a draw into the colour image that reaches the GPU, or (_dropped) one a rollback re-run drops
// (g_fbSplitDrop): its box only clears DMA bits, the reference keeps its bytes (FBBc_Refresh)
void FBBc_NoteDraw(FrameBuffer * _pBuffer, f32 _maxY, bool _dropped = false);
// a list leaves the buffer (saveBuffer) or ends (FBBc_ListEnd, the current buffer): the reference takes
// RDRAM over the box this list drew
void FBBc_Refresh(FrameBuffer * _pBuffer);
void FBBc_ListEnd();
// RDRAM's raw bytes [_raw, _raw + _bytes) were copied into the picture (RDRAMtoColorBuffer)
void FBBc_Absorb(FrameBuffer * _pBuffer, u32 _raw, u32 _bytes);
// as RDRAMtoColorBuffer copied: all of [_address, + _bytes) or the units at _raw, each only where its 5551 /
// 8888 alpha is set unless _fullAlpha
void FBBc_AbsorbCopy(FrameBuffer * _pBuffer, u32 _address, u32 _bytes, const std::vector<u32> & _raw, bool _fullAlpha);
// a texture load of _rows rows of _rowBytes bytes, _stride apart, from _address: true when any byte differs
// from the reference (RDRAM serves the load). No reference yet: one is taken, and false
bool FBBc_LoadChanged(FrameBuffer * _pBuffer, u32 _address, u32 _rowBytes, u32 _rows, u32 _stride);
// the same for a buffer kept by the light path (FrameBufferLight.h): whether the bytes are still its picture's. Only
// reads: no reference is made, no DMA range taken
bool FBBc_LightSame(const FrameBuffer * _pBuffer, u32 _address, u32 _rowBytes, u32 _rows, u32 _stride);
// the texel of _psz bytes at the N64 address _address is unchanged since the chip drew it (false: no reference)
bool FBBc_TexelSame(const FrameBuffer * _pBuffer, u32 _address, u32 _psz);
// percent of the reference's words RDRAM still holds; -1: no reference
int FBBc_UnchangedPercent(const FrameBuffer * _pBuffer);
// Diff-then-draw (RT64's per-pixel CPU changes, with the reference as a private mirror of RDRAM): at the start
// of every shown list (FBBc_DiffAll) and shown screen update (FBBc_DiffShown), the units of the pages written
// since the buffer's last check that differ from its reference, or that a DMA range covers, are drawn into its
// picture at native-pixel size and become the reference. Rollback re-runs draw nothing; the first shown check
// draws the net difference. Not drawn: saved copies and 4/8-bit buffers (texture loads compare their bytes)
void FBBc_DiffAll();
void FBBc_DiffShown(FrameBuffer * _pBuffer);
// ~FrameBuffer: a drawn buffer's reference outlives it (a ring of a few), for FBBc_Ghosts
void FBBc_Gone(FrameBuffer * _pBuffer);
// FrameBufferList::destroy: the core lets go of the page filter (set again by the next reference)
void FBBc_Release();
// FrameBufferList::destroy, after the buffers: no gone references or watched pages are left
void FBBc_Reset();
// a new buffer's seed from RDRAM [_start, _start + _bytes), units of _psz: false when no gone buffer's
// reference meets it (take it all); else _keep gets the raw addresses of the units whose bytes differ from
// every gone reference there (equal bytes hold no picture: RDRAM never got the gone buffer's)
bool FBBc_Ghosts(u32 _start, u32 _bytes, u32 _psz, std::vector<u32> & _keep);
// nearly all of RDRAM [_start, _start + _bytes) is as it was when the chip drew over it, in buffers that are gone
bool FBBc_NoPicture(u32 _start, u32 _bytes);

#endif // FBBYTECMP_H
