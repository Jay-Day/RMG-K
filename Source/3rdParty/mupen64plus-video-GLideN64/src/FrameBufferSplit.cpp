// RMG-K: split frame buffer mode, see FrameBufferSplit.h.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "FrameBufferSplit.h"
#include "FBByteCmp.h"
#include "Config.h"
#include "N64.h"
#include "GBI.h"
#include "gDP.h"
#include "gSP.h"
#include "RSP.h"
#include "FrameBuffer.h"
#include "VI.h"
#include "BufferCopy/RDRAMtoColorBuffer.h"
#include <algorithm>
#include "uCodes/F3D.h"
#include "uCodes/F3DEX.h"
#include "uCodes/F3DEX2.h"
#include "uCodes/S2DEX.h"

// draw handlers without a header declaration
void RDP_Unknown(u32 w0, u32 w1);
void RDP_TexRect(u32 w0, u32 w1);
void F3DEX_Quad(u32 w0, u32 w1);
void RDP_FillRect(u32 w0, u32 w1);
void RDP_TexRectFlip(u32 w0, u32 w1);
void RDP_TriFill(u32 w0, u32 w1);
void RDP_TriShade(u32 w0, u32 w1);
void RDP_TriTxtr(u32 w0, u32 w1);
void RDP_TriShadeTxtr(u32 w0, u32 w1);
void RDP_TriFillZ(u32 w0, u32 w1);
void RDP_TriShadeZ(u32 w0, u32 w1);
void RDP_TriTxtrZ(u32 w0, u32 w1);
void RDP_TriShadeTxtrZ(u32 w0, u32 w1);
void L3D_Tri1(u32 w0, u32 w1);
void L3D_Line3D(u32 w0, u32 w1);
void L3DEX_Tri1(u32 w0, u32 w1);
void L3DEX_Tri2(u32 w0, u32 w1);
void L3DEX_Line3D(u32 w0, u32 w1);
void L3DEX2_Tri1(u32 w0, u32 w1);
void L3DEX2_Tri2(u32 w0, u32 w1);
void L3DEX2_Line3D(u32 w0, u32 w1);
void F3DZEX2_Branch_W(u32 w0, u32 w1);

bool g_fbSplitDrop = false;
const unsigned char* g_fbLockArmed = nullptr;
const unsigned char* g_fbLockShadow = nullptr;
u32 g_fbLockPages = 0;

namespace {

bool s_enabled = false;
bool s_lock = false;		// lockstep (RMGK_FBLOCK=1)
char s_earlyWhy = '-';	// log: what the last screen update decided
bool s_forced = false;		// FrameBufferTransitions has the user's settings in place
FILE * s_log = nullptr;
u32 s_logLines = 0;

struct UserFb {
	u32 enable = 0;
	u32 copyToRDRAM = 0;
	u32 copyAuxToRDRAM = 0;
	u32 copyFromRDRAM = 0;
	u32 copyDepthToRDRAM = 0;
	u32 fbInfoDisabled = 1;
	u32 multisampling = 0;
	u32 enableForTransitions = 0;
	u32 N64DepthCompare = 0;
} s_user;

u32 s_frame = 0;		// frames finished, hidden ones included
u32 s_vi = 0;			// screen updates
bool s_inHidden = false;
// screen updates of shown frames only (a rollback's re-run frames are not counted), so
// the lock images' frame rules run alike on every PC whatever it rolls back
u32 s_shownVi = 0;
bool s_hiddenRun = false;
// colour images drawn into since the last full sync (early presentation)
const u32 kDrawn = 8;
u32 s_drawn[kDrawn] = {};
u32 s_numDrawn = 0;
u32 s_lastListFrame = 0, s_lastListVi = 0;

// width: VI_WIDTH when last seen; shown: FBSplit_ShownVi then
struct Origin { u32 address; u32 frame; u32 width; u32 shown; };
const u32 kOrigins = 8;
Origin s_origins[kOrigins] = {};
u32 s_lastOrigin = 0;			// at the last screen update
bool s_originSwitched = false;	// it was another one before
const u32 kMainAgeFrames = 120;	// for main buffers in shown screen updates: a rollback's re-runs do not age them

void _readSwitch()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	const char * v = std::getenv("RMGK_FBSPLIT");
	s_enabled = v != nullptr && v[0] == '1';
	// lockstep (RMGK_FBLOCK=1) uses the lock plugin side: main buffers, the
	// core's view of the watched pages, copies drawn from the picture
	const char * l = std::getenv("RMGK_FBLOCK");
	s_lock = s_enabled && l != nullptr && l[0] == '1';
	const char * path = std::getenv("RMGK_FBSPLIT_LOG");
	if (path != nullptr && path[0] != '\0') {
		s_log = std::fopen(path, "w");
		if (s_log != nullptr) {
			std::setvbuf(s_log, nullptr, _IOFBF, 1 << 20);
			std::fprintf(s_log, "# fbsplit log, split=%d\n", s_enabled ? 1 : 0);
		}
	}
}

void _putSplitValues(Config & _c)
{
	_c.frameBufferEmulation.enable = 1;
	_c.frameBufferEmulation.copyToRDRAM = Config::ctDisable;
	_c.frameBufferEmulation.copyAuxToRDRAM = 0;
	_c.frameBufferEmulation.copyFromRDRAM = 0;
	_c.frameBufferEmulation.copyDepthToRDRAM = Config::cdDisable;
	_c.frameBufferEmulation.fbInfoDisabled = 1;
}

void _logLine()
{
	if (++s_logLines % 256 == 0)
		std::fflush(s_log);
}

// ---- display list scan ----

enum Kind { kTri = 0, kTexRect, kFill, kBgSprite, kOther, kKinds };

struct Target {
	u32 address, width, size, format;
	bool main, isZ, implicit;
	u32 n[kKinds];
	u32 fillsNonClear;
};

struct TexUse { u32 address; bool main; bool inList; };

const u32 kMaxTargets = 32;
const u32 kMaxTex = 16;

struct Scan {
	bool unknown;
	const char * why;
	u32 numTargets;
	Target t[kMaxTargets];
	u32 numTex;
	u32 texMain, texOff;
	TexUse tex[kMaxTex];
	// early presentation: the main buffers and other whole pictures the list's full syncs finish (drawn into since
	// the previous one), as FBSplit_NoteFullSync counts a shown list's
	u32 numSyncs;
	struct Sync { u32 address; bool main; } syncs[kMaxTargets];
} s_scan;
bool s_scanFresh = false;
u32 s_walkSteps = 0, s_walkBranchSteps = 0;	// log: commands of the last hidden walk

// a colour image as wide as the screen's lines that the screen can show
bool _screenSized(u32 _width, u32 _size)
{
	return _size >= G_IM_SIZ_16b && _width == _SHIFTR(*REG.VI_WIDTH, 0, 12);
}

int _kindOf(GBIFunc _f)
{
	if (_f == F3D_Tri1 || _f == F3D_Quad || _f == F3DEX_Tri1 || _f == F3DEX_Tri2 || _f == F3DEX_Quad ||
		_f == F3DEX2_Tri1 || _f == F3DEX2_Quad || _f == F3DEX2_Line3D ||
		_f == L3D_Tri1 || _f == L3D_Line3D || _f == L3DEX_Tri1 || _f == L3DEX_Tri2 || _f == L3DEX_Line3D ||
		_f == L3DEX2_Tri1 || _f == L3DEX2_Tri2 || _f == L3DEX2_Line3D ||
		_f == RDP_TriFill || _f == RDP_TriShade || _f == RDP_TriTxtr || _f == RDP_TriShadeTxtr ||
		_f == RDP_TriFillZ || _f == RDP_TriShadeZ || _f == RDP_TriTxtrZ || _f == RDP_TriShadeTxtrZ)
		return kTri;
	if (_f == RDP_TexRect || _f == RDP_TexRectFlip)
		return kTexRect;
	if (_f == RDP_FillRect)
		return kFill;
	if (_f == S2DEX_BG_1Cyc || _f == S2DEX_BG_Copy || _f == S2DEX_Obj_Rectangle || _f == S2DEX_Obj_Sprite ||
		_f == S2DEX_Obj_Rectangle_R || _f == S2DEX_Obj_LdTx_Sprite || _f == S2DEX_Obj_LdTx_Rect ||
		_f == S2DEX_Obj_LdTx_Rect_R || _f == F3D_Sprite2D_Base)
		return kBgSprite;
	if (_f == RDP_Unknown)
		return kOther;
	return -1;
}

void _addTarget(Scan & _s, u32 _address, u32 _width, u32 _size, u32 _format, u32 _zimg, bool _implicit)
{
	if (_s.numTargets >= kMaxTargets) {
		_s.unknown = true;
		_s.why = "targets";
		return;
	}
	Target & t = _s.t[_s.numTargets++];
	memset(&t, 0, sizeof(t));
	t.address = _address;
	t.width = _width;
	t.size = _size;
	t.format = _format;
	t.main = FBSplit_IsMain(_address, _width, _size);
	t.isZ = _address == _zimg;
	t.implicit = _implicit;
}

void _noteTexLoad(Scan & _s, u32 _timg)
{
	// a colour image of this list, or a buffer the plugin has
	bool inList = false, main = false, found = false;
	for (u32 i = 0; i < _s.numTargets; ++i) {
		const Target & t = _s.t[i];
		const u32 bytes = (t.width << t.size >> 1) * 240;
		if (_timg >= t.address && _timg < t.address + bytes) {
			found = inList = true;
			main = t.main;
		}
	}
	if (!found) {
		const FrameBuffer * pBuffer = frameBufferList().findBuffer(_timg);
		if (pBuffer != nullptr) {
			found = true;
			main = FBSplit_IsMain(pBuffer->m_startAddress, pBuffer->m_width, pBuffer->m_size);
		}
	}
	if (!found)
		return;
	if (main)
		++_s.texMain;
	else
		++_s.texOff;
	for (u32 i = 0; i < _s.numTex; ++i)
		if (_s.tex[i].address == _timg)
			return;
	if (_s.numTex < kMaxTex)
		_s.tex[_s.numTex++] = { _timg, main, inList };
}

// The walk of _canSkipDList (RSP.cpp), recording colour images and draws.
// Branches are followed as calls, so both outcomes are scanned.
void _scanDList(Scan & _s)
{
	_s.unknown = false;
	_s.why = "";
	_s.numTargets = 0;
	_s.numTex = 0;
	_s.texMain = _s.texOff = 0;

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
		_s.unknown = true;
		_s.why = "ucode";
		return;
	}

	u32 segments[16];
	memcpy(segments, gSP.segment, sizeof(segments));
	auto segAddr = [&segments](u32 _w1) -> u32 {
		return (segments[(_w1 >> 24) & 0x0F] + (_w1 & RDRAMSize)) & RDRAMSize;
	};

	u32 zimg = gDP.depthImageAddress;
	u32 fill = gDP.fillColor.color;
	u32 timg = gDP.textureImage.address;
	u32 half1 = gDP.half_1;
	_addTarget(_s, gDP.colorImage.address, gDP.colorImage.width, gDP.colorImage.size, gDP.colorImage.format, zimg, true);
	u32 cur = 0;

	u32 pc[sizeof(RSP.PC) / sizeof(RSP.PC[0])];
	const u32 stackSize = std::min<u32>(GBI.PCStackSize, sizeof(pc) / sizeof(pc[0]));
	u32 depth = 0;
	pc[0] = RSP.PC[0];
	for (u32 i = 0; ; ++i) {
		if (i >= 0x40000) {
			_s.unknown = true;
			_s.why = "long";
			return;
		}
		if ((pc[depth] + 8) > RDRAMSize) {
			_s.unknown = true;
			_s.why = "pc";
			return;
		}
		const u32 w0 = *(u32*)&RDRAM[pc[depth]];
		const u32 w1 = *(u32*)&RDRAM[pc[depth] + 4];
		const u32 cmd = _SHIFTR(w0, 24, 8);
		const GBIFunc f = GBI.cmd[cmd];
		pc[depth] += 8;

		if (cmd == G_ENDDL) {
			if (depth == 0)
				return;
			--depth;
			continue;
		}
		if (cmd == G_DL) {
			const u32 address = segAddr(w1);
			if ((address + 8) <= RDRAMSize) {
				if (_SHIFTR(w0, 16, 8) == G_DL_PUSH) {
					if (depth < stackSize - 1)
						pc[++depth] = address;
				} else if (_SHIFTR(w0, 16, 8) == G_DL_NOPUSH) {
					if (address == pc[depth] - 8) {
						_s.unknown = true;
						_s.why = "loop";
						return;
					}
					pc[depth] = address;
				}
			}
			continue;
		}
		if (cmd == G_MOVEWORD) {
			if (f3dex2 && _SHIFTR(w0, 16, 8) == G_MW_SEGMENT)
				segments[_SHIFTR(w0, 2, 4)] = w1 & 0x00FFFFFF;
			else if (!f3dex2 && _SHIFTR(w0, 0, 8) == G_MW_SEGMENT)
				segments[_SHIFTR(w0, 10, 4)] = w1 & 0x00FFFFFF;
			continue;
		}
		if (cmd == G_LOAD_UCODE || cmd == G_SELECT_DL) {
			_s.unknown = true;
			_s.why = "ucode-load";
			return;
		}
		if (f == F3DEX_Branch_Z || f == F3DZEX2_Branch_W) {
			const u32 address = segAddr(half1);
			if ((address + 8) <= RDRAMSize) {
				if (depth >= stackSize - 1) {
					_s.unknown = true;
					_s.why = "branch-depth";
					return;
				}
				pc[++depth] = address;
			}
			continue;
		}
		if (cmd == G_RDPHALF_1) {
			half1 = w1;
			continue;
		}
		switch (cmd) {
		case G_SETCIMG:
			_addTarget(_s, segAddr(w1), _SHIFTR(w0, 0, 12) + 1, _SHIFTR(w0, 19, 2), _SHIFTR(w0, 21, 3), zimg, false);
			if (_s.unknown)
				return;
			cur = _s.numTargets - 1;
			continue;
		case G_SETZIMG:
			zimg = segAddr(w1);
			continue;
		case G_SETFILLCOLOR:
			fill = w1;
			continue;
		case G_SETTIMG:
			timg = segAddr(w1);
			continue;
		case G_LOADBLOCK:
		case G_LOADTILE:
			_noteTexLoad(_s, timg);
			continue;
		}
		const int kind = _kindOf(f);
		if (kind >= 0) {
			++_s.t[cur].n[kind];
			if (kind == kFill && fill != DepthClearColor)
				++_s.t[cur].fillsNonClear;
		}
	}
}

bool _draws(const Target & _t)
{
	return (_t.n[kTri] | _t.n[kTexRect] | _t.n[kFill] | _t.n[kBgSprite]) != 0;
}

// A depth clear: fill rectangles with the depth clear colour into the depth image.
bool _depthClearOnly(const Target & _t)
{
	return _t.isZ && _t.n[kTri] == 0 && _t.n[kTexRect] == 0 && _t.n[kBgSprite] == 0 && _t.fillsNonClear == 0;
}

const char * _whatText(FBSplitList _what)
{
	switch (_what) {
	case FBSplitList::Shown: return "draw";
	case FBSplitList::HiddenSkippedOff: return "skip-off";
	case FBSplitList::HiddenSkipped: return "skip";
	case FBSplitList::HiddenRun: return "run";
	case FBSplitList::HiddenFull: return "full";
	}
	return "?";
}

} // namespace

bool FBSplit_Enabled()
{
	_readSwitch();
	return s_enabled;
}

bool FBSplit_Active()
{
	return s_enabled && !s_forced;
}

bool FBSplit_LogOn()
{
	_readSwitch();
	return s_log != nullptr;
}

void FBSplit_ApplyConfig(Config & _config)
{
	if (!FBSplit_Enabled())
		return;
	s_user.enable = _config.frameBufferEmulation.enable;
	s_user.copyToRDRAM = _config.frameBufferEmulation.copyToRDRAM;
	s_user.copyAuxToRDRAM = _config.frameBufferEmulation.copyAuxToRDRAM;
	s_user.copyFromRDRAM = _config.frameBufferEmulation.copyFromRDRAM;
	s_user.copyDepthToRDRAM = _config.frameBufferEmulation.copyDepthToRDRAM;
	s_user.fbInfoDisabled = _config.frameBufferEmulation.fbInfoDisabled;
	s_user.multisampling = _config.video.multisampling;
	s_user.enableForTransitions = _config.frameBufferEmulation.enableForTransitions;
	s_user.N64DepthCompare = _config.frameBufferEmulation.N64DepthCompare;
	// settings loaded again: FrameBufferTransitions drops its forced state too
	s_forced = false;
	_putSplitValues(_config);
}

bool FBSplit_Lock()
{
	_readSwitch();
	return s_lock;
}

bool FBSplit_TransitionsCanForce()
{
	// lockstep gives the plugin the game's copy of the picture instead, but
	// only while a rollback session runs it (the frontend hands over its view
	// then); without one, as in offline play, the hack works as in split mode
	if (s_lock && g_fbLockArmed != nullptr)
		return false;
	return s_user.enable == 0 &&
		s_user.enableForTransitions != 0 &&
		(s_user.N64DepthCompare == Config::dcDisable || s_user.multisampling == 0);
}

void FBSplit_SetTransitionsForced(bool _on)
{
	if (_on) {
		// exactly what the transitions hack runs with frame buffer emulation off
		config.frameBufferEmulation.enable = 1;
		config.frameBufferEmulation.copyToRDRAM = Config::ctSync;
		config.frameBufferEmulation.copyAuxToRDRAM = s_user.copyAuxToRDRAM;
		config.frameBufferEmulation.copyFromRDRAM = s_user.copyFromRDRAM;
		config.frameBufferEmulation.copyDepthToRDRAM = s_user.copyDepthToRDRAM;
		config.frameBufferEmulation.fbInfoDisabled = s_user.fbInfoDisabled;
	} else {
		_putSplitValues(config);
	}
	s_forced = _on;
	if (s_log != nullptr) {
		std::fprintf(s_log, "T fr=%u vi=%u forced=%d\n", s_frame, s_vi, _on ? 1 : 0);
		_logLine();
	}
}

static void _taskHiddenFrame(bool _start);

void FBSplit_HiddenFrame(bool _start)
{
	if (_start) {
		if (!s_inHidden)
			_taskHiddenFrame(true);
		s_inHidden = true;
	} else if (s_inHidden) {
		_taskHiddenFrame(false);
		s_inHidden = false;
		++s_frame;
	}
}

bool FBSplit_Hidden()
{
	return s_inHidden;
}

u32 FBSplit_Frame()
{
	return s_frame;
}

u32 FBSplit_Vi()
{
	return s_vi;
}

void FBSplit_NoteOrigin(u32 _origin)
{
	FBSplit_NewCall();	// every screen update starts here (VI.cpp)
	_origin &= 0x00FFFFFF;
	s_originSwitched = _origin != s_lastOrigin;
	s_lastOrigin = _origin;
	if (_origin == 0)
		return;
	u32 oldest = 0;
	for (u32 i = 0; i < kOrigins; ++i) {
		if (s_origins[i].address == _origin) {
			s_origins[i].frame = s_frame;
			s_origins[i].shown = s_shownVi;
			s_origins[i].width = _SHIFTR(*REG.VI_WIDTH, 0, 12);
			return;
		}
	}
	// a free slot, else the one seen longest ago
	for (u32 i = 0; i < kOrigins; ++i) {
		if (s_origins[i].address == 0) {
			oldest = i;
			break;
		}
		if (s_origins[i].frame < s_origins[oldest].frame)
			oldest = i;
	}
	s_origins[oldest].address = _origin;
	s_origins[oldest].frame = s_frame;
	s_origins[oldest].shown = s_shownVi;
	s_origins[oldest].width = _SHIFTR(*REG.VI_WIDTH, 0, 12);
}

bool FBSplit_IsMain(u32 _address, u32 _width, u32 _size)
{
	const u32 stride = _width << _size >> 1;
	if (stride == 0)
		return false;
	for (u32 i = 0; i < kOrigins; ++i) {
		const Origin & o = s_origins[i];
		if (o.address == 0 || o.shown + kMainAgeFrames < s_shownVi)
			continue;
		// a target at most half the screen's width is not the screen, even at its
		// start address (Ocarina draws its 64-wide Link preview there)
		if (o.width != 0 && _width * 2 <= o.width)
			continue;
		if (o.address >= _address && o.address - _address < 16 * stride)
			return true;
	}
	return false;
}

namespace {

// The walk's view of each command of the loaded microcode, rebuilt when the
// command table or the microcode's command numbers change: one action per
// command. Control commands (_canSkipDList's, in its order of tests) take
// precedence over what the record does with a command (s_rec).
enum : u8 { rNone = 0, rTri, rTexRect, rFill, rBgSprite, rOther, rBranch,
	rSetCImg, rSetZImg, rSetFill, rSetTImg, rLoad, rHalf1,
	cEndDL, cDL, cMoveWord, cUcode, cTopStop };
static_assert(rTri == kTri + 1 && rTexRect == kTexRect + 1 && rFill == kFill + 1 &&
	rBgSprite == kBgSprite + 1 && rOther == kOther + 1, "draw kinds");

struct CmdKey {
	GBIFunc cmd[256];
	u32 dl, enddl, moveword, ucode, selectdl, branchz, branchw, culldl, half1;
};
CmdKey s_cmdKey;
u8 s_act[256] = {};
u8 s_rec[256] = {};
bool s_cmdValid = false;

void _updateCmdTables()
{
	CmdKey key;
	memcpy(key.cmd, GBI.cmd, sizeof(key.cmd));
	key.dl = G_DL; key.enddl = G_ENDDL; key.moveword = G_MOVEWORD; key.ucode = G_LOAD_UCODE;
	key.selectdl = G_SELECT_DL; key.branchz = G_BRANCH_Z; key.branchw = G_BRANCH_W;
	key.culldl = G_CULLDL; key.half1 = G_RDPHALF_1;
	if (s_cmdValid && memcmp(&key, &s_cmdKey, sizeof(key)) == 0)
		return;
	s_cmdKey = key;
	for (u32 i = 0; i < 256; ++i) {
		const GBIFunc f = GBI.cmd[i];
		if (f == F3DEX_Branch_Z || f == F3DZEX2_Branch_W) {
			s_rec[i] = rBranch;
		} else {
			const int kind = _kindOf(f);
			s_rec[i] = kind >= 0 ? static_cast<u8>(kind + 1) : rNone;
		}
	}
	s_rec[G_SETCIMG] = rSetCImg;
	s_rec[G_SETZIMG] = rSetZImg;
	s_rec[G_SETFILLCOLOR] = rSetFill;
	s_rec[G_SETTIMG] = rSetTImg;
	s_rec[G_LOADBLOCK] = rLoad;
	s_rec[G_LOADTILE] = rLoad;
	if (key.half1 < 256 && key.half1 != G_SETCIMG && key.half1 != G_SETZIMG && key.half1 != G_SETFILLCOLOR &&
		key.half1 != G_SETTIMG && key.half1 != G_LOADBLOCK && key.half1 != G_LOADTILE)
		s_rec[key.half1] = rHalf1;
	memcpy(s_act, s_rec, sizeof(s_act));
	// lowest precedence first
	auto ctl = [](u32 _cmd, u8 _what) { if (_cmd < 256) s_act[_cmd] = _what; };
	ctl(key.culldl, cTopStop);
	ctl(key.branchw, cTopStop);
	ctl(key.branchz, cTopStop);
	ctl(key.selectdl, cUcode);
	ctl(key.ucode, cUcode);
	ctl(key.moveword, cMoveWord);
	ctl(key.dl, cDL);
	ctl(key.enddl, cEndDL);
	s_cmdValid = true;
}

// Buffers read as textures lately (FBSplit_NoteTexRead).
struct TexRead { u32 address; u32 frame; };
const u32 kTexReads = 16;
TexRead s_texReads[kTexReads] = {};
u32 s_zSkipFrame = 0;		// last hidden frame a list drawing into the depth image was skipped, +1
u32 s_staleZReads = 0;		// texture reads of the depth image soon after such a skip

bool _texReadRecently(u32 _address)
{
	for (u32 i = 0; i < kTexReads; ++i) {
		const TexRead & r = s_texReads[i];
		if (r.address == _address && r.frame != 0 && r.frame + kMainAgeFrames >= s_frame + 1)
			return true;
	}
	return false;
}

bool _splitCanSkip(const Scan & _s)
{
	if (_s.unknown)
		return false;
	bool drawsZ = false;
	for (u32 i = 0; i < _s.numTargets; ++i) {
		const Target & t = _s.t[i];
		if (!_draws(t) || t.main || _depthClearOnly(t))
			continue;
		// the depth image drawn as a colour image: on a hidden frame only the
		// dropped draws into main buffers would see it, unless it is read as a
		// texture
		if (t.isZ && !_texReadRecently(t.address)) {
			drawsZ = true;
			continue;
		}
		return false;
	}
	if (drawsZ)
		s_zSkipFrame = s_frame + 1;
	return true;
}

} // namespace

// The walk of _canSkipDList, step for step (its result and its _segments are reproduced exactly),
// recording colour images and draws. A branch inside a call, which _canSkipDList steps over, is also
// followed as a call for the record only, so both outcomes are recorded. Anything the record can't
// follow makes it unknown (no split skip); the _canSkipDList part carries on.
bool FBSplit_WalkHidden(u32 * _segments, bool * _splitSkip)
{
	*_splitSkip = false;
	s_scanFresh = false;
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
	_updateCmdTables();

	Scan & s = s_scan;
	s.unknown = false;
	s.why = "";
	s.numTargets = 0;
	s.numTex = 0;
	s.texMain = s.texOff = 0;
	s.numSyncs = 0;
	const bool logTex = s_log != nullptr;
	u32 drewSince[8];		// colour images drawn into since the last full sync
	u32 numDrewSince = 0;

	u32 zimg = gDP.depthImageAddress;
	u32 fill = gDP.fillColor.color;
	u32 timg = gDP.textureImage.address;
	u32 half1 = gDP.half_1;
	_addTarget(s, gDP.colorImage.address, gDP.colorImage.width, gDP.colorImage.size, gDP.colorImage.format, zimg, true);
	Target * pCur = &s.t[0];

	u32 branchSeg[16];
	u32 branchBase = 0;		// first stack level of a followed branch, 0: none
	u32 branchSteps = 0, branchTotal = 0;
	u32 pc[sizeof(RSP.PC) / sizeof(RSP.PC[0])];
	u32 depth = 0;
	pc[0] = RSP.PC[0];
	u32 previous = 0x100;	// the top level's last command
	u32 steps = 0;
	bool canSkip = false;
	bool recOn = !s.unknown;	// the record goes on
	const u32 stackSize = GBI.PCStackSize;
	const u32 branchStackSize = std::min<u32>(GBI.PCStackSize, sizeof(pc) / sizeof(pc[0]));

	// the record gives up; inside a followed branch, the branch is left
	// (a macro: a lambda capturing the walk's state keeps it out of registers)
#define FBS_GIVE_UP(_why) do { \
		if (!s.unknown) { s.unknown = true; s.why = (_why); } \
		recOn = false; \
		if (branchBase != 0) { depth = branchBase - 1; branchBase = 0; } \
	} while (0)
	auto segAddr = [](const u32 * _seg, u32 _w1) -> u32 {
		return (_seg[(_w1 >> 24) & 0x0F] + (_w1 & RDRAMSize)) & RDRAMSize;
	};

	for (;;) {
		const bool inBranch = branchBase != 0;
		if (inBranch) {
			++branchTotal;
			if (++branchSteps > 0x40000) {
				FBS_GIVE_UP("long");
				continue;
			}
		} else {
			if (steps >= 0x40000)
				return false;
			++steps;
		}
		u32 * const seg = inBranch ? branchSeg : _segments;
		if ((pc[depth] + 8) > RDRAMSize) {
			if (!inBranch)
				return false;
			FBS_GIVE_UP("pc");
			continue;
		}
		const u32 w0 = *(u32*)&RDRAM[pc[depth]];
		const u32 w1 = *(u32*)&RDRAM[pc[depth] + 4];
		const u32 cmd = _SHIFTR(w0, 24, 8);
		pc[depth] += 8;

		u8 act = s_act[cmd];
		if (act == rNone) {
			// most commands
			if (cmd == G_RDPFULLSYNC && recOn) {
				bool drew = false;
				for (u32 i = 0; i < numDrewSince && !drew; ++i)
					drew = drewSince[i] == pCur->address;
				if (drew && !pCur->isZ && (pCur->main || _screenSized(pCur->width, pCur->size)) && s.numSyncs < kMaxTargets)
					s.syncs[s.numSyncs++] = { pCur->address, pCur->main };
				numDrewSince = 0;
			}
			if (depth == 0)
				previous = cmd;
			continue;
		}
		if (act >= cEndDL) {
			switch (act) {
			case cEndDL:
				if (depth == 0) {
					canSkip = previous == G_RDPFULLSYNC;
					goto done;
				}
				--depth;
				if (inBranch && depth < branchBase)
					branchBase = 0;
				continue;
			case cDL: {
				const u32 address = segAddr(seg, w1);
				if ((address + 8) <= RDRAMSize) {
					if (_SHIFTR(w0, 16, 8) == G_DL_PUSH) {
						if (depth < stackSize - 1)
							pc[++depth] = address;
					} else if (_SHIFTR(w0, 16, 8) == G_DL_NOPUSH) {
						if (address == pc[depth] - 8) {
							if (!inBranch)
								return false; // a branch to itself: RSP.infloop
							FBS_GIVE_UP("loop");
							continue;
						}
						pc[depth] = address;
					}
				}
				if (depth == 0)
					previous = cmd;
				continue;
			}
			case cMoveWord:
				if (f3dex2 && _SHIFTR(w0, 16, 8) == G_MW_SEGMENT)
					seg[_SHIFTR(w0, 2, 4)] = w1 & 0x00FFFFFF;
				else if (!f3dex2 && _SHIFTR(w0, 0, 8) == G_MW_SEGMENT)
					seg[_SHIFTR(w0, 10, 4)] = w1 & 0x00FFFFFF;
				if (depth == 0)
					previous = cmd;
				continue;
			case cUcode:
				if (!inBranch)
					return false;
				FBS_GIVE_UP("ucode-load");
				continue;
			default:	// cTopStop
				if (depth == 0)
					return false;
				// inside a call: what the record does with it
				act = s_rec[cmd];
				break;
			}
		}

		if (recOn) {
			// the record. No continue here: the command still counts for the
			// top level's last command; a followed branch is at depth 1 or
			// more, so leaving one never reaches the top level.
			if (act == rNone) {
			} else if (act <= rOther) {
				++pCur->n[act - 1];
				if (act - 1 != kOther && numDrewSince < 8 &&
					(numDrewSince == 0 || drewSince[numDrewSince - 1] != pCur->address))
					drewSince[numDrewSince++] = pCur->address;
				if (act == rFill && fill != DepthClearColor)
					++pCur->fillsNonClear;
			} else {
				switch (act) {
				case rBranch: {
					// depth > 0 here: followed as a call, for the record only
					const u32 address = segAddr(seg, half1);
					if ((address + 8) <= RDRAMSize) {
						if (depth >= branchStackSize - 1) {
							FBS_GIVE_UP("branch-depth");
						} else {
							if (!inBranch) {
								memcpy(branchSeg, _segments, sizeof(branchSeg));
								branchBase = depth + 1;
								branchSteps = 0;
							}
							pc[++depth] = address;
						}
					}
					break;
				}
				case rSetCImg:
					_addTarget(s, segAddr(seg, w1), _SHIFTR(w0, 0, 12) + 1, _SHIFTR(w0, 19, 2), _SHIFTR(w0, 21, 3), zimg, false);
					if (s.unknown)
						FBS_GIVE_UP("targets");
					else
						pCur = &s.t[s.numTargets - 1];
					break;
				case rSetZImg:
					zimg = segAddr(seg, w1);
					break;
				case rSetFill:
					fill = w1;
					break;
				case rSetTImg:
					timg = segAddr(seg, w1);
					break;
				case rLoad:
					if (logTex)
						_noteTexLoad(s, timg);
					break;
				case rHalf1:
					half1 = w1;
					break;
				}
			}
		}
		if (depth == 0)
			previous = cmd;
	}
done:
#undef FBS_GIVE_UP
	s_scanFresh = true;
	s_walkSteps = steps;
	s_walkBranchSteps = branchTotal;
	*_splitSkip = canSkip && _splitCanSkip(s);
	return canSkip;
}

void FBSplit_LogList(FBSplitList _what)
{
	if (s_log == nullptr)
		return;
	// a hidden list in split mode may have been scanned for the decision already
	const bool walked = s_scanFresh;
	if (!s_scanFresh)
		_scanDList(s_scan);
	s_scanFresh = false;
	const Scan & s = s_scan;
	std::fprintf(s_log, "L fr=%u vi=%u hid=%d act=%s uc=%u", s_frame, s_vi, s_inHidden ? 1 : 0, _whatText(_what), GBI.getMicrocodeType());
	if (walked)
		std::fprintf(s_log, " steps=%u+%u", s_walkSteps, s_walkBranchSteps);
	if (s.unknown)
		std::fprintf(s_log, " unknown=%s", s.why);
	for (u32 i = 0; i < s.numTargets; ++i) {
		const Target & t = s.t[i];
		if (t.implicit && !_draws(t))
			continue;
		std::fprintf(s_log, " [%s%06x w=%u s=%u f=%u %s%s t=%u r=%u f=%u b=%u o=%u]",
			t.implicit ? "*" : "", t.address, t.width, t.size, t.format,
			t.main ? "M" : "X", t.isZ ? "Z" : "",
			t.n[kTri], t.n[kTexRect], t.n[kFill], t.n[kBgSprite], t.n[kOther]);
	}
	if (s.numTex != 0) {
		std::fprintf(s_log, " tex=%u/%u", s.texMain, s.texOff);
		for (u32 i = 0; i < s.numTex; ++i)
			std::fprintf(s_log, " %06x%s%s", s.tex[i].address, s.tex[i].main ? "M" : "X", s.tex[i].inList ? "l" : "");
	}
	std::fputc('\n', s_log);
	_logLine();
}

void FBSplit_BeginHiddenRun()
{
	s_hiddenRun = true;
	g_fbSplitDrop = FBSplit_IsMain(gDP.colorImage.address, gDP.colorImage.width, gDP.colorImage.size);
}

void FBSplit_EndList()
{
	if (s_hiddenRun)
		frameBufferList().fbsHiddenRunEnd();
	s_hiddenRun = false;
	g_fbSplitDrop = false;
}

bool FBSplit_InHiddenRun()
{
	return s_hiddenRun;
}

void FBSplit_OnColorImage(u32 _address, u32 _width, u32 _size)
{
	if (s_hiddenRun)
		g_fbSplitDrop = FBSplit_IsMain(_address, _width, _size);
}

namespace {
// Early presentation: the colour image at the last full sync of a shown list,
// and per main buffer the sequence number of its last finish.
struct Finished { u32 address, width, size, seq, vi; bool readAfter; };
Finished s_cand = {};
// the last finished colour image of any kind, for an origin no list drew into
Finished s_any = {};
// the VI origin's offset into its buffer at the last present of a drawn
// buffer, in pixels (a buffer shown instead may have another pixel size)
u32 s_originOffsetPx = 0;
// the width and pixel size of the drawn buffer that offset was measured on (0: none yet). A picture
// of another width has its origin elsewhere (Resident Evil 2: 436-wide videos, 320-wide menus): the
// offset measured on one is no offset into the other
u32 s_originOffsetW = 0, s_originOffsetSize = 0;
u32 s_earlyFallbacks = 0;
u32 s_finishSeq = 0;
Finished s_finished[kOrigins] = {};

// Tasks per frame (picture only). A game may draw one frame with several lists. Per main buffer, the lists that
// drew into it are counted until the VI points at it: one cycle. Early presentation takes a buffer only once its
// count reached s_tasksPerFrame. That is raised at once by a longer cycle; after kTaskLowCycles shorter ones in a
// row it is lowered to the largest count that two of the last kTaskCycles cycles reached.
// Lists before a break are no part of the picture after it (a game that stops may leave some in a buffer it never
// shows): the buffer's count starts again. The lists of one picture come within an update of each other. If a game
// takes longer, its picture is only shown later, at the VI origin. When nothing at all was drawn for that long, a new
// picture starts with the most lists one of the last cycles took, whatever was added up before the break.
struct TaskCount { u32 address, tasks, vi; };	// vi: the shown screen update of the last list
TaskCount s_taskCount[kOrigins] = {};
const u32 kTaskBreakVis = 4;	// shown screen updates from one list to the next
// the same for whole pictures in buffers the VI has not shown (a new scene's): no cycle ends there and they raise
// nothing, but they are not shown early before their lists are a whole frame either
const u32 kTaskNew = 4;
TaskCount s_taskNew[kTaskNew] = {};
u32 s_tasksPerFrame = 1;
u32 s_taskLowCycles = 0;
const u32 kTaskLowCycles = 3;
const u32 kTaskCycles = 12;
u32 s_taskCycles[kTaskCycles] = {};	// the counts of the last cycles, a ring
u32 s_taskCyclePos = 0;
u32 s_taskCycleVi = 0;

// A game that stops swapping may draw its frame again and again into the same buffer. Those lists add up in one
// cycle, but no frame takes that many: when a cycle ends after much longer without a swap than the one before,
// the raises made meanwhile are taken back. Not below the most lists drawn in one go, or into another buffer.
const u32 kStallVis = 8;		// a longer time without a swap may be a stall, in shown screen updates
const u32 kStallTimes = 3;		// and it is one if it is also more than this many times the last such time
struct TaskStall {
	bool open;			// lists were drawn since the last swap
	u32 vi, from;		// shown screen update of the first one, s_tasksPerFrame then
	u32 last;			// the time without a swap before this one (0: none yet)
	u32 address, listVi, run, most;	// the last list, the lists in one go up to it, the most in one go
};
TaskStall s_taskStall = {};

// Only frames shown at normal pace raise the count. Frames run with no screen update (video output off,
// a late join's catch-up, a replay seek) or while lists are skipped close no cycle, so their lists would
// add up in the same counts. A catch-up shows in the game's own swaps (the VI origin changes more than once
// between two screen updates): such lists raise nothing, and the next screen update starts the counts again.
u32 s_paceOrigin = 0;		// VI origin at the last shown full sync
u32 s_paceSwaps = 0;		// its changes since the last shown screen update
bool s_unpaced = false;		// lists since the last shown screen update were catch-up ones

// every per-buffer count starts again (s_tasksPerFrame stays)
void _taskReset()
{
	for (u32 i = 0; i < kOrigins; ++i)
		s_taskCount[i].tasks = 0;
	for (TaskCount & c : s_taskNew)
		c.tasks = 0;
	s_taskLowCycles = 0;
	s_taskStall = {};
}

// A rollback re-runs frames hidden, and what their lists draw and where they fall relative to a screen update
// may differ from the first run. So each shown screen update keeps the counts and what follows from them
// (kTaskSnaps of them); a run of k hidden frames rewinds all that to k shown frames back, then counts the hidden
// frames' lists and cycles as shown ones. Every cycle of the frames that stand counts once this way, and one that
// only a wrong guess had leaves nothing behind.
const u32 kTaskSnaps = 16;
struct TaskSnap {
	u32 shownVi;
	bool valid;
	TaskCount counts[kOrigins];
	TaskCount countsNew[kTaskNew];
	TaskStall stall;
	u32 tasksPerFrame, lowCycles, cyclePos, cycles[kTaskCycles];
};
TaskSnap s_taskSnaps[kTaskSnaps] = {};
struct TaskEvent { u32 address; bool frameEnd, main; };
const u32 kTaskEvents = 256;
struct TaskRerun {
	bool active = false;
	bool lost = false;		// too many events: the counts stay as they are
	u32 frames = 0;
	u32 numEvents = 0;
	TaskEvent events[kTaskEvents];
} s_taskRerun;

TaskCount * _taskSlot(u32 _address, bool _create)
{
	u32 slot = 0;
	for (u32 i = 0; i < kOrigins; ++i) {
		if (s_taskCount[i].address == _address)
			return &s_taskCount[i];
		if (s_taskCount[i].tasks < s_taskCount[slot].tasks || s_taskCount[i].address == 0)
			slot = i;
	}
	if (!_create)
		return nullptr;
	s_taskCount[slot] = { _address, 0, 0 };
	return &s_taskCount[slot];
}

// a list drew a whole picture into a buffer the VI has not shown
void _taskNewList(u32 _address, u32 _vi)
{
	TaskCount * c = nullptr;
	for (TaskCount & n : s_taskNew)
		if (n.address == _address)
			c = &n;
	if (c == nullptr) {
		c = std::min_element(s_taskNew, s_taskNew + kTaskNew, [](const TaskCount & _a, const TaskCount & _b) { return _a.vi < _b.vi; });
		*c = { _address, 0, 0 };
	}
	if (_vi - c->vi >= kTaskBreakVis)
		c->tasks = 0;
	++c->tasks;
	c->vi = _vi;
}

// the lists counted for a buffer the VI had not shown, which are taken from there
u32 _taskTakeNew(u32 _address, u32 _vi)
{
	for (TaskCount & c : s_taskNew)
		if (c.address == _address) {
			const u32 tasks = _vi - c.vi < kTaskBreakVis ? c.tasks : 0;
			c.tasks = 0;
			return tasks;
		}
	return 0;
}

// a list drew into the main buffer at _address, at the shown screen update _vi
void _stallList(u32 _address, u32 _vi, u32 _from)
{
	TaskStall & s = s_taskStall;
	if (!s.open) {
		s.open = true;
		s.vi = _vi;
		s.from = _from;
		s.run = s.most = 0;
	}
	s.run = s.run != 0 && s.address == _address && _vi - s.listVi <= 1 ? s.run + 1 : 1;
	s.address = _address;
	s.listVi = _vi;
	s.most = std::max(s.most, s.run);
}

// a cycle ended at the shown screen update _vi (its count is 0 by now)
void _stallEnd(u32 _vi)
{
	TaskStall & s = s_taskStall;
	u32 others = 0;
	for (const TaskCount & c : s_taskCount)
		others = std::max(others, c.tasks);
	if (s.open) {
		const u32 time = std::max(1u, _vi - s.vi);
		const u32 tasks = std::max(std::max(s.from, s.most), others);
		if (s.last != 0 && time > kStallVis && time > kStallTimes * s.last && tasks < s_tasksPerFrame) {
			if (s_log != nullptr)
				std::fprintf(s_log, "T fr=%u vi=%u tasks_per_frame=%u (stall of %u after %u, was %u)\n", s_frame, s_vi, tasks, time, s.last, s_tasksPerFrame);
			s_tasksPerFrame = tasks;
			s_taskLowCycles = 0;
		}
		s.last = time;
	}
	// a buffer drawn already waits for the next swap from here on
	s.open = others != 0;
	s.vi = _vi;
	s.from = s_tasksPerFrame;
	const TaskCount * c = _taskSlot(s.address, false);
	if (c == nullptr || c->tasks == 0)
		s.run = 0;
	s.most = others;
}

void _taskRerunApply();

// a buffer's lists so far are a whole frame: false only for a buffer
// lists drew into in this cycle fewer times than a frame takes (one with no
// list counted is not held back)
bool _tasksComplete(u32 _address)
{
	_taskRerunApply();
	const TaskCount * c = _taskSlot(_address, false);
	if (c == nullptr || c->tasks == 0)
		for (const TaskCount & n : s_taskNew)
			if (n.address == _address)
				c = &n;
	return c == nullptr || c->tasks == 0 || c->tasks >= s_tasksPerFrame;
}

// the count of the buffer at the VI origin (nullptr: none counted)
TaskCount * _taskSlotAtOrigin(u32 _viOrigin)
{
	const u32 origin = _viOrigin & 0xFFFFFF;
	const FrameBuffer * p = frameBufferList().findBuffer(origin);
	if (p != nullptr)
		_taskTakeNew(p->m_startAddress, 0);
	TaskCount * c = p != nullptr ? _taskSlot(p->m_startAddress, false) : nullptr;
	if (c == nullptr) {
		// no buffer at the screen origin, or one made a few rows into the one the lists drew (after a
		// window change, the VI path makes one there): that buffer's cycle ends
		const u32 stride = p != nullptr ? p->m_width << p->m_size >> 1 :
			_SHIFTR(*REG.VI_WIDTH, 0, 12) << ((*REG.VI_STATUS & 3) == 3 ? 2 : 1);
		for (u32 i = 0; i < kOrigins && c == nullptr; ++i)
			if (s_taskCount[i].address != 0 && s_taskCount[i].tasks != 0 && s_taskCount[i].address <= origin &&
				origin - s_taskCount[i].address < 16 * stride)
				c = &s_taskCount[i];
	}
	return c;
}

// a list more in a main buffer, at the shown screen update _vi: a longer cycle raises the count at once
void _taskList(TaskCount & _count, u32 _vi)
{
	const u32 last = s_taskStall.listVi;
	_stallList(_count.address, _vi, s_tasksPerFrame);
	if (_vi - last >= kTaskBreakVis) {
		const u32 most = std::max(1u, *std::max_element(s_taskCycles, s_taskCycles + kTaskCycles));
		if (most != s_tasksPerFrame && s_log != nullptr)
			std::fprintf(s_log, "T fr=%u vi=%u tasks_per_frame=%u (break of %u, was %u)\n", s_frame, s_vi, most, _vi - last, s_tasksPerFrame);
		s_tasksPerFrame = most;
		s_taskLowCycles = 0;
	}
	if (_vi - _count.vi >= kTaskBreakVis)
		_count.tasks = 0;
	_count.vi = _vi;
	if (_count.tasks == 0)
		_count.tasks = _taskTakeNew(_count.address, _vi);
	if (++_count.tasks <= s_tasksPerFrame || s_unpaced)
		return;
	s_tasksPerFrame = _count.tasks;
	s_taskLowCycles = 0;
	if (s_log != nullptr)
		std::fprintf(s_log, "T fr=%u vi=%u buf=%06x tasks_per_frame=%u (raised)\n", s_frame, s_vi, _count.address, s_tasksPerFrame);
}

// a cycle of _tasks lists ended: enough shorter ones lower the count
void _taskCycleCount(u32 _tasks)
{
	s_taskCycles[s_taskCyclePos] = _tasks;
	s_taskCyclePos = (s_taskCyclePos + 1) % kTaskCycles;
	if (_tasks >= s_tasksPerFrame) {
		s_taskLowCycles = 0;
		return;
	}
	if (++s_taskLowCycles < kTaskLowCycles)
		return;
	s_taskLowCycles = 0;
	u32 most = 0, second = 0;
	for (u32 t : s_taskCycles) {
		second = std::max(second, std::min(most, t));
		most = std::max(most, t);
	}
	second = std::max(1u, second);
	if (second < s_tasksPerFrame) {
		s_tasksPerFrame = second;
		if (s_log != nullptr)
			std::fprintf(s_log, "T fr=%u vi=%u tasks_per_frame=%u (lowered)\n", s_frame, s_vi, s_tasksPerFrame);
	}
}

// once per screen update: the buffer at the VI origin ends its cycle
void _taskCycle(u32 _viOrigin)
{
	_taskRerunApply();
	if (s_taskCycleVi == s_vi)
		return;
	s_taskCycleVi = s_vi;
	TaskCount * c = _taskSlotAtOrigin(_viOrigin);
	if (c == nullptr || c->tasks == 0)
		return;
	const u32 tasks = c->tasks;
	c->tasks = 0;
	_stallEnd(s_shownVi);
	_taskCycleCount(tasks);
}


void _taskRerunEvent(u32 _address, bool _frameEnd, bool _main = true)
{
	TaskRerun & r = s_taskRerun;
	if (!r.active)
		return;
	if (r.numEvents >= kTaskEvents) {
		r.lost = true;
		return;
	}
	r.events[r.numEvents++] = { _address, _frameEnd, _main };
}

// the first shown work after a run of hidden frames: rewind the counts to the frame the rollback loaded and
// count the hidden frames' lists and cycles into them
void _taskRerunApply()
{
	TaskRerun & r = s_taskRerun;
	if (!r.active || s_inHidden)
		return;
	r.active = false;
	if (r.lost || r.frames == 0 || r.frames >= kTaskSnaps || s_shownVi < r.frames)
		return;
	const u32 at = s_shownVi - r.frames;
	const TaskSnap & sn = s_taskSnaps[at % kTaskSnaps];
	if (!sn.valid || sn.shownVi != at)
		return;
	TaskCount before[kOrigins];
	std::memcpy(before, s_taskCount, sizeof(before));
	std::memcpy(s_taskCount, sn.counts, sizeof(s_taskCount));
	std::memcpy(s_taskNew, sn.countsNew, sizeof(s_taskNew));
	s_taskStall = sn.stall;
	s_tasksPerFrame = sn.tasksPerFrame;
	s_taskLowCycles = sn.lowCycles;
	s_taskCyclePos = sn.cyclePos;
	std::memcpy(s_taskCycles, sn.cycles, sizeof(s_taskCycles));
	u32 vi = at;
	for (u32 i = 0; i < r.numEvents; ++i) {
		const TaskEvent & e = r.events[i];
		if (e.frameEnd) {
			TaskCount * c = _taskSlotAtOrigin(e.address);
			if (c != nullptr && c->tasks != 0) {
				const u32 tasks = c->tasks;
				c->tasks = 0;
				_stallEnd(vi);
				_taskCycleCount(tasks);
			}
			++vi;
		} else if (e.main)
			_taskList(*_taskSlot(e.address, true), vi);
		else
			_taskNewList(e.address, vi);
	}
	if (s_log != nullptr && std::memcmp(before, s_taskCount, sizeof(before)) != 0) {
		std::fprintf(s_log, "T fr=%u vi=%u rerun frames=%u events=%u counts", s_frame, s_vi, r.frames, r.numEvents);
		for (u32 i = 0; i < kOrigins; ++i)
			if (s_taskCount[i].address != 0 || before[i].address != 0)
				std::fprintf(s_log, " %06x:%u->%06x:%u", before[i].address, before[i].tasks, s_taskCount[i].address, s_taskCount[i].tasks);
		std::fputc('\n', s_log);
	}
}

} // namespace

// a hidden frame starts or ends (FBSplit_HiddenFrame)
static void _taskHiddenFrame(bool _start)
{
	TaskRerun & r = s_taskRerun;
	if (_start) {
		if (!r.active) {
			r.active = true;
			r.lost = false;
			r.frames = 0;
			r.numEvents = 0;
		}
	} else if (r.active) {
		++r.frames;
		_taskRerunEvent(*REG.VI_ORIGIN, true);
	}
}

void FBSplit_TaskHiddenSkipped()
{
	// a hidden list skipped whole: the main buffers its full syncs finished, as a shown list counts them
	if (!s_inHidden || !s_scanFresh)
		return;
	for (u32 i = 0; i < s_scan.numSyncs; ++i)
		_taskRerunEvent(s_scan.syncs[i].address, false, s_scan.syncs[i].main);
}

void FBSplit_WindowChanged()
{
	// the buffers are made again: lists counted on the old ones are no part of a frame of the new
	// ones (the screen update of the change shows nothing, so no cycle ended there)
	for (u32 i = 0; i < kOrigins; ++i)
		s_taskCount[i].tasks = 0;
	for (TaskCount & c : s_taskNew)
		c.tasks = 0;
	s_taskLowCycles = 0;
	s_taskStall = {};
	for (u32 i = 0; i < kTaskSnaps; ++i)
		s_taskSnaps[i].valid = false;
	s_taskRerun.lost = true;
}

namespace {
u32 _finishedSeq(u32 _address)
{
	for (u32 i = 0; i < kOrigins; ++i)
		if (s_finished[i].address == _address)
			return s_finished[i].seq;
	return 0;
}

// the origin to show for _pBuffer, or 0 when the offset is not known for its width
u32 _withOffset(const FrameBuffer * _pBuffer)
{
	if (s_originOffsetW != 0 && (s_originOffsetW != _pBuffer->m_width || s_originOffsetSize != _pBuffer->m_size))
		return 0;
	return _pBuffer->m_startAddress + (s_originOffsetPx << _pBuffer->m_size >> 1);
}

// The newest finished colour image, when a shown list finished it at this
// screen update or at most _maxAge before, and it is a whole picture: as wide
// as the VI's lines, 16 or 32 bit, its buffer still there as it was finished,
// and not read as a texture after it was finished. With _noTexSource, also not
// a texture source in the last 120 frames (render-to-texture targets are).
FrameBuffer * _newestFinished(u32 _maxAge, bool _noTexSource)
{
	if (s_any.address == 0 || s_any.readAfter || s_any.vi + _maxAge < s_vi)
		return nullptr;
	if (s_any.size < G_IM_SIZ_16b || s_any.width != _SHIFTR(*REG.VI_WIDTH, 0, 12))
		return nullptr;
	if (_noTexSource && _texReadRecently(s_any.address))
		return nullptr;
	if (!_tasksComplete(s_any.address))
		return nullptr;
	FrameBuffer * p = frameBufferList().findBuffer(s_any.address);
	if (p == nullptr || p->m_startAddress != s_any.address || p->m_width != s_any.width ||
		p->m_size != s_any.size || p->m_fbsLastDrawVi != s_any.vi)
		return nullptr;
	return p;
}
} // namespace

void FBSplit_NoteTexRead(u32 _bufferAddress)
{
	if (!s_enabled)
		return;
	// early presentation: the newest finished buffer is an input of a later pass
	if (_bufferAddress == s_cand.address && !s_inHidden)
		s_cand.readAfter = true;
	if (_bufferAddress == s_any.address && !s_inHidden)
		s_any.readAfter = true;
	for (Finished & f : s_finished)
		if (_bufferAddress == f.address && !s_inHidden)
			f.readAfter = true;
	if (_bufferAddress == gDP.depthImageAddress && s_zSkipFrame != 0 && s_zSkipFrame + kMainAgeFrames >= s_frame + 1) {
		// a guess gone wrong: the depth image is read as a texture shortly
		// after a hidden frame skipped drawing into it (picture only)
		++s_staleZReads;
		if (s_log != nullptr) {
			std::fprintf(s_log, "Z fr=%u vi=%u stale-depth-read=%u\n", s_frame, s_vi, s_staleZReads);
			_logLine();
		}
	}
	u32 slot = 0;
	for (u32 i = 0; i < kTexReads; ++i) {
		if (s_texReads[i].address == _bufferAddress) {
			slot = i;
			break;
		}
		if (s_texReads[i].frame < s_texReads[slot].frame)
			slot = i;
	}
	s_texReads[slot].address = _bufferAddress;
	s_texReads[slot].frame = s_frame + 1;
}

void FBSplit_NoteDraw()
{
	// a re-run list's draws into main buffers are dropped (g_fbSplitDrop) but still noted: early presentation
	// counts the re-run's lists as a shown frame's (FBSplit_NoteFullSync)
	const u32 address = gDP.colorImage.address;
	if (s_numDrawn != 0 && s_drawn[s_numDrawn - 1] == address)
		return;
	for (u32 i = 0; i < s_numDrawn; ++i)
		if (s_drawn[i] == address)
			return;
	if (s_numDrawn < kDrawn)
		s_drawn[s_numDrawn++] = address;
}

void FBSplit_NoteFullSync()
{
	bool drawn = false;
	for (u32 i = 0; i < s_numDrawn; ++i)
		drawn = drawn || s_drawn[i] == gDP.colorImage.address;
	s_numDrawn = 0;
	if (s_inHidden && FBSplit_Active()) {
		// a hidden list that ran (its draws into main buffers dropped, but noted): counted for the re-run as a
		// shown one would be
		const u32 address = gDP.colorImage.address;
		const bool main = FBSplit_IsMain(address, gDP.colorImage.width, gDP.colorImage.size);
		if (drawn && address != gDP.depthImageAddress && (main || _screenSized(gDP.colorImage.width, gDP.colorImage.size)))
			_taskRerunEvent(address, false, main);
		return;
	}
	_taskRerunApply();
	if (FBSplit_Active()) {
		// catch-up (s_unpaced): the game swapped twice with no screen update between, or lists are skipped
		const u32 origin = *REG.VI_ORIGIN & 0xFFFFFF;
		if (origin != s_paceOrigin) {
			s_paceOrigin = origin;
			++s_paceSwaps;
		}
		if (s_paceSwaps >= 2 || RSP_SkipRenderingOn())
			s_unpaced = true;
	}
	// only a buffer this list drew into is finished
	if (s_inHidden || !FBSplit_Active() || !drawn)
		return;
	const u32 address = gDP.colorImage.address;
	if (address == gDP.depthImageAddress)
		return;
	s_any = { address, gDP.colorImage.width, gDP.colorImage.size, 0, s_vi, false };
	if (!FBSplit_IsMain(address, gDP.colorImage.width, gDP.colorImage.size)) {
		if (_screenSized(gDP.colorImage.width, gDP.colorImage.size))
			_taskNewList(address, s_shownVi);
		return;
	}
	s_cand = { address, gDP.colorImage.width, gDP.colorImage.size, ++s_finishSeq, s_vi, false };
	TaskCount * tc = _taskSlot(address, true);
	_taskList(*tc, s_shownVi);
	u32 slot = 0;
	for (u32 i = 0; i < kOrigins; ++i) {
		if (s_finished[i].address == address) {
			slot = i;
			break;
		}
		if (s_finished[i].seq < s_finished[slot].seq)
			slot = i;
	}
	s_finished[slot] = s_cand;
}

namespace {
// the buffer shown at the last screen update with a drawn picture, and the
// screen update its last draw was at
struct Shown { u32 address, drawVi, vi; };
Shown s_shown = {};
bool s_holdScreen = false;	// FBSplit_TakeHoldScreen

void _noteShown(u32 _origin)
{
	const FrameBuffer * p = frameBufferList().findBuffer(_origin & 0xFFFFFF);
	if (p == nullptr || p->m_fbsLastDrawVi == 0)
		s_shown = {};
	else
		s_shown = { p->m_startAddress, p->m_fbsLastDrawVi, s_vi };
}

// Never a step back: frame buffer emulation off always shows what lists drew
// last. If the picture chosen was drawn before the one shown at the last
// screen update, that one is shown again; when lists draw over it already, the
// screen stays as it is, unless the game went to another picture itself.
u32 _noStepBack(u32 _early, u32 _viOrigin)
{
	if (s_shown.address == 0 || s_shown.vi + 1 != s_vi)
		return _early;
	const FrameBuffer * pChosen = frameBufferList().findBuffer(_early != 0 ? _early : (_viOrigin & 0xFFFFFF));
	if (pChosen == nullptr || pChosen->m_fbsLastDrawVi == 0 || pChosen->m_fbsLastDrawVi >= s_shown.drawVi)
		return _early;
	FrameBuffer * pPrev = frameBufferList().findBuffer(s_shown.address);
	if (pPrev == nullptr || pPrev->m_startAddress != s_shown.address || pPrev->m_width != pChosen->m_width)
		return _early;
	if (pPrev->m_fbsLastDrawVi != s_shown.drawVi) {
		s_holdScreen = !s_originSwitched;
		return _early;
	}
	const u32 prev = _withOffset(pPrev);
	if (prev == 0)
		return _early;
	s_earlyWhy = 'K';
	return prev;
}

// The newest finished picture is only part of a frame: the newest whole one before it that is newer than the
// origin's (_originSeq), as the origin of its buffer, or 0
u32 _newestWhole(u32 _viOrigin, const FrameBuffer * _pOrigin, u32 _originSeq)
{
	const Finished * pBest = nullptr;
	const FrameBuffer * pBuffer = nullptr;
	for (const Finished & f : s_finished) {
		if (f.address == 0 || f.address == s_cand.address || f.seq <= _originSeq || f.readAfter || (pBest != nullptr && f.seq < pBest->seq))
			continue;
		// drawn before the origin's, by lists that were not noted
		if (_originSeq == 0 && _pOrigin->m_fbsLastDrawVi >= f.vi)
			continue;
		if (!FBSplit_IsMain(f.address, f.width, f.size) || !_tasksComplete(f.address))
			continue;
		const FrameBuffer * p = frameBufferList().findBuffer(f.address);
		if (p == nullptr || p->m_startAddress != f.address || p->m_width != _pOrigin->m_width || p->m_size != _pOrigin->m_size ||
			p->m_width != f.width || p->m_size != f.size || p->m_fbsLastDrawVi != f.vi)
			continue;
		pBest = &f;
		pBuffer = p;
	}
	return pBuffer == nullptr ? 0 : pBuffer->m_startAddress + ((_viOrigin & 0xFFFFFF) - _pOrigin->m_startAddress);
}

u32 _earlyOrigin(u32 _viOrigin, const FrameBuffer * _pOrigin)
{
	auto no = [](char _why) -> u32 { s_earlyWhy = _why; return 0; };
	if (_pOrigin == nullptr)
		return no('c');		// nothing drawn at the origin (a CPU-written picture)
	if (_pOrigin->m_fbsLastDrawVi == 0) {
		// no list ever drew into the origin buffer (made from RDRAM, which
		// split mode never writes): show the colour image finished at this or
		// the previous screen update if it is a whole screen of the same
		// format and nothing read it as a texture
		FrameBuffer * pAny = s_any.address == 0 ? nullptr : frameBufferList().findBuffer(s_any.address);
		if (pAny == nullptr || pAny->m_startAddress != s_any.address || s_any.readAfter ||
			s_any.vi + 1 < s_vi || pAny->m_width != _pOrigin->m_width || pAny->m_size != _pOrigin->m_size ||
			pAny->m_fbsLastDrawVi == 0)
			return no('a');
		const u32 any = _withOffset(pAny);
		if (any == 0)
			return no('x');	// the origin's offset into a picture of that width is not known
		s_earlyWhy = 'A';
		return any;
	}
	s_originOffsetPx = ((_viOrigin & 0xFFFFFF) - _pOrigin->m_startAddress) << 1 >> _pOrigin->m_size;
	s_originOffsetW = _pOrigin->m_width;
	s_originOffsetSize = _pOrigin->m_size;
	// a whole picture the VI has not shown yet (the first buffers of a new
	// scene, or buffers it last showed long ago), finished since the last
	// screen update while neither the origin buffer nor a main buffer was:
	// frame buffer emulation off already shows what that list drew
	if (s_any.vi == s_vi && s_cand.vi != s_vi && _pOrigin->m_fbsLastDrawVi < s_vi &&
		s_any.address != _pOrigin->m_startAddress && !FBSplit_IsMain(s_any.address, s_any.width, s_any.size)) {
		FrameBuffer * pNew = _newestFinished(0, true);
		const u32 fresh = pNew != nullptr ? _withOffset(pNew) : 0;
		if (fresh != 0) {
			s_earlyWhy = 'N';
			return fresh;
		}
	}
	if (s_cand.address == 0)
		return no('n');
	if (s_cand.address == _pOrigin->m_startAddress)
		return no('s');		// the origin is the newest
	const u32 originSeq = _finishedSeq(_pOrigin->m_startAddress);
	if (originSeq == 0) {
		// the origin buffer wasn't finished by a list: the candidate is newer
		// only when the origin was last drawn into before it was finished
		if (_pOrigin->m_fbsLastDrawVi >= s_cand.vi)
			return no('u');
	} else if (s_cand.seq <= originSeq)
		return no('o');
	if (!FBSplit_IsMain(s_cand.address, s_cand.width, s_cand.size))
		return no('m');
	if (s_cand.readAfter)
		return no('t');		// read as a texture after it was finished: a frame in several passes
	if (!_tasksComplete(s_cand.address)) {
		// part of a frame: more lists draw into it before it is shown
		const u32 whole = _newestWhole(_viOrigin, _pOrigin, originSeq);
		s_earlyWhy = whole != 0 ? 'W' : 'p';
		return whole;
	}
	FrameBuffer * pCand = frameBufferList().findBuffer(s_cand.address);
	if (pCand == nullptr || pCand->m_startAddress != s_cand.address ||
		pCand->m_width != _pOrigin->m_width || pCand->m_size != _pOrigin->m_size ||
		pCand->m_width != s_cand.width || pCand->m_size != s_cand.size)
		return no('w');
	s_earlyWhy = 'E';
	return pCand->m_startAddress + ((_viOrigin & 0xFFFFFF) - _pOrigin->m_startAddress);
}
} // namespace

u32 FBSplit_EarlyOrigin(u32 _viOrigin, const FrameBuffer * _pOrigin)
{
	s_earlyWhy = '-';
	s_holdScreen = false;
	if (!FBSplit_Active())
		return 0;
	_taskCycle(_viOrigin);
	u32 early = _earlyOrigin(_viOrigin, _pOrigin);
	if (_pOrigin != nullptr)
		early = _noStepBack(early, _viOrigin);
	if (s_holdScreen) {
		s_shown.vi = s_vi;
		if (s_log != nullptr)
			std::fprintf(s_log, "O fr=%u vi=%u keep buf=%06x drawn=%u why=%c\n", s_frame, s_vi, s_shown.address, s_shown.drawVi, s_earlyWhy);
	} else
		_noteShown(early != 0 ? early : _viOrigin);
	return early;
}

bool FBSplit_TakeHoldScreen()
{
	const bool hold = s_holdScreen;
	s_holdScreen = false;
	return hold;
}

u32 FBSplit_EarlyNoOrigin()
{
	if (!FBSplit_Active())
		return 0;
	_taskCycle(*REG.VI_ORIGIN);
	// No buffer at the VI origin: a list drew over it or nothing ever drew there. A buffer made there now
	// would hold RDRAM, which split mode never writes. Show the colour image finished at this or the previous
	// screen update instead, as frame buffer emulation off does (one the VI has not shown lately only if it is
	// no texture source).
	FrameBuffer * p = _newestFinished(1, !FBSplit_IsMain(s_any.address, s_any.width, s_any.size));
	if (p == nullptr)
		return 0;
	const u32 early = _withOffset(p);
	if (early == 0)
		return 0;
	s_earlyWhy = 'B';
	_noteShown(early);
	return early;
}

void FBSplit_EarlyFellBack(u32 _viOrigin)
{
	++s_earlyFallbacks;
	s_earlyWhy = 'F';
	_noteShown(_viOrigin);
	if (s_log != nullptr) {
		std::fprintf(s_log, "F fr=%u vi=%u early origin did not fit its buffer: shown at the VI origin %06x (fallbacks=%u)\n",
			s_frame, s_vi, _viOrigin & 0xFFFFFF, s_earlyFallbacks);
		_logLine();
	}
}

void FBSplit_NoteListDrawn()
{
	s_lastListFrame = s_frame;
	s_lastListVi = s_vi;
}

void FBSplit_LogPresent(bool _fbe, u32 _origin, const FrameBuffer * _pBuffer)
{
	if (s_log == nullptr)
		return;
	if (_fbe) {
		if (_pBuffer == nullptr)
			std::fprintf(s_log, "P fr=%u vi=%u fbe=1 origin=%06x buf=none\n", s_frame, s_vi, _origin & 0xFFFFFF);
		else
			std::fprintf(s_log, "P fr=%u vi=%u fbe=1 origin=%06x buf=%06x w=%u ep=%c last_fr=%u last_vi=%u age_fr=%d age_vi=%d\n",
				s_frame, s_vi, _origin & 0xFFFFFF, _pBuffer->m_startAddress, _pBuffer->m_width, s_earlyWhy,
				_pBuffer->m_fbsLastDraw, _pBuffer->m_fbsLastDrawVi,
				int(s_frame - _pBuffer->m_fbsLastDraw), int(s_vi - _pBuffer->m_fbsLastDrawVi));
	} else {
		std::fprintf(s_log, "P fr=%u vi=%u fbe=0 origin=%06x buf=screen last_fr=%u last_vi=%u age_fr=%d age_vi=%d\n",
			s_frame, s_vi, _origin & 0xFFFFFF, s_lastListFrame, s_lastListVi,
			int(s_frame - s_lastListFrame), int(s_vi - s_lastListVi));
	}
	_logLine();
}

void FBSplit_EndVi()
{
	++s_vi;
	++s_frame;
	if (!s_inHidden) {
		_taskRerunApply();
		// the first screen update after catch-up lists: their counts are no frame's (s_unpaced)
		if (s_unpaced) {
			_taskReset();
			// the counts kept so far are not those of the frames just before this one
			for (TaskSnap & sn : s_taskSnaps)
				sn.valid = false;
			if (s_log != nullptr)
				std::fprintf(s_log, "T fr=%u vi=%u counts restart after catch-up (swaps=%u skip=%d)\n", s_frame, s_vi,
					s_paceSwaps, RSP_SkipRenderingOn() ? 1 : 0);
		}
		s_unpaced = false;
		s_paceSwaps = 0;
		++s_shownVi;
		TaskSnap & sn = s_taskSnaps[s_shownVi % kTaskSnaps];
		sn.shownVi = s_shownVi;
		sn.valid = true;
		std::memcpy(sn.counts, s_taskCount, sizeof(s_taskCount));
		std::memcpy(sn.countsNew, s_taskNew, sizeof(s_taskNew));
		sn.stall = s_taskStall;
		sn.tasksPerFrame = s_tasksPerFrame;
		sn.lowCycles = s_taskLowCycles;
		sn.cyclePos = s_taskCyclePos;
		std::memcpy(sn.cycles, s_taskCycles, sizeof(s_taskCycles));
	}
}

u32 FBSplit_ShownVi()
{
	return s_shownVi;
}

ptr_RmgkPagesWrittenSince g_rmgkPagesWrittenSince = nullptr;

u32 FBSplit_PagesStamp(u32 _start, u32 _end, u32 _since, u32 * _written)
{
	if (_written != nullptr)
		*_written = 0;
	if (g_rmgkPagesWrittenSince == nullptr || _end < _start)
		return 0;
	const u32 first = _start >> 12;
	const u32 count = (_end >> 12) - first + 1;
	unsigned char out[512];
	if (_written != nullptr && count > sizeof(out))
		return 0;
	const u32 now = g_rmgkPagesWrittenSince(first, count, _since, _written != nullptr ? out : nullptr);
	if (now != 0 && _written != nullptr)
		for (u32 i = 0; i < count; ++i)
			*_written += out[i];
	return now;
}

ptr_RmgkPagesMark g_rmgkPagesMark = nullptr;
ptr_RmgkPagesCheck g_rmgkPagesCheck = nullptr;

u32 FBSplit_PagesMark(u32 _start, u32 _end)
{
	if (g_rmgkPagesMark == nullptr)
		return FBSplit_PagesStamp(_start, _end, 0, nullptr);
	if (_end < _start)
		return 0;
	const u32 first = _start >> 12;
	return g_rmgkPagesMark(first, (_end >> 12) - first + 1);
}

u32 s_callSerial = 1;	// FBSplit_CallSerial

void FBSplit_NewCall()
{
	++s_callSerial;
}

u32 FBSplit_CallSerial()
{
	return s_callSerial;
}

bool FBSplit_SavedCopyBuffer(const FrameBuffer * _pBuffer)
{
	return FBSplit_Active() && _pBuffer != nullptr && !_pBuffer->m_isMainBuffer &&
		_pBuffer->m_fbsFbTexDraws != 0 && _pBuffer->m_fbsOtherDraws == 0;
}

bool FBSplit_SavedCopy(const FrameBuffer * _pBuffer, u32 _address, u32 _bytes)
{
	// depth images included: a game may save a copy of its picture where the depth image lies and filter it there
	// (Mickey's Speedway USA's pause: the race copied by texture rectangles, blurred in place by the CPU). A depth
	// image that only depth clears and plain draws touched (Pokemon Stadium 2's title: textures the CPU put there)
	// is no saved copy, and the stale-picture rule applies
	if (!FBSplit_SavedCopyBuffer(_pBuffer))
		return false;
	if (gDP.textureImage.size != _pBuffer->m_size ||
		(gDP.loadTile->loadType == LOADTYPE_TILE && gDP.textureImage.width != _pBuffer->m_width))
		return false;
	// a block load reads the copy only with its rows: from a row start, and either within one row or with the
	// row length the load's dxt gives (2048 / 64-bit words per row, rounded up; or none). Otherwise it is other data
	// put at that address (Mario Tennis's match results: banner text read with the copy's picture, wrong
	// stride), and the stale and validity checks decide as for any buffer
	if (gDP.loadTile->loadType == LOADTYPE_BLOCK) {
		const u32 stride = _pBuffer->m_width << _pBuffer->m_size >> 1;
		const u32 words = stride >> 3;
		if (words == 0 || _address < _pBuffer->m_startAddress || (_address - _pBuffer->m_startAddress) % stride != 0)
			return false;
		const u32 dxt = gDP.loadInfo[gDP.loadTile->tmem].dxt;
		if (_bytes > stride && dxt != 0 && dxt != (2048 + words - 1) / words)
			return false;
	}
	if (s_log != nullptr) {
		std::fprintf(s_log, "S fr=%u vi=%u saved_copy buf=%06x w=%u\n", s_frame, s_vi, _pBuffer->m_startAddress, _pBuffer->m_width);
		_logLine();
	}
	return true;
}

bool FBSplit_TexReadLately(const FrameBuffer * _pBuffer)
{
	return _pBuffer->m_fbsTexReadVi != 0 && _pBuffer->m_fbsTexReadVi + kMainAgeFrames > s_vi;
}

const u8 * FBSplit_WrittenPages(const FrameBuffer * _pBuffer)
{
	if (g_rmgkPagesWrittenSince == nullptr || _pBuffer->m_fbsDrawnStamp == 0 || _pBuffer->m_endAddress < _pBuffer->m_startAddress)
		return nullptr;
	// one query of the whole buffer per list (the CPU does not run during one)
	const u32 first = _pBuffer->m_startAddress >> 12;
	const u32 count = (_pBuffer->m_endAddress >> 12) - first + 1;
	if (count > 512)
		return nullptr;
	if (_pBuffer->m_fbsStaleSerial != s_callSerial || _pBuffer->m_fbsStaleSince != _pBuffer->m_fbsDrawnStamp ||
		_pBuffer->m_fbsStalePages.size() != count) {
		_pBuffer->m_fbsStalePages.assign(count, 0);
		_pBuffer->m_fbsStaleKnown = g_rmgkPagesWrittenSince(first, count, _pBuffer->m_fbsDrawnStamp, _pBuffer->m_fbsStalePages.data()) != 0;
		if (!_pBuffer->m_fbsStaleKnown)
			_pBuffer->m_fbsStalePages.assign(count, 0);
		_pBuffer->m_fbsStaleSerial = s_callSerial;
		_pBuffer->m_fbsStaleSince = _pBuffer->m_fbsDrawnStamp;
	}
	return _pBuffer->m_fbsStaleKnown ? _pBuffer->m_fbsStalePages.data() : nullptr;
}

bool FBSplit_StaleTexture(const FrameBuffer * _pBuffer, u32 _address, u32 _bytes)
{
	if (_bytes == 0 || g_rmgkPagesWrittenSince == nullptr)
		return false;
	const u32 start = std::max(_address, _pBuffer->m_startAddress);
	const u32 end = std::min(_address + _bytes - 1, _pBuffer->m_endAddress);
	if (end < start)
		return false;
	const u32 first = _pBuffer->m_startAddress >> 12;
	const u32 count = (_pBuffer->m_endAddress >> 12) - first + 1;
	const u8 * pages = FBSplit_WrittenPages(_pBuffer);
	if (pages == nullptr)
		return false;
	u32 written = 0;
	for (u32 p = (start >> 12) - first; p <= (end >> 12) - first && p < count; ++p)
		written += pages[p];
	if (written == 0)
		return false;
	if (s_log != nullptr) {
		std::fprintf(s_log, "S fr=%u vi=%u stale buf=%06x w=%u tex=%06x bytes=%u pages_written=%u\n", s_frame, s_vi,
			_pBuffer->m_startAddress, _pBuffer->m_width, _address, _bytes, written);
		_logLine();
	}
	return true;
}

static bool s_storeGate = false;
ptr_RmgkLockTakeDraws g_rmgkLockTakeDraws = nullptr;
ptr_RmgkLockPagePathSince g_rmgkLockPagePathSince = nullptr;
ptr_RmgkLockStoreOn g_rmgkLockStoreOn = nullptr;

void FBSplit_SetStoreGate(bool _on)
{
	s_storeGate = _on;
}

bool FBSplit_StoreGateIni()
{
	return s_storeGate && FBSplit_Active() && g_rmgkLockTakeDraws != nullptr && g_rmgkLockPagePathSince != nullptr &&
		g_rmgkLockStoreOn != nullptr;
}

bool FBSplit_StoreGate()
{
	return FBSplit_StoreGateIni() && g_rmgkLockStoreOn() != 0;
}

// The core's draw records (RDRAM offset, bytes), taken and drawn: each buffer gets the pixels the records
// touch, from RDRAM (through the lock view), over its picture at full alpha. The chip's later drawing covers
// what it really covers. Records outside every buffer are dropped (the core journals inside listed buffers).
void FBSplit_TakeDraws()
{
	if (!FBSplit_StoreGate())
		return;
	static std::vector<unsigned int> recs;
	static std::vector<u32> addrs;
	if (recs.size() < 2 * 4096)
		recs.resize(2 * 4096);
	for (int pass = 0; pass < 64; ++pass) {
		const int n = g_rmgkLockTakeDraws(recs.data(), 4096);
		if (n <= 0)
			return;
		FrameBuffer * pCur = nullptr;
		addrs.clear();
		const auto flush = [&]() {
			if (pCur != nullptr && !addrs.empty()) {
				std::sort(addrs.begin(), addrs.end());
				addrs.erase(std::unique(addrs.begin(), addrs.end()), addrs.end());
				RDRAMtoColorBuffer::get().copyCpuDraw(pCur, addrs);
			}
			addrs.clear();
		};
		for (int i = 0; i < n; ++i) {
			const u32 dst = recs[i * 2], len = recs[i * 2 + 1];
			FrameBuffer * pBuffer = frameBufferList().findBuffer(dst);
			if (pBuffer == nullptr || pBuffer->m_isDepthBuffer || pBuffer->m_size < G_IM_SIZ_16b)
				continue;
			if (pBuffer != pCur) {
				flush();
				pCur = pBuffer;
			}
			const u32 px = pBuffer->m_size == G_IM_SIZ_16b ? 2 : 4;
			for (u32 a = dst & ~(px - 1); a < dst + len; a += px)
				if (a >= pBuffer->m_startAddress && a + px - 1 <= pBuffer->m_endAddress)
					addrs.push_back(a);
		}
		flush();
		if (s_log != nullptr) {
			std::fprintf(s_log, "D fr=%u vi=%u draws=%d\n", s_frame, s_vi, n);
			_logLine();
		}
		if (n < 4096)
			return;
	}
}

void FBSplit_LogText(const char * _text)
{
	if (s_log == nullptr)
		return;
	std::fprintf(s_log, "%s fr=%u vi=%u\n", _text, s_frame, s_vi);
	_logLine();
}
