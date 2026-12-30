#include <algorithm>
#include <atomic>
#include <cstring>
#include "DebugDump.h"
#include "RSP.h"
#include "RDP.h"
#include "N64.h"
#include "uCodes/F3D.h"
#include "uCodes/Turbo3D.h"
#include "uCodes/T3DUX.h"
#include "uCodes/ZSortBOSS.h"
#include "VI.h"
#include "Combiner.h"
#include "FrameBuffer.h"
#include "DepthBuffer.h"
#include "FrameBufferInfo.h"
#include "GBI.h"
#include "PluginAPI.h"
#include "Config.h"
#include "TextureFilterHandler.h"
#include "DisplayWindow.h"
#include "FrameBufferTransitions.h"
#include "CameraSmooth.h"
#include "FrameBufferSplit.h"
#include "FrameBufferLight.h"
#include "FBByteCmp.h"
#include "FBDrawnRead.h"
#include "FBLoadMap.h"

using namespace std;

#define SP_STATUS_HALT 0x0001
#define SP_STATUS_BROKE 0x0002
#define SP_STATUS_TASKDONE 0x0200

RSPInfo		RSP;

// RMG-K: skipping display lists while a recording fast-forwards. What the game
// sees of a display list is gDPFullSync's effect on the registers, so a task is
// skipped only when its display list certainly ends with that sync (see
// _canSkipDList). Anything less certain is rendered.
static std::atomic<bool> s_skipRendering(false);
static std::atomic<u32> s_skippedDLists(0);
static std::atomic<u32> s_renderedDLists(0);
// RMG-K: the same skip for frames rollback re-simulates and never shows. Every
// player has to end up with the same memory whether or not a frame was
// re-simulated, so it only applies while drawing can't write to RDRAM.
static std::atomic<bool> s_skipHiddenRendering(false);

void RSP_SetSkipRendering(bool _skip, u32 * _skipped, u32 * _rendered)
{
	s_skipRendering = _skip;
	if (_skipped != nullptr)
		*_skipped = s_skippedDLists.exchange(0);
	if (_rendered != nullptr)
		*_rendered = s_renderedDLists.exchange(0);
}

bool RSP_SkipRenderingOn()
{
	return s_skipRendering.load(std::memory_order_relaxed);
}

// Walks the task's display list the way _ProcessDList does, without drawing,
// and reports whether its top level ends with gDPFullSync. Calls are followed
// for the segments they set (_segments is updated); a conditional inside a call
// can only cut that call short, but one at the top level could end the task
// before the sync. A list whose texture rectangles may write game memory
// (GraphicsDrawer.cpp) is not skipped either.
// kLight (FrameBufferLight.h): _uses is set when the list has a colour image the light path does not keep, _draws when
// it has a main buffer as one.
template <bool kLight>
static
bool _canSkipDList(u32 * _segments, bool * _uses = nullptr, bool * _draws = nullptr)
{
	bool f3dex2;
	switch (GBI.getMicrocodeType()) {
	case F3D:
	case F3DEX:
	case F3DEX095:
	case L3D:
	case L3DEX:
	case S2DEX_1_03:
	case S2DEX_1_05:
	case S2DEX_1_07:
		f3dex2 = false;
		break;
	case F3DEX2:
	case L3DEX2:
	case S2DEX2:
	case F3DZEX2OOT:
	case F3DZEX2MM:
		f3dex2 = true;
		break;
	default:
		return false;
	}

	const bool writers = texrectsWriteRDRAM();
	bool s2dex = false; // its backgrounds are drawn as texture rectangles
	switch (GBI.getMicrocodeType()) {
	case S2DEX_1_03:
	case S2DEX_1_05:
	case S2DEX_1_07:
	case S2DEX2:
		s2dex = true;
	}
	if (s2dex && (config.generalEmulation.hacks & hack_Ogre64) != 0)
		return false; // its YUV sprites go to memory (S2DEX.cpp)
	u32 ciAddress = gDP.colorImage.address, ciWidth = gDP.colorImage.width, ciSize = gDP.colorImage.size;
	u32 scissorXl = static_cast<u32>(gDP.scissor.xl), scissorYl = static_cast<u32>(gDP.scissor.yl);

	u32 pc[sizeof(RSP.PC) / sizeof(RSP.PC[0])];
	u32 depth = 0;
	pc[0] = RSP.PC[0];
	u32 previous = 0x100; // the top level's last command
	for (u32 i = 0; i < 0x40000; ++i) {
		if ((pc[depth] + 8) > RDRAMSize)
			return false;
		const u32 w0 = *(u32*)&RDRAM[pc[depth]];
		const u32 w1 = *(u32*)&RDRAM[pc[depth] + 4];
		const u32 cmd = _SHIFTR(w0, 24, 8);
		pc[depth] += 8;

		if (writers) {
			if (cmd == G_SETCIMG) {
				ciAddress = (_segments[(w1 >> 24) & 0x0F] + (w1 & RDRAMSize)) & RDRAMSize;
				ciWidth = _SHIFTR(w0, 0, 12) + 1;
				ciSize = _SHIFTR(w0, 19, 2);
			} else if (cmd == G_SETSCISSOR) {
				scissorXl = _SHIFTR(w1, 12, 12);
				scissorYl = _SHIFTR(w1, 0, 12);
			} else if (cmd == G_BRANCH_Z || cmd == G_BRANCH_W) {
				return false; // what it branches to is not followed
			} else if ((cmd == G_TEXRECT || cmd == G_TEXRECTFLIP || s2dex) &&
				texrectsWriteRDRAM(ciAddress, ciWidth, ciSize, scissorXl, scissorYl)) {
				return false;
			}
		}
		if (cmd == G_ENDDL) {
			if (depth == 0)
				return previous == G_RDPFULLSYNC;
			--depth;
			continue;
		}
		if (cmd == G_DL) {
			const u32 address = (_segments[(w1 >> 24) & 0x0F] + (w1 & RDRAMSize)) & RDRAMSize;
			if ((address + 8) <= RDRAMSize) {
				if (_SHIFTR(w0, 16, 8) == G_DL_PUSH) {
					if (depth < GBI.PCStackSize - 1)
						pc[++depth] = address;
				} else if (_SHIFTR(w0, 16, 8) == G_DL_NOPUSH) {
					if (address == pc[depth] - 8)
						return false; // a branch to itself: RSP.infloop
					pc[depth] = address;
				}
			}
		} else if (cmd == G_MOVEWORD) {
			if (f3dex2 && _SHIFTR(w0, 16, 8) == G_MW_SEGMENT)
				_segments[_SHIFTR(w0, 2, 4)] = w1 & 0x00FFFFFF;
			else if (!f3dex2 && _SHIFTR(w0, 0, 8) == G_MW_SEGMENT)
				_segments[_SHIFTR(w0, 10, 4)] = w1 & 0x00FFFFFF;
		} else if (cmd == G_LOAD_UCODE || cmd == G_SELECT_DL) {
			return false;
		} else if (depth == 0 && (cmd == G_BRANCH_Z || cmd == G_BRANCH_W || cmd == G_CULLDL)) {
			return false;
		} else if (kLight && cmd == G_SETCIMG) {
			const u32 address = (_segments[(w1 >> 24) & 0x0F] + (w1 & RDRAMSize)) & RDRAMSize;
			if (FBLight_UsesColorImage(address))
				*_uses = true;
			else if (address != gDP.depthImageAddress)
				*_draws = true;
		}
		if (depth == 0)
			previous = cmd;
	}
	return false;
}

void RSP_SetSkipHiddenRendering(bool _skip)
{
	s_skipHiddenRendering = _skip;
	FBSplit_HiddenFrame(_skip);
	// RMG-K smooth camera: a re-simulated frame follows, i.e. a rollback
	if (_skip && g_camSmoothMode != 0)
		CamSmooth_NoteHidden();
}

static
void _ProcessDList()
{
	while (!RSP.halt) {
		if ((RSP.PC[RSP.PCi] + 8) > RDRAMSize) {
#ifdef DEBUG_DUMP
			if ((config.debug.dumpMode & DEBUG_DETAIL) != 0)
				DebugMsg(DEBUG_DETAIL | DEBUG_ERROR, "// Attempting to execute RSP command at invalid RDRAM location\n");
			else if ((config.debug.dumpMode & DEBUG_NORMAL) != 0)
				DebugMsg(DEBUG_NORMAL | DEBUG_ERROR, "Attempting to execute RSP command at invalid RDRAM location\n");
			else if ((config.debug.dumpMode & DEBUG_LOW) != 0)
				DebugMsg(DEBUG_LOW | DEBUG_ERROR, "ATTEMPTING TO EXECUTE RSP COMMAND AT INVALID RDRAM LOCATION\n");
#endif
			break;
		}

		RSP.w0 = *(u32*)&RDRAM[RSP.PC[RSP.PCi]];
		RSP.w1 = *(u32*)&RDRAM[RSP.PC[RSP.PCi] + 4];
		RSP.cmd = _SHIFTR(RSP.w0, 24, 8);

#ifdef DEBUG_DUMP
		DebugMsg(DEBUG_LOW, "0x%08lX: CMD=0x%02lX W0=0x%08lX W1=0x%08lX\n", RSP.PC[RSP.PCi], _SHIFTR(RSP.w0, 24, 8), RSP.w0, RSP.w1);
#endif

		RSP.PC[RSP.PCi] += 8;
		u32 pci = RSP.PCi;
		if (RSP.count == 1)
			--pci;
		RSP.nextCmd = _SHIFTR(*(u32*)&RDRAM[RSP.PC[pci]], 24, 8);

		GBI.cmd[RSP.cmd](RSP.w0, RSP.w1);
		RSP_CheckDLCounter();
	}
}

static
void _ProcessDListFactor5()
{
	// Lemmy's note: read first 64 bits of this dlist
	RSP.F5DL[0] = _SHIFTR(*(u32*)&RDRAM[RSP.PC[0]], 0, 24);
	RSP.PC[0] += 8;

	static u32 vAddrToClear[7] = { 0x11C >> 2, 0x120 >> 2, 0x124 >> 2, 0x37C >> 2,
		0x58C >> 2, 0x5B0 >> 2, 0x5B4 >> 2};
	u32 * pDmem32 = reinterpret_cast<u32*>(DMEM);
	for (u32 i = 0; i < 7; ++i)
		pDmem32[vAddrToClear[i]] = 0U;

	while (!RSP.halt) {
		if ((RSP.PC[RSP.PCi] + 8) > RDRAMSize) {
			break;
		}

		RSP.w0 = *(u32*)&RDRAM[RSP.PC[RSP.PCi]];
		RSP.w1 = *(u32*)&RDRAM[RSP.PC[RSP.PCi] + 4];
		RSP.cmd = _SHIFTR(RSP.w0, 24, 8);

#ifdef DEBUG_DUMP
		DebugMsg(DEBUG_LOW, "0x%08lX: CMD=0x%02lX W0=0x%08lX W1=0x%08lX\n", RSP.PC[RSP.PCi], _SHIFTR(RSP.w0, 24, 8), RSP.w0, RSP.w1);
#endif

		RSP.nextCmd = _SHIFTR(*(u32*)&RDRAM[RSP.PC[RSP.PCi] + 8], 24, 8);

		GBI.cmd[RSP.cmd](RSP.w0, RSP.w1);
		RSP.PC[RSP.PCi] += 8;
		RSP_CheckDLCounter();
	}
}

void RSP_CheckDLCounter()
{
	if (RSP.count != -1) {
		--RSP.count;
		if (RSP.count == 0) {
			RSP.count = -1;
			--RSP.PCi;
			DebugMsg(DEBUG_NORMAL, "End of DL\n");
		}
	}
}

// A list can wait at a branch to itself until the CPU writes the next commands there (RSP.infloop).
// The game then has it looked at thousands of times a frame: where it waits, and the command there
static u32 s_waitPC = 0, s_waitCmd[2];

static
void _listWaits()
{
	*REG.SP_STATUS &= ~(SP_STATUS_TASKDONE | SP_STATUS_HALT | SP_STATUS_BROKE);
}

void RSP_ProcessDList()
{
	FBSplit_NewCall();
	FBBc_PullDma();	// RMG-K byte compare: what DMA and the RSP wrote since the last list
	// still the same command: it would only wait again
	if (RSP.infloop && s_waitPC != 0 && s_waitPC == RSP.PC[RSP.PCi] && !dwnd().isResizeWindow() &&
		memcmp(s_waitCmd, RDRAM + s_waitPC, sizeof(s_waitCmd)) == 0) {
		_listWaits();
		return;
	}
	// RMG-K byte compare (FBByteCmp.h): the list's box in the current buffer, before the CPU runs again
	struct BcListEnd { ~BcListEnd() { FBBc_ListEnd(); } } bcListEnd;
	RSP.LLE = false;

	// RMG-K diff-then-draw (FBByteCmp.h): what the CPU, DMA and RSP wrote over the buffers since, into their pictures
	FBBc_DiffAll();

	if (RSP.infloop) {
		RSP.infloop = false;
		RSP.halt = false;
	} else {
		FBLight_Update(s_skipHiddenRendering);
		FBTransitions_Update();
		// RMG-K smooth camera (CameraSmooth.cpp): takes up a mode change from
		// the app's setting, then reads the camera this list draws, also for a
		// hidden list about to be skipped
		CamSmooth_Poll();
		if (g_camSmoothMode != 0)
			CamSmooth_BeginDList(s_skipHiddenRendering);

		if (*REG.VI_ORIGIN != VI.lastOrigin || VI_SizeRegsChanged()) {
			VI_UpdateSize();
			dwnd().updateScale();
		}

		RSP.PC[0] = *(u32*)&DMEM[0x0FF0];
		RSP.PCi = 0;
		RSP.count = -1;
		RSP.segmentsSet = 0;
		gDP.half_1 = 0;

		RSP.halt = false;
		RSP.busy = true;

		gSP.matrix.stackSize = min( 32U, *(u32*)&DMEM[0x0FE4] >> 6 );
		if (gSP.matrix.stackSize == 0)
			gSP.matrix.stackSize = 32;
		gSP.matrix.modelViewi = 0;
		gSP.status[0] = gSP.status[1] = gSP.status[2] = gSP.status[3] = 0;
		gSP.geometryMode = 0U;
		memset(&gSP.lookat, 0, sizeof(gSPInfo::lookat));
		gSP.lookat.xyz[0][Y] = gSP.lookat.xyz[1][X] = 1.0f;
		gSP.changed |= CHANGED_MATRIX | CHANGED_LIGHT | CHANGED_LOOKAT | CHANGED_GEOMETRYMODE;
		gSP.tri_num = 0;
		gSP.cbfd.advancedLighting = false;
		gDP.changed &= ~CHANGED_CPU_FB_WRITE;
		gDPSetTexturePersp(G_TP_PERSP);

		// Get the start of the display list and the length of it
		const u32 dlist_start = *(u32*)(DMEM + 0xFF0);
		const u32 dlist_length = *(u32*)(DMEM + 0xFF4);
		DebugMsg(DEBUG_NORMAL, "--- NEW DLIST --- ucode: %d, fbuf: %08lx, fbuf_width: %d, dlist start: %08lx, dlist_length: %d, x_scale: %f, y_scale: %f\n",
			GBI.getMicrocodeType(), *REG.VI_ORIGIN, *REG.VI_WIDTH, dlist_start, dlist_length, (*REG.VI_X_SCALE & 0xFFF) / 1024.0f, (*REG.VI_Y_SCALE & 0xFFF) / 1024.0f);

		u32 uc_start = *(u32*)&DMEM[0x0FD0];
		u32 uc_dstart = *(u32*)&DMEM[0x0FD8];
		u32 uc_dsize = *(u32*)&DMEM[0x0FDC];

		if ((uc_start != RSP.uc_start) || (uc_dstart != RSP.uc_dstart))
			gSPLoadUcodeEx(uc_start, uc_dstart, uc_dsize);
		gSPBeginOtherMode(uc_dstart, uc_dsize);

		depthBufferList().setCleared(false);

		if (GBI.getMicrocodeType() == ZSortBOSS) {
			RSP.PC[1] = *(u32*)&DMEM[0xff8];
			*REG.SP_STATUS &= ~0x300;  // clear sig1 | sig2
			*REG.SP_STATUS |= 0x800;   // set sig4
		}

		// RMG-K split frame buffer mode (FrameBufferSplit.h): the buffers the VI
		// showed recently are the main ones. Only reads registers.
		FBSplit_NoteOrigin(*REG.VI_ORIGIN);
		// RMG-K: nor does anybody see what is drawn while a resize waits for the
		// next VI. Players resize at different times, so the same rule applies.
		// The light path draws such a list: it wakes the full mode only for re-runs.
		const bool unseen = s_skipHiddenRendering || (dwnd().isResizeWindow() && !g_fbLight);
		bool skipHidden = unseen && config.frameBufferEmulation.enable == 0 && !FBSplit_FullRerun();
		// split mode: a hidden list is skipped the same way if it draws only
		// into main buffers, unless the re-run draws them (FBSplit_FullRerun)
		bool splitHidden = s_skipHiddenRendering && !skipHidden && FBSplit_Active() && !FBSplit_FullRerun();
		// RMG-K light path (FrameBufferLight.h): the same walk; a re-run list that uses a buffer goes to the full mode
		u32 lightSegments[16];
		bool lightSkip = false, lightDraws = false;
		if (g_fbLight && skipHidden) {
			bool uses = false;
			memcpy(lightSegments, gSP.segment, sizeof(lightSegments));
			lightSkip = _canSkipDList<true>(lightSegments, &uses, &lightDraws);
			if (uses) {
				FBLight_Wake("rerun");
				skipHidden = false;
				splitHidden = true;
			}
		}
		if (s_skipRendering || skipHidden || splitHidden) {
			u32 segments[16];
			memcpy(segments, gSP.segment, sizeof(segments));
			bool canSkip, skip;
			if (splitHidden) {
				// split mode: the same walk, which also records what the
				// list draws into
				canSkip = FBSplit_WalkHidden(segments, &skip);
			} else if (g_fbLight && skipHidden) {
				memcpy(segments, lightSegments, sizeof(segments));
				canSkip = skip = lightSkip;
			} else {
				canSkip = _canSkipDList<false>(segments);
				skip = canSkip;
			}
			if (skip) {
				if (splitHidden)
					FBSplit_TaskHiddenSkipped();
				else if (g_fbLight)
					FBSplit_LightSkipped(lightDraws);
				if (FBSplit_LogOn())
					FBSplit_LogList(splitHidden ? FBSplitList::HiddenSkipped : FBSplitList::HiddenSkippedOff);
				// keep the segments the list set, for the next one
				memcpy(gSP.segment, segments, sizeof(segments));
				// what gDPFullSync does to the registers
				*REG.MI_INTR |= MI_INTR_DP;
				*REG.DPC_STATUS &= ~(0x020 | 0x040 | 0x008); // pipe busy | cmd busy | start gclk
				CheckInterrupts();
				RSP.busy = false;
				if (s_skipRendering)
					++s_skippedDLists;
				return;
			}
			if (s_skipRendering)
				++s_renderedDLists;
		}
		// the re-runs of this frame compare with what its lists do now
		const bool walked = splitHidden || FBSplit_Recording();
		if (!splitHidden && FBSplit_Recording()) {
			u32 segments[16];
			memcpy(segments, gSP.segment, sizeof(segments));
			bool skip;
			FBSplit_WalkHidden(segments, &skip);
		}
		if (splitHidden)
			FBSplit_BeginHiddenRun();
		FBSplit_BeginList(walked);
		FBLight_HiddenRun(s_skipHiddenRendering && !FBSplit_FullRerun());
		if (FBSplit_LogOn())
			FBSplit_LogList(splitHidden ? FBSplitList::HiddenRun :
				(s_skipHiddenRendering ? FBSplitList::HiddenFull : FBSplitList::Shown));
	}

	FBLoadMap_BeginList();
	switch (GBI.getMicrocodeType()) {
	case Turbo3D:
		RunTurbo3D();
		break;
	case T3DUX:
		RunT3DUX();
		break;
	case F5Rogue:
	case F5Indi_Naboo:
		_ProcessDListFactor5();
		break;
	default:
		_ProcessDList();
		break;
	}
	FBLoadMap_EndList();
	FBSplit_EndList();
	FBLight_HiddenRun(false);
	FBSplit_NoteListDrawn();
	FBDrawn_Leave(frameBufferList().getCurrent());

	if (RSP.infloop && REG.SP_STATUS) {
		s_waitPC = GBI.getMicrocodeType() != ZSortBOSS && RSP.PC[RSP.PCi] + 8 <= RDRAMSize ? RSP.PC[RSP.PCi] : 0;
		if (s_waitPC != 0)
			memcpy(s_waitCmd, RDRAM + s_waitPC, sizeof(s_waitCmd));
		_listWaits();
		return;
	}

	if (config.frameBufferEmulation.copyDepthToRDRAM != Config::cdDisable) {
		if ((config.generalEmulation.hacks & hack_rectDepthBufferCopyCBFD) != 0) {
			; // do nothing
		} else if ((config.generalEmulation.hacks & hack_rectDepthBufferCopyPD) != 0) {
			if (rectDepthBufferCopyFrame == dwnd().getBuffersSwapCount())
				FrameBuffer_CopyDepthBuffer(gDP.colorImage.address);
		} else if (!FBInfo::fbInfo.isSupported())
			FrameBuffer_CopyDepthBuffer(gDP.colorImage.address);
	}

	RSP.busy = false;
	gDP.changed |= CHANGED_COLORBUFFER;
}

// RMG-K: a display list can wait at a branch to itself until the CPU writes the
// next commands there. The task goes on running, and the next call resumes the
// list where it stopped (RSP.infloop). A savestate knows only that the task is
// running, so without this a rollback resumed the list of a later frame. The
// segments it set are kept as well: they decide where the next commands are read.
// What only changes the picture is left out, and so are values of earlier lists,
// which can differ between players. Without a waiting list the state is
// empty: a new list starts from DMEM.
struct ListState {
	u32 version;
	u32 PC[18], PCi;
	u32 F5DL[10];
	s32 count;
	u32 uc_start, uc_dstart, uc_dsize;
	u32 half_1;
	u32 segmentsSet;
	u32 segment[16];
};
static const u32 listStateVersion = 1;

u32 RSP_ListStateSize()
{
	return RSP.infloop ? static_cast<u32>(sizeof(ListState)) + ZSortBOSS_StateSize() : 0;
}

bool RSP_SaveListState(void * _out, u32 _size)
{
	if (_out == nullptr || _size == 0 || _size != RSP_ListStateSize())
		return false;
	ListState s = {};
	static_assert(sizeof(s.PC) == sizeof(RSP.PC) && sizeof(s.F5DL) == sizeof(RSP.F5DL) &&
		sizeof(s.segment) == sizeof(gSP.segment), "ListState doesn't fit RSPInfo");
	s.version = listStateVersion;
	s.PCi = RSP.PCi;
	const bool boss = GBI.getMicrocodeType() == ZSortBOSS; // its second list is in PC[1]
	for (u32 i = 0; (i <= RSP.PCi || boss) && i < sizeof(s.PC) / sizeof(s.PC[0]); ++i)
		s.PC[i] = RSP.PC[i];
	for (u32 i = 0; i <= RSP.PCi && i < sizeof(s.F5DL) / sizeof(s.F5DL[0]); ++i)
		s.F5DL[i] = RSP.F5DL[i];
	s.count = RSP.count;
	s.uc_start = RSP.uc_start;
	s.uc_dstart = RSP.uc_dstart;
	s.uc_dsize = RSP.uc_dsize;
	s.half_1 = gDP.half_1;
	s.segmentsSet = RSP.segmentsSet;
	for (u32 i = 0; i < 16; ++i) {
		if ((RSP.segmentsSet & (1u << i)) != 0)
			s.segment[i] = gSP.segment[i];
	}
	memcpy(_out, &s, sizeof(s));
	ZSortBOSS_SaveState(static_cast<u8*>(_out) + sizeof(s));
	return true;
}

// Called with the state's RDRAM in place. Changes nothing when it returns false.
bool RSP_LoadListState(const void * _in, u32 _size)
{
	if (_size == 0) {
		RSP.infloop = false;
		return true;
	}
	ListState s;
	if (_in == nullptr || _size != sizeof(s) + ZSortBOSS_StateSize())
		return false;
	memcpy(&s, _in, sizeof(s));
	if (s.version != listStateVersion)
		return false;

	// The list goes on from here, and a state can come from another machine.
	if (s.PCi >= sizeof(s.PC) / sizeof(s.PC[0]) || (s.count != -1 && s.PCi == 0))
		return false;
	for (u32 i = 0; i <= s.PCi; ++i) {
		if (s.PC[i] > RDRAMSize)
			return false;
	}
	// A new list loads its own microcode, this one needs the one it had.
	if (s.uc_start != RSP.uc_start || s.uc_dstart != RSP.uc_dstart || s.uc_dsize != RSP.uc_dsize) {
		if (s.uc_dsize > 0xFFFF || (s.uc_start & 0x1FFFFFFF) + 4096 > RDRAMSize ||
			(s.uc_dstart & 0x1FFFFFFF) + s.uc_dsize > RDRAMSize)
			return false;
		GBI.loadMicrocode(s.uc_start, s.uc_dstart, static_cast<u16>(s.uc_dsize));
		RSP.uc_start = s.uc_start;
		RSP.uc_dstart = s.uc_dstart;
		RSP.uc_dsize = s.uc_dsize;
	}

	memcpy(RSP.PC, s.PC, sizeof(s.PC));
	RSP.PCi = s.PCi;
	memcpy(RSP.F5DL, s.F5DL, sizeof(s.F5DL));
	RSP.count = s.count;
	RSP.busy = true;
	RSP.halt = true;
	RSP.infloop = true;
	gDP.half_1 = s.half_1;
	RSP.segmentsSet = s.segmentsSet;
	for (u32 i = 0; i < 16; ++i) {
		if ((s.segmentsSet & (1u << i)) != 0)
			gSP.segment[i] = s.segment[i];
	}
	ZSortBOSS_LoadState(static_cast<const u8*>(_in) + sizeof(s));
	return true;
}

static
void RSP_SetDefaultState()
{
	memset(&gSP, 0, sizeof(gSPInfo));

	gSPTexture(1.0f, 1.0f, 0, 0, TRUE);
	gDP.loadTile = &gDP.tiles[7];
	gSP.textureTile[0] = &gDP.tiles[0];
	gSP.textureTile[1] = &gDP.tiles[1];
	gSP.lookat.xyz[0][Y] = gSP.lookat.xyz[1][X] = 1.0f;
	gSP.lookatEnable = true;

	gSP.objRendermode = 0;

	for (int i = 0; i < 4; i++)
	for (int j = 0; j < 4; j++)
		gSP.matrix.modelView[0][i][j] = 0.0f;

	gSP.matrix.modelView[0][0][0] = 1.0f;
	gSP.matrix.modelView[0][1][1] = 1.0f;
	gSP.matrix.modelView[0][2][2] = 1.0f;
	gSP.matrix.modelView[0][3][3] = 1.0f;

	gSP.clipRatio = 1U;

	gDP.otherMode._u64 = 0U;
	gDP.otherMode.bi_lerp0 = gDP.otherMode.bi_lerp1 = 1;
}

u32 DepthClearColor = 0xfffcfffc;

static
void setDepthClearColor()
{
	if (strstr(RSP.romname, (const char *)"Elmo's") != nullptr)
		DepthClearColor = 0xFFFFFFFF;
	else if (strstr(RSP.romname, (const char *)"Taz Express") != nullptr)
		DepthClearColor = 0xFFBCFFBC;
	else if (strstr(RSP.romname, (const char *)"NFL QBC 2000") != nullptr || strstr(RSP.romname, (const char *)"NFL Quarterback Club") != nullptr || strstr(RSP.romname, (const char *)"Jeremy McGrath Super") != nullptr)
		DepthClearColor = 0xFFFDFFFC;
	else
		DepthClearColor = 0xFFFCFFFC;
}

void RSP_Init()
{
	if (RDRAMSize == 0) {
#ifdef OS_WINDOWS
		// Calculate RDRAM size by intentionally causing an access violation
		u32 test;
		try
		{
			test = RDRAM[0x007FFFFF] + 1;
		}
		catch (...)
		{
			test = 0;
		}
		if (test > 0)
			RDRAMSize = 0x7FFFFF;
		else
			RDRAMSize = 0x3FFFFF;
#else // OS_WINDOWS
		RDRAMSize = 1024 * 1024 * 8 - 1;
#endif // OS_WINDOWS
	}

	RSP.uc_start = RSP.uc_dstart = RSP.uc_dsize = 0;
	RSP.LLE = false;
	RSP.infloop = false;

	// get the name of the ROM
	char romname[21];
	for (int i = 0; i < 20; ++i)
		romname[i] = HEADER[(32 + i) ^ 3];
	romname[20] = 0;

	// remove all trailing spaces
	while (romname[strlen(romname) - 1] == ' ')
		romname[strlen(romname) - 1] = 0;

	if (strcmp(RSP.romname, romname) != 0)
		TFH.shutdown();

	strncpy(RSP.romname, romname, 21);
	setDepthClearColor();
	config.generalEmulation.hacks = 0;
	if (strstr(RSP.romname, (const char *)"OgreBattle64") != nullptr)
		config.generalEmulation.hacks |= hack_Ogre64;
	else if (strstr(RSP.romname, (const char *)"F1 POLE POSITION 64") != nullptr)
		config.generalEmulation.hacks |= hack_noDepthFrameBuffers;
	else if (strstr(RSP.romname, (const char *)"ROADSTERS TROPHY") != nullptr)
		config.generalEmulation.hacks |= hack_noDepthFrameBuffers;
	else if (strstr(RSP.romname, (const char *)"VIGILANTE 8") != nullptr)
		config.generalEmulation.hacks |= hack_noDepthFrameBuffers;
	else if (strstr(RSP.romname, (const char *)"CONKER BFD") != nullptr)
		config.generalEmulation.hacks |= hack_blurPauseScreen | hack_rectDepthBufferCopyCBFD | hack_fbTextureOffset;
	else if (strstr(RSP.romname, (const char *)"MICKEY USA") != nullptr)
		config.generalEmulation.hacks |= hack_blurPauseScreen;
	else if (strstr(RSP.romname, (const char *)"GOLDENEYE") != nullptr)
		config.generalEmulation.hacks |= hack_clearAloneDepthBuffer;
	else if (strstr(RSP.romname, (const char *)"STARCRAFT 64") != nullptr)
		config.generalEmulation.hacks |= hack_StarCraftBackgrounds;
	else if (strstr(RSP.romname, (const char *)"THE LEGEND OF ZELDA") != nullptr ||
			 strstr(RSP.romname, (const char *)"ZELDA MASTER QUEST") != nullptr)
		config.generalEmulation.hacks |= hack_subscreen | hack_ZeldaMonochrome;
	else if (strstr(RSP.romname, (const char *)"DOUBUTSUNOMORI") != nullptr ||
			 strstr(RSP.romname, (const char *)"ANIMAL FOREST") != nullptr)
		config.generalEmulation.hacks |= hack_subscreen;
	else if (strstr(RSP.romname, (const char *)"Lode Runner 3D") != nullptr)
		config.generalEmulation.hacks |= hack_LodeRunner;
	else if (strstr(RSP.romname, (const char *)"Blast") != nullptr)
		config.generalEmulation.hacks |= hack_blastCorps;
	else if (strstr(RSP.romname, (const char *)"MASK") != nullptr) // Zelda MM
		config.generalEmulation.hacks |= hack_ZeldaMonochrome | hack_ZeldaMM;
	else if (strstr(RSP.romname, (const char *)"Perfect Dark") != nullptr ||
			 strstr(RSP.romname, (const char *)"PERFECT DARK") != nullptr)
		config.generalEmulation.hacks |= hack_rectDepthBufferCopyPD | hack_clearAloneDepthBuffer;
	else if (strstr(RSP.romname, (const char *)"Jeremy McGrath Super") != nullptr)
		config.generalEmulation.hacks |= hack_ModifyVertexXyInShader;
	else if (strstr(RSP.romname, (const char *)"RAT ATTACK") != nullptr)
		config.generalEmulation.hacks |= hack_ModifyVertexXyInShader;
	else if (strstr(RSP.romname, (const char *)"Quake") != nullptr)
		config.generalEmulation.hacks |= hack_doNotResetOtherModeH|hack_doNotResetOtherModeL;
	else if (strstr(RSP.romname, (const char *)"QUAKE II") != nullptr ||
			 strstr(RSP.romname, (const char *)"GAUNTLET LEGENDS") != nullptr)
		config.generalEmulation.hacks |= hack_doNotResetOtherModeH;
	else if (strstr(RSP.romname, (const char *)"quarterback_club_98") != nullptr)
		config.generalEmulation.hacks |= hack_LoadDepthTextures;
	else if (strstr(RSP.romname, (const char *)"WIN BACK") != nullptr ||
		strstr(RSP.romname, (const char *)"OPERATION WINBACK") != nullptr)
		config.generalEmulation.hacks |= hack_WinBack;
	else if (strstr(RSP.romname, (const char *)"POKEMON SNAP") != nullptr)
		config.generalEmulation.hacks |= hack_Snap;
	else if (strstr(RSP.romname, (const char *)"MARIOKART64") != nullptr)
		config.generalEmulation.hacks |= hack_MK64;
	else if (strstr(RSP.romname, (const char *)"Resident Evil II") ||
			 strstr(RSP.romname, (const char *)"BioHazard II"))
		config.generalEmulation.hacks |= hack_RE2 | hack_ModifyVertexXyInShader | hack_LoadDepthTextures;
	else if (strstr(RSP.romname, (const char *)"THPS") != nullptr)
		config.generalEmulation.hacks |= hack_TonyHawk;
	else if (strstr(RSP.romname, (const char *)"NITRO64") != nullptr)
		config.generalEmulation.hacks |= hack_WCWNitro;
	else if (strstr(RSP.romname, (const char *)"MarioTennis") != nullptr)
		config.generalEmulation.hacks |= hack_fbTextureOffset;
	else if (strstr(RSP.romname, (const char *)"Extreme G 2") != nullptr ||
		strstr(RSP.romname, (const char *)"\xb4\xb8\xbd\xc4\xd8\xb0\xd1\x47\x32") != nullptr)
		config.generalEmulation.hacks |= hack_noDepthFrameBuffers;
	else if (strstr(RSP.romname, (const char *)"PAPER MARIO") ||
		strstr(RSP.romname, (const char *)"MARIO STORY"))
		config.generalEmulation.hacks |= hack_paper_mario_subscreen;
	// RMG-K: FrameBufferTransitions.cpp reads the RAM of Super Smash Bros. (U) and
	// of Smash Remix, which is built on it (PAL builds too). Other regions differ.
	// Remix Extra's 0.5.0 and 0.6.0 releases are named "REMIX EXTRA".
	else if (strstr(RSP.romname, (const char *)"SMASH REMIX") != nullptr ||
		strstr(RSP.romname, (const char *)"REMIX EXTRA") != nullptr ||
		(strstr(RSP.romname, (const char *)"SMASH BROTHERS") != nullptr && HEADER[0x3E ^ 3] == 'E'))
		config.generalEmulation.hacks |= hack_SmashTransitions;
	// RMG-K: the Japanese release: CameraSmooth.cpp has its addresses, the
	// transitions above do not.
	else if (strstr(RSP.romname, (const char *)"SMASH BROTHERS") != nullptr && HEADER[0x3E ^ 3] == 'J')
		config.generalEmulation.hacks |= hack_SmashCameraJP;

	api().FindPluginPath(RSP.pluginpath);

	RSP_SetDefaultState();
}
