#ifndef RSP_H
#define RSP_H

#include "Types.h"
#include "N64.h"

typedef struct
{
	u32 PC[18], PCi;
	u32 F5DL[10];
	u32 uc_start, uc_dstart, uc_dsize, cmd, nextCmd;
	u32 w0, w1;
	s32 count;
	bool busy, halt, infloop;
	u32 segmentsSet;	// RMG-K: a bit for each segment the list set (RSP_SaveListState)
	bool LLE;
	char romname[21];
	wchar_t pluginpath[PLUGIN_PATH_SIZE];
} RSPInfo;

extern RSPInfo RSP;

extern u32 DepthClearColor;
extern u32 rectDepthBufferCopyFrame;
// RMG-K: GraphicsDrawer.cpp
bool texrectsWriteRDRAM();
bool texrectsWriteRDRAM(u32 _address, u32 _width, u32 _size, u32 _scissorXl, u32 _scissorYl);

#define RSP_SegmentToPhysical( segaddr ) ((gSP.segment[(segaddr >> 24) & 0x0F] + (segaddr & RDRAMSize)) & RDRAMSize)

void RSP_Init();
void RSP_ProcessDList();
// Loads a 64 byte N64 matrix from RDRAM. Returns false and leaves mtx
// untouched if address does not hold a whole matrix within RDRAM.
bool RSP_LoadMatrix( f32 mtx[4][4], u32 address );
void RSP_CheckDLCounter();
void RSP_SetSkipRendering(bool _skip, u32 * _skipped, u32 * _rendered);
bool RSP_SkipRenderingOn();	// lists are skipped for a fast-forward (RSP_SetSkipRendering)
void RSP_SetSkipHiddenRendering(bool _skip);
// RMG-K: where a waiting display list goes on, for rollback states
u32 RSP_ListStateSize();
bool RSP_SaveListState(void * _out, u32 _size);
bool RSP_LoadListState(const void * _in, u32 _size);

#endif
