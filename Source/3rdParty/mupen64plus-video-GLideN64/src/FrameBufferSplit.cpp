// RMG-K: split frame buffer mode, see FrameBufferSplit.h.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "FrameBufferSplit.h"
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
} s_scan;
bool s_scanFresh = false;
u32 s_walkSteps = 0, s_walkBranchSteps = 0;	// log: commands of the last hidden walk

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

void FBSplit_HiddenFrame(bool _start)
{
	if (_start) {
		s_inHidden = true;
	} else if (s_inHidden) {
		s_inHidden = false;
		++s_frame;
	}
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
	_origin &= 0x00FFFFFF;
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
	const bool logTex = s_log != nullptr;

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

// Tasks per frame (picture only). A game may draw one frame into its back buffer with several lists
// (Paper Mario: the background, then the rest). Per main buffer, the lists that drew into it since the
// VI last pointed at it are counted; when the VI points at it again, that count closes the buffer's cycle.
// Early presentation takes a buffer only once its count reached s_tasksPerFrame: it starts at 1, is raised
// at once when a buffer gets more lists before the VI points at it, and lowered to the largest count of the
// last kTaskLowCycles cycles once all of them stayed below it.
struct TaskCount { u32 address, tasks; };
TaskCount s_taskCount[kOrigins] = {};
u32 s_tasksPerFrame = 1;
u32 s_taskLowCycles = 0, s_taskLowMax = 0;
const u32 kTaskLowCycles = 60;
u32 s_taskCycleVi = 0;

// A rollback re-runs frames hidden, and where a list falls relative to a screen update may differ from
// the first run, so the per-buffer counts follow the re-run's own lists: each shown screen update keeps the
// counts (kTaskSnaps of them); a run of k hidden frames rewinds them to those of k shown frames back, then
// counts the hidden frames' lists as shown ones. s_tasksPerFrame is raised and lowered by shown frames only.
const u32 kTaskSnaps = 16;
struct TaskSnap { u32 shownVi; bool valid; TaskCount counts[kOrigins]; };
TaskSnap s_taskSnaps[kTaskSnaps] = {};
struct TaskEvent { u32 address; bool frameEnd; };
const u32 kTaskEvents = 256;
struct TaskRerun {
	bool active = false;
	bool lost = false;		// too many events: the counts stay as they are
	u32 frames = 0;
	u32 numEvents = 0;
	TaskEvent events[kTaskEvents];
} s_taskRerun;

void FBSplit_NoteTexRead(u32 _bufferAddress)
{
	if (!s_enabled)
		return;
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

void FBSplit_NoteListDrawn()
{
	s_lastListFrame = s_frame;
	s_lastListVi = s_vi;
}
bool FBSplit_TexReadLately(const FrameBuffer * _pBuffer)
{
	return _pBuffer->m_fbsTexReadVi != 0 && _pBuffer->m_fbsTexReadVi + kMainAgeFrames > s_vi;
}

