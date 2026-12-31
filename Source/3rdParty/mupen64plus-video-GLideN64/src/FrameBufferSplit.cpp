// RMG-K: split frame buffer mode, see FrameBufferSplit.h.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "FrameBufferSplit.h"
#include "FrameBufferLight.h"
#include "FBByteCmp.h"
#include "Config.h"
#include "N64.h"
#include "GBI.h"
#include "gDP.h"
#include "gSP.h"
#include "RSP.h"
#include "FrameBuffer.h"
#include "DepthBuffer.h"
#include "FBLoadMap.h"
#include "FBProv.h"
#include "FBRewind.h"
#include "DisplayWindow.h"
#include "GraphicsDrawer.h"
#include "Combiner.h"
#include <Graphics/CombinerProgram.h>
#include "VI.h"
#include "BufferCopy/RDRAMtoColorBuffer.h"
#include <algorithm>
#include <atomic>
#include <bitset>
#include <climits>
#include <map>
#include <vector>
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
bool g_fbSplitWatchDepth = false;
bool g_fbSplitClearOwed = false;
bool g_fbSplitWatchDraws = false;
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

// width: VI_PictureWidth when last seen; shown: FBSplit_ShownVi then
struct Origin { u32 address; u32 frame; u32 width; u32 shown; };
const u32 kOrigins = 8;
Origin s_origins[kOrigins] = {};
const u32 kIdleFrames = 20;	// FBSplit_IdleMainStale
u32 s_lastOrigin = 0;			// at the last screen update
bool s_originSwitched = false;	// it was another one before
const u32 kSwapSteps = 8;
u32 s_swapSteps[kSwapSteps] = {};	// shown screen updates between the game's last swaps, a ring
u32 s_swapPos = 0;
u32 s_lastSwap = 0;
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
	bool main, isZ, implicit, piece;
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
	u32 last, zimg;		// the colour image (in t) and the depth image it leaves set
} s_scan;
bool s_scanFresh = false;
// the images skipped lists left set, until a list that runs sets its own (FBSplit_BeginList)
struct LeftImage {
	bool on;
	u32 address, width, size, format, zimg;
	static LeftImage now() {
		return { false, gDP.colorImage.address, gDP.colorImage.width, gDP.colorImage.size, gDP.colorImage.format, gDP.depthImageAddress };
	}
} s_left = {};
u32 s_walkSteps = 0, s_walkBranchSteps = 0;	// log: commands of the last hidden walk

// a colour image as wide as the screen's lines that the screen can show
bool _screenSized(u32 _width, u32 _size)
{
	return _size >= G_IM_SIZ_16b && _width == VI_PictureWidth();
}

// Pieces: a game may draw straight into the picture on the screen, only what changes there (a menu's cursor, and what
// was behind it). No later frame draws that again, so a re-run can't leave it out, and the picture before is kept.
// A game that starts its next picture before the screen has gone to the last one also draws there, but into another
// buffer each time: no pieces.
const u32 kPieceMoves = 2;
const int kPieceFrames = 16;	// without such a draw: what comes next may be a piece again
u32 s_pieceMoves = 0;
u32 s_pieceAddress = 0;		// the last picture drawn into while on the screen, and when
int s_pieceFrame = -1;

bool _drawsPieces()
{
	return s_pieceMoves < kPieceMoves || FBSplit_RunFrame() - s_pieceFrame > kPieceFrames;
}

bool _onScreen(u32 _address, u32 _width, u32 _size)
{
	const u32 origin = *REG.VI_ORIGIN & 0xFFFFFF;
	return _screenSized(_width, _size) && origin >= _address && origin - _address < 16 * (_width << _size >> 1);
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
	t.piece = !t.isZ && _drawsPieces() && _onScreen(_address, _width, _size);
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

bool FBSplit_Private()
{
	return s_enabled && !s_forced;
}

bool FBSplit_Active()
{
	return s_enabled && !s_forced && !g_fbLight;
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
		dwnd().setSwapsBack(0);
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

// the pictures at two origins are the same one: the fields of an interlaced one start up to two lines apart
static bool _samePicture(u32 _origin1, u32 _origin2)
{
	if (_origin1 == _origin2)
		return true;
	if ((*REG.VI_STATUS & VI_STATUS_SERRATE_ENABLED) == 0 || _origin1 == 0 || _origin2 == 0)
		return false;
	const u32 stride = VI_PictureWidth() << ((*REG.VI_STATUS & VI_STATUS_TYPE_32) == VI_STATUS_TYPE_32 ? 2 : 1);
	return std::max(_origin1, _origin2) - std::min(_origin1, _origin2) <= 2 * stride;
}

void FBSplit_NoteOrigin(u32 _origin)
{
	FBSplit_NewCall();	// every screen update starts here (VI.cpp)
	_origin &= 0x00FFFFFF;
	const u32 width = VI_PictureWidth();
	if (!s_inHidden) {
		s_originSwitched = !_samePicture(_origin, s_lastOrigin);
		s_lastOrigin = _origin;
		if (s_originSwitched) {
			s_swapSteps[s_swapPos] = s_shownVi - s_lastSwap;
			s_swapPos = (s_swapPos + 1) % kSwapSteps;
			s_lastSwap = s_shownVi;
		}
	}
	if (_origin == 0)
		return;
	u32 oldest = 0;
	for (u32 i = 0; i < kOrigins; ++i) {
		if (s_origins[i].address == _origin) {
			s_origins[i].frame = s_frame;
			s_origins[i].shown = s_shownVi;
			s_origins[i].width = width;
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
	s_origins[oldest].width = width;
}

// a VI origin of the last _age shown screen updates lies in the first rows of this buffer
static bool _originSince(u32 _address, u32 _width, u32 _size, u32 _age)
{
	const u32 stride = _width << _size >> 1;
	if (stride == 0)
		return false;
	for (u32 i = 0; i < kOrigins; ++i) {
		const Origin & o = s_origins[i];
		if (o.address == 0 || o.shown + _age < s_shownVi)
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

bool FBSplit_IsMain(u32 _address, u32 _width, u32 _size)
{
	return _originSince(_address, _width, _size, kMainAgeFrames);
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
// the tables of each microcode that ran, for a scan that meets a switch to it
struct UcodeTab { bool valid, f3dex2; u32 stackSize, selectdl; u8 act[256], rec[256]; };
std::map<u32, UcodeTab> s_ucodeTabs;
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

// What each frame's lists take from pictures and make off screen, to compare a frame's runs. An entry: what kind in the
// top bits, the target (0: a main buffer), the age of the source in lists, and its address
enum : u64 { useCopy = 1, useOffScreen, useMain, useDraw, usePiece };
struct UsesDrawn { u32 address, list; };
struct FrameUses {
	int frame = -1;
	bool hadLast = false;
	u32 lists = 0, failed = 0, lastLists = 0;
	std::vector<UsesDrawn> drawn;
	std::vector<u64> uses, last;	// this run's and the last one's
};
const int kUseFrames = 16;
const int kUseBack = 8;		// sources older than this many frames count as old
FrameUses s_uses[kUseFrames];
int s_usesRun = -1;			// the frame that runs, -1: nothing is recorded
std::vector<u64> s_listUses;
u32 s_listSeen[64];			// texture addresses looked at in this list
int s_usesAsk = -1;			// the first frame to draw, by the lists scanned in this re-run
bool s_usesAskOn = false;	// they are asked

void _usesList()
{
	s_listUses.clear();
	std::fill(std::begin(s_listSeen), std::end(s_listSeen), 0xffffffffu);
	FrameUses & e = s_uses[s_usesRun % kUseFrames];
	++e.lists;
	++e.failed;	// until _usesDone
}

// lists since the last draw into the buffer, 255: older or not known
u32 _usesAge(u32 _address)
{
	u32 lists = 0;
	for (int f = s_usesRun; f >= 0 && f > s_usesRun - kUseBack; --f) {
		const FrameUses & e = s_uses[f % kUseFrames];
		if (e.frame != f)
			break;
		for (size_t i = e.drawn.size(); i-- > 0;)
			if (e.drawn[i].address == _address)
				return std::min<u32>(lists + e.lists - e.drawn[i].list, 254);
		lists += e.lists;
	}
	return 255;
}

void _usesRead(const Target & _t, u32 _address)
{
	const u32 key = _address ^ _t.address << 1;
	u32 & seen = s_listSeen[(_address >> 4) & 63];
	if (seen == key)
		return;
	seen = key;
	const u64 dst = _t.main ? 0 : _t.address;
	u32 start = 0;
	if (FBLock_CopyAt(_address, &start)) {
		s_listUses.push_back(useCopy << 60 | dst << 32 | start >> 3);
		return;
	}
	if (FBProv_Holds(_address)) {
		s_listUses.push_back(useCopy << 60 | dst << 32 | (_address & ~0xfffu) >> 3);
		return;
	}
	const FrameBuffer * p = frameBufferList().findBuffer(_address);
	if (p == nullptr || p->m_startAddress == _t.address)
		return;
	start = p->m_startAddress;
	const bool main = FBSplit_IsMain(start, p->m_width, p->m_size);
	u32 age = 255;
	for (u32 i = 0; i < s_scan.numTargets; ++i)
		if (s_scan.t[i].address == start && _draws(s_scan.t[i]))
			age = 0;	// drawn in this list
	if (age != 0)
		age = _usesAge(start);
	s_listUses.push_back((main ? useMain : useOffScreen) << 60 | dst << 32 | age << 21 | (main ? 0 : start >> 3));
}

u32 _usesTarget(u64 _use)
{
	return static_cast<u32>(_use >> 32) & 0xffffff;
}

// the frame that drew the source of something frame _frame made, or that frame
int _usesSource(int _frame, u64 _use)
{
	const u64 kind = _use >> 60;
	const u32 age = static_cast<u32>(_use) >> 21 & 0xff;
	if (kind == useCopy || kind == useDraw || kind == usePiece || age == 0 || age >= 254)
		return _frame;
	u32 lists = 0;
	for (int f = _frame - 1; f >= 0 && f > _frame - kUseBack; --f) {
		const FrameUses & e = s_uses[f % kUseFrames];
		if (e.frame != f)
			break;
		lists += f == s_usesRun ? e.lastLists : e.lists;
		if (lists >= age)
			return f;
	}
	return _frame;
}

void _usesDone(const Scan & _s, bool _ok)
{
	FrameUses & e = s_uses[s_usesRun % kUseFrames];
	if (_ok)
		--e.failed;
	for (u32 i = 0; i < _s.numTargets; ++i) {
		const Target & t = _s.t[i];
		if (!_draws(t))
			continue;
		e.drawn.push_back({ t.address, e.lists });
		if (t.piece)
			s_listUses.push_back(usePiece << 60 | u64(t.address) << 32);
		else if (!t.main && !_depthClearOnly(t))
			s_listUses.push_back(useDraw << 60 | u64(t.address) << 32);
	}
	std::sort(s_listUses.begin(), s_listUses.end());
	s_listUses.erase(std::unique(s_listUses.begin(), s_listUses.end()), s_listUses.end());
	// a skipped list makes something off screen, or draws a piece, its last run did not
	for (size_t i = 0; s_usesAskOn && _ok && i < s_listUses.size(); ++i) {
		const u64 use = s_listUses[i];
		if (_usesTarget(use) == 0 || (e.hadLast && std::find(e.last.begin(), e.last.end(), use) != e.last.end()))
			continue;
		const int from = _usesSource(s_usesRun, use);
		if (s_usesAsk < 0 || from < s_usesAsk) {
			s_usesAsk = from;
			if (s_log != nullptr)
				std::fprintf(s_log, "X new frame=%d from=%d %u.%06x\n", s_usesRun, from, static_cast<u32>(use >> 60), _usesTarget(use));
		}
	}
	e.uses.insert(e.uses.end(), s_listUses.begin(), s_listUses.end());
}

void _usesForget()
{
	if (s_usesRun >= 0)
		for (FrameUses & e : s_uses)
			e = FrameUses();
	s_usesRun = s_usesAsk = -1;
	s_usesAskOn = false;
}

void _usesFrame(int _frame)
{
	s_usesRun = _frame;
	FrameUses & e = s_uses[_frame % kUseFrames];
	e.hadLast = e.frame == _frame;
	e.lastLists = e.hadLast ? e.lists : 0;
	e.last.swap(e.uses);
	e.uses.clear();
	e.drawn.clear();
	e.frame = _frame;
	e.lists = e.failed = 0;
}

// The first frame of the re-run whose picture goes into something off screen that the three frames with lists before did
// not make, or that draws a piece; INT_MAX: none
int _oneTimeFrom(int _first, int _last)
{
	int from = INT_MAX;
	for (int f = _first; f <= _last; ++f) {
		const FrameUses & e = s_uses[f % kUseFrames];
		if (e.frame != f)
			continue;
		for (const u64 use : f == s_usesRun ? e.last : e.uses) {	// (that one just started again)
			const u32 target = _usesTarget(use);
			if (target == 0)
				continue;
			int seen = use >> 60 == usePiece ? 3 : 0;
			bool made = false;
			for (int g = f - 1; g >= 0 && g > f - kUseFrames + 1 && seen < 3 && !made; --g) {
				const FrameUses & o = s_uses[g % kUseFrames];
				if (o.frame != g)
					break;
				seen += (g == s_usesRun ? o.lastLists : o.lists) != 0 ? 1 : 0;
				for (const u64 v : g == s_usesRun ? o.last : o.uses)
					made = made || _usesTarget(v) == target;
			}
			if (made)
				continue;
			const int source = std::max(_usesSource(f, use), _first);
			if (source < from) {
				from = source;
				if (s_log != nullptr)
					std::fprintf(s_log, "X once frame=%d from=%d %u.%06x\n", f, from, static_cast<u32>(use >> 60), target);
			}
		}
	}
	return from;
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

// the current microcode's tables are kept by its type
void FBSplit_NoteUcode()
{
	const u32 type = GBI.getMicrocodeType();
	bool f3dex2 = false;
	switch (type) {
	case F3D: case F3DEX: case F3DEX095: case L3D: case L3DEX: case S2DEX_1_03: case S2DEX_1_05: case S2DEX_1_07:
		break;
	case F3DEX2: case L3DEX2: case S2DEX2: case F3DZEX2OOT: case F3DZEX2MM:
		f3dex2 = true;
		break;
	default:
		return;
	}
	if (s_ucodeTabs.count(type) != 0)
		return;
	_updateCmdTables();
	UcodeTab & t = s_ucodeTabs[type];
	memcpy(t.act, s_act, sizeof(t.act));
	memcpy(t.rec, s_rec, sizeof(t.rec));
	// the command numbers kept from another microcode name other commands here: what runs decides
	t.selectdl = 0x100;
	for (u32 i = 0; i < 256; ++i) {
		const GBIFunc f = GBI.cmd[i];
		if (f == S2DEX_Select_DL)
			t.selectdl = i;
		const bool stops = f == F3DEX_CullDL || f == F3D_CullDL || f == F3DEX_Branch_Z || f == F3DZEX2_Branch_W;
		if ((t.act[i] == cUcode && f != S2DEX_Select_DL && f != F3DEX_Load_uCode) || (t.act[i] == cTopStop && !stops))
			t.act[i] = t.rec[i];
		else if (f == F3DEX_Load_uCode || f == S2DEX_Select_DL)
			t.act[i] = cUcode;
		else if (stops)
			t.act[i] = cTopStop;
	}
	t.f3dex2 = f3dex2;
	t.stackSize = GBI.PCStackSize;
	t.valid = true;
}

// The walk of _canSkipDList, step for step (its result and its _segments are reproduced exactly),
// recording colour images and draws. A branch inside a call, which _canSkipDList steps over, is also
// followed as a call for the record only, so both outcomes are recorded. Anything the record can't
// follow makes it unknown (no split skip); the _canSkipDList part carries on.
bool FBSplit_WalkHidden(u32 * _segments, bool * _splitSkip)
{
	*_splitSkip = false;
	s_scanFresh = false;
	const bool keep = FBSplit_Recording();
	if (keep)
		_usesList();
	// a list whose texture rectangles, backgrounds or YUV sprites may write game memory is not skipped
	const bool writers = texrectsWriteRDRAM();
	const bool yuvWrites = (config.generalEmulation.hacks & hack_Ogre64) != 0;
	auto isS2dex = [](u32 _type) { return _type == S2DEX_1_03 || _type == S2DEX_1_05 || _type == S2DEX_1_07 || _type == S2DEX2; };
	bool s2dex = isS2dex(GBI.getMicrocodeType());
	bool writes = s2dex && yuvWrites;
	const LeftImage first = s_left.on ? s_left : LeftImage::now();
	u32 ciAddress = first.address, ciWidth = first.width, ciSize = first.size;
	u32 scissorXl = static_cast<u32>(gDP.scissor.xl), scissorYl = static_cast<u32>(gDP.scissor.yl);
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

	u32 zimg = first.zimg;
	u32 fill = gDP.fillColor.color;
	u32 timg = gDP.textureImage.address;
	u32 half1 = gDP.half_1;
	_addTarget(s, first.address, first.width, first.size, first.format, zimg, true);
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
	u32 stackSize = GBI.PCStackSize;
	const u8 * tabAct = s_act;
	const u8 * tabRec = s_rec;
	u32 selectdl = G_SELECT_DL;
	const auto ownTab = s_ucodeTabs.find(GBI.getMicrocodeType());
	if (keep && ownTab != s_ucodeTabs.end()) {
		tabAct = ownTab->second.act;
		tabRec = ownTab->second.rec;
		selectdl = ownTab->second.selectdl;
	}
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

		if (writers && !writes) {
			if (cmd == G_SETCIMG) {
				ciAddress = segAddr(seg, w1);
				ciWidth = _SHIFTR(w0, 0, 12) + 1;
				ciSize = _SHIFTR(w0, 19, 2);
			} else if (cmd == G_SETSCISSOR) {
				scissorXl = _SHIFTR(w1, 12, 12);
				scissorYl = _SHIFTR(w1, 0, 12);
			} else if (tabRec[cmd] == rBranch)
				writes = true;	// it may go on with another colour image or scissor
			else if (cmd == G_TEXRECT || cmd == G_TEXRECTFLIP || s2dex)
				writes = texrectsWriteRDRAM(ciAddress, ciWidth, ciSize, scissorXl, scissorYl);
		}
		u8 act = tabAct[cmd];
		if (act == rHalf1)
			half1 = w1;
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
				if (keep && !inBranch && cmd != selectdl) {
					const u32 type = GBI.findMicrocodeType(w1, half1, static_cast<u16>(_SHIFTR(w0, 0, 16) + 1));
					const auto tab = s_ucodeTabs.find(type);
					if (tab != s_ucodeTabs.end() && tab->second.valid) {
						s2dex = isS2dex(type);
						writes = writes || (s2dex && yuvWrites);
						tabAct = tab->second.act;
						tabRec = tab->second.rec;
						f3dex2 = tab->second.f3dex2;
						stackSize = tab->second.stackSize;
						selectdl = tab->second.selectdl;
						if (depth == 0)
							previous = cmd;
						continue;
					}
				}
				if (!inBranch)
					return false;
				FBS_GIVE_UP("ucode-load");
				continue;
			default:	// cTopStop
				if (depth == 0)
					return false;
				// inside a call: what the record does with it
				act = tabRec[cmd];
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
				if (keep && act == rBgSprite) {	// a background's image
					const u32 bg = segAddr(seg, w1);
					if (bg + 20 <= RDRAMSize)
						_usesRead(*pCur, segAddr(seg, *(u32*)&RDRAM[bg + 16]));
				}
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
					if (keep) {
						// a colour image set before
						const u32 address = segAddr(seg, w1);
						Target * p = nullptr;
						for (u32 i = 0; i < s.numTargets && p == nullptr; ++i)
							if (s.t[i].address == address && s.t[i].width == _SHIFTR(w0, 0, 12) + 1 && s.t[i].size == _SHIFTR(w0, 19, 2) && !s.t[i].implicit)
								p = &s.t[i];
						if (p != nullptr) {
							pCur = p;
							break;
						}
					}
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
					if (keep)
						_usesRead(*pCur, timg);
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
	s.last = static_cast<u32>(pCur - s.t);
	s.zimg = zimg;
	s_walkSteps = steps;
	s_walkBranchSteps = branchTotal;
	if (keep)
		_usesDone(s, canSkip && !s.unknown);
	*_splitSkip = canSkip && !writes && (FBSplit_StandsRerun() ? !s.unknown : _splitCanSkip(s));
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
		std::fprintf(s_log, " [%s%06x w=%u s=%u f=%u %s%s%s t=%u r=%u f=%u b=%u o=%u]",
			t.implicit ? "*" : "", t.address, t.width, t.size, t.format,
			t.main ? "M" : "X", t.isZ ? "Z" : "", t.piece ? "P" : "",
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

namespace {
// Records of the last frames (FBSplit_SetFrame), more than the longest rollback. A frame's entry is reused when
// the frame kRunFrames later runs; a break in the shown frames' numbers (a new session) drops them all.
const u32 kRunFrames = 16;
struct FrameRecord {
	int frame;		// -1: none
	int swapsFrame;		// the frame swaps is of (the light path keeps no record, but this)
	u32 swaps;			// DisplayWindow::getBuffersSwapCount when it was shown
	LeftImage image;	// the images set when it started
	u64 clears;			// clears of a depth image, 8 bits for each of the first 8 lists
	u64 clearsUsed;		// those whose depth an off-screen draw used, also in a later frame
	u32 clearAddress[64];
};
FrameRecord s_records[kRunFrames];
int s_runFrame = -1;		// the frame that runs
int s_shownFrame = -1;		// the last shown one
bool s_runKnown = false;	// a re-run of a frame with a record
u32 s_runList = 0;			// its lists so far, skipped ones too
u32 s_listClears = 0;		// this list's depth clears so far
bool s_clearLeftOut = false;
// the last fills with the depth clear colour, by address: their frame and bits, whether another colour image was set
// since, and whether the address is known to be a depth image (a game may fill it first and set it afterwards)
struct OpenClear { u32 address; int frame; u64 bits; bool done, depth; };
const u32 kOpenClears = 4;
OpenClear s_openClears[kOpenClears] = {};
u32 s_numOpen = 0;
u32 s_owedAddress = 0;		// the depth clear left out last (g_fbSplitClearOwed)
u64 s_owedBit = 0;
// re-runs that draw (FBSplit_FullRerun)
const int kReadFrames = 16;	// frames a read of a main buffer keeps them on
const int kKeepFrames = 11;	// frames whose first pictures are kept: the longest rollback and one
const int kLeadFrames = 4;	// frames a redo starts early: the buffers' pictures from before it are redrawn too
bool s_rerunStarted = false;	// a re-run frame ran since the last shown one
bool s_fullRerun = false;
bool s_standsRerun = false;	// the re-run draws from s_drawFrom on only, and what its frames before made stands
int s_drawFrom = INT_MAX;
const int kPlainFrames = 60;	// frames without such re-runs after a list that can't be scanned
int s_scanFailed = -1000;	// the last frame with one
bool s_redo = false;		// the next re-run is a redo (FBSplit_TakeRedrawFrame)
int s_mainRead = -1000;		// the last frame that read a main buffer, or drew a piece
int s_keepFrom = -1;		// the pictures before each frame's draws are kept since this one (-1: not)
std::atomic<bool> s_sessionOver{ false };	// the session's kept pictures go at the next list, with the context current
int s_droppedFrom = -1;		// the first frame of the last re-run that dropped draws
int s_redrawFrom = -1;		// a picture was taken from draws dropped since this frame
int s_askedFrom = -1;		// the last one FBSplit_TakeRedrawFrame gave
int s_heldFrom = -1;		// the frame that drew the picture the VI holds, its draws dropped
u32 s_heldId = 0;			// its FrameBuffer::m_lmId
bool s_heldDue = false;		// no new picture came when the game's drawing interval was over
bool s_heldAsked = false;	// drawn again since the last re-run that dropped draws
bool s_heldOver = false;	// s_heldFrom's picture is gone: a wrong guess drew over it
int s_overAsked = -1;		// the last frame drawn again for that
int s_heldStood = -1;		// the frame of the last picture left out by skipped re-runs that was drawn again
int s_stoodShown = -1;		// the shown frame before the last re-run that left out s_heldStood's draws, -1: none since
const int kMainFrames = 32;
int s_stoodFrames[kMainFrames];	// the last frames, those whose last run was a skipped re-run (FBSplit_StandsRerun)
int s_mainFrames[kMainFrames];	// the last frames, those that drew into a main buffer, else -1
const int kStopFrames = 7;	// frames without a picture between scenes: the game has not stopped yet
int s_ranFrames[kMainFrames];	// the same for the last run of each frame, with the draws a re-run left out
bool s_heldRedo = false;	// the redo is only for the held picture
bool s_showAgain = false;	// FBSplit_TakeShowAgain
u32 s_rerunSerial = 0;		// re-run frames that drew
u32 s_lastRead[4] = {};		// the last call, buffer and sources noted

FrameRecord & _record(int _frame)
{
	return s_records[static_cast<u32>(_frame) % kRunFrames];
}

bool _isMain(const FrameBuffer * _pBuffer)
{
	return FBSplit_IsMain(_pBuffer->m_startAddress, _pBuffer->m_width, _pBuffer->m_size);
}

int _lastMainDraw(int _before, const int * _frames = s_mainFrames)
{
	for (int f = _before; f >= 0 && f > _before - kMainFrames; --f)
		if (_frames[f % kMainFrames] == f)
			return f;
	return -1;
}

// frames between the game's last pictures: the longest of the last four steps
int _drawInterval(int _last, const int * _frames = s_mainFrames)
{
	int longest = 1;
	for (int i = 0; i < 4 && _last >= 0; ++i) {
		const int before = _lastMainDraw(_last - 1, _frames);
		if (before >= 0)
			longest = std::max(longest, _last - before);
		_last = before;
	}
	return longest;
}

void _noteMainDraw()
{
	if (s_runFrame >= 0 && frameBufferList().fbsDrewMain(s_runFrame))
		s_mainFrames[s_runFrame % kMainFrames] = s_ranFrames[s_runFrame % kMainFrames] = s_runFrame;
}

bool _standsOn()
{
	return FBSplit_Active() && s_usesRun >= 0 && s_shownFrame - s_scanFailed > kPlainFrames;
}

// Were the lists of the frame that ends all scanned? If not, this re-run has to draw from it on
void _checkScans()
{
	if (s_usesRun < 0 || s_uses[s_usesRun % kUseFrames].failed == 0)
		return;
	s_scanFailed = std::max(s_scanFailed, s_usesRun);
	if (s_usesAskOn && (s_usesAsk < 0 || s_usesRun < s_usesAsk)) {
		s_usesAsk = s_usesRun;
		if (s_log != nullptr)
			std::fprintf(s_log, "X fail frame=%d from=%d\n", s_usesRun, s_usesRun);
	}
}

// the frames of the re-run from _frame on draw
void _startDrawing(int _frame)
{
	s_fullRerun = true;
	frameBufferList().fbsRewindAside(_frame);
	frameBufferList().fbsRewindUses(_frame);
	if (s_keepFrom >= 0) {
		const int from = std::max(FBRewind_Restore(_frame), s_keepFrom);
		if (s_log != nullptr)
			std::fprintf(s_log, "K frame=%d from=%d\n", _frame, from);
	} else
		FBRewind_Clear();
	if (!g_fbLight && (s_keepFrom < 0 || s_keepFrom > _frame))
		s_keepFrom = _frame;
	// what was drawn since and did not go back is not what the game had here
	frameBufferList().fbsNoteLost(_frame, s_standsRerun);
}

// The re-runs from _frame on start: do they draw for real?
void _startRerun(int _frame)
{
	s_rerunStarted = true;
	s_standsRerun = !s_redo && _standsOn();
	s_fullRerun = false;
	s_drawFrom = s_standsRerun ? _oneTimeFrom(_frame, s_shownFrame) : INT_MAX;
	if (s_standsRerun ? s_drawFrom <= _frame : FBSplit_Private() && (s_redo || (!g_fbLight && s_mainRead + kReadFrames >= _frame)))
		_startDrawing(_frame);
	else if (!s_standsRerun) {
		FBRewind_Clear();
		s_keepFrom = -1;
		s_droppedFrom = _frame;
		s_heldAsked = false;
		frameBufferList().fbsNoteLost(_frame, false);
	}
	if (s_droppedFrom < _frame - static_cast<int>(kRunFrames))
		s_droppedFrom = _frame;
}

// the redo, if any, is over
void _endRedo()
{
	if (s_redo && s_heldRedo) {
		// drawn again, or no frame draws it any more: another redo would not change it
		FrameBuffer * p = frameBufferList().findById(s_heldId);
		if (p != nullptr)
			p->m_fbsLost = p->m_fbsStands = false;
	} else if (s_redo) {
		// what it did not draw again stays as it is
		frameBufferList().fbsTakeLost();
		s_droppedFrom = -1;
	}
	s_redo = s_heldRedo = false;
}

const FrameBuffer * _tileBuffer(u32 _t)
{
	const gDPTile * t = gSP.textureTile[_t];
	const graphics::CombinerProgram * pCombiner = currentCombiner();
	if (t == nullptr || pCombiner == nullptr || !pCombiner->usesTile(_t))
		return nullptr;
	if (t->textureMode == TEXTUREMODE_FRAMEBUFFER_BG)
		return frameBufferList().findBuffer(gSP.bgImage.address);
	if (t->textureMode != TEXTUREMODE_FRAMEBUFFER)
		return nullptr;
	if (!FBLoadMap_On())
		return frameBufferList().findBuffer(t->frameBufferAddress);
	// a copy the CPU made is drawn from a snapshot, which a re-run does not change
	return t->fbFromCopy != 0 ? nullptr : frameBufferList().findById(t->fbBufId);
}

bool _drops(u32 _address, u32 _width, u32 _size)
{
	return FBSplit_IsMain(_address, _width, _size);
}
}

static bool _usesDepth()
{
	return (gDP.otherMode.depthCompare != 0 || gDP.otherMode.depthUpdate != 0) && gDP.otherMode.cycleType < G_CYC_COPY;
}

static void _taskRerunFrame(int _frame);
namespace { void _taskCycle(u32 _viOrigin); }
static int _lastBeforeGuess(int _wait);
static bool _pictureWaits();
static void _screenKept();

static void _nextList()
{
	++s_runList;
	s_listClears = 0;
}

// whether draws into this colour image may use the depth of the last clears and are no main buffer's
static void _watchDepth(u32 _address, u32 _width, u32 _size)
{
	g_fbSplitWatchDepth = s_numOpen != 0 && s_runFrame >= 0 && !s_runKnown &&
		_address != gDP.depthImageAddress && !FBSplit_IsMain(_address, _width, _size);
}

static void _endSession()
{
	if (s_sessionOver.exchange(false))
		FBSplit_ForgetKept();
}

void FBSplit_SetFrame(int _frame)
{
	if (!s_enabled)
		return;
	_checkScans();
	if (_frame < 0 || !FBSplit_Active())
		_usesForget();
	else
		_usesFrame(_frame);
	const bool back = _frame <= s_runFrame;	// another rollback before a frame was shown
	s_runFrame = _frame;
	s_runKnown = false;
	s_runList = s_listClears = 0;
	s_clearLeftOut = false;
	g_fbSplitWatchDepth = false;
	g_fbSplitClearOwed = false;
	if (_frame < 0) {
		s_standsRerun = false;
		s_scanFailed = -1000;
		std::fill(std::begin(s_mainFrames), std::end(s_mainFrames), -1);
		std::fill(std::begin(s_ranFrames), std::end(s_ranFrames), -1);
		std::fill(std::begin(s_stoodFrames), std::end(s_stoodFrames), -1);
		s_numOpen = 0;
		s_shownFrame = -1;
		s_left.on = false;
		s_sessionOver = true;
		s_rerunStarted = s_fullRerun = s_redo = g_fbSplitWatchDraws = false;
		s_mainRead = -1000;
		s_keepFrom = s_droppedFrom = s_redrawFrom = s_heldFrom = -1;
		s_heldAsked = s_heldRedo = s_showAgain = false;
		s_heldStood = s_stoodShown = -1;
		return;
	}
	FrameRecord & r = _record(_frame);
	s_ranFrames[_frame % kMainFrames] = -1;
	if (s_inHidden) {
		_taskRerunFrame(_frame);
		if (s_rerunStarted && back)
			_endRedo();
		if (!s_rerunStarted || back) {
			if (r.frame == _frame) {
				const LeftImage now = LeftImage::now();
				s_left = r.image;
				s_left.on = s_left.address != now.address || s_left.width != now.width || s_left.size != now.size || s_left.zimg != now.zimg;
			}
			frameBufferList().fbsRerunFrom(_frame);
			_startRerun(_frame);
		}
		else if (s_standsRerun && !s_fullRerun && _frame >= s_drawFrom)
			_startDrawing(_frame);
		s_usesAskOn = FBSplit_StandsRerun();
		s_stoodFrames[_frame % kMainFrames] = s_usesAskOn ? _frame : -1;
		if (!FBSplit_StandsRerun() || r.frame != _frame)
			s_mainFrames[_frame % kMainFrames] = -1;
		if (s_log != nullptr)
			std::fprintf(s_log, "R frame=%d draws=%d redo=%d\n", _frame, s_fullRerun ? 1 : 0, s_redo ? 1 : 0);
		if (s_fullRerun)
			++s_rerunSerial;
		dwnd().setSwapsBack(0);
		if (r.swapsFrame == _frame && s_shownFrame >= _frame)
			dwnd().setSwapsBack(dwnd().getBuffersSwapCount() - r.swaps);
		if (!s_fullRerun && r.frame == _frame && s_shownFrame >= _frame) {
			s_runKnown = true;
			g_fbSplitWatchDraws = false;
			return;
		}
	} else {
		if (s_shownFrame < 0 || _frame != s_shownFrame + 1) {
			for (FrameRecord & o : s_records)
				o.frame = o.swapsFrame = -1;
			_endSession();
			// a running match goes on in a new session: no rollback of it reaches what was kept or drawn before
			if (s_keepFrom >= 0)
				FBSplit_ForgetKept();
			frameBufferList().fbsNewSession();
			std::fill(std::begin(s_stoodFrames), std::end(s_stoodFrames), -1);
			s_scanFailed = -1000;
			_usesForget();
			if (FBSplit_Active())
				_usesFrame(_frame);
			s_numOpen = 0;
			s_mainRead = -1000;
			s_droppedFrom = s_redrawFrom = s_heldFrom = s_heldStood = s_stoodShown = s_overAsked = -1;
		}
		s_mainFrames[_frame % kMainFrames] = s_stoodFrames[_frame % kMainFrames] = -1;
		_endRedo();
		s_shownFrame = _frame;
		r.swaps = dwnd().getBuffersSwapCount();
		r.swapsFrame = _frame;
		s_rerunStarted = s_fullRerun = s_standsRerun = s_usesAskOn = false;
	}
	if (g_fbLight) {
		// a frame of the light path keeps no record: a re-run of it in the full mode runs whole
		r.frame = -1;
		g_fbSplitWatchDraws = false;
		return;
	}
	r.frame = _frame;
	r.image = s_left.on ? s_left : LeftImage::now();
	r.clears = r.clearsUsed = 0;
	// the pictures before this frame's draws are kept while the game reads main buffers
	g_fbSplitWatchDraws = FBSplit_Active() && ((s_fullRerun && !s_heldRedo) || s_mainRead + kReadFrames >= _frame);
	if (g_fbSplitWatchDraws) {
		if (s_keepFrom < 0)
			s_keepFrom = _frame;
		FBRewind_Trim(_frame - kKeepFrames);
	} else if (s_keepFrom >= 0) {
		FBRewind_Clear();
		s_keepFrom = -1;
	}
	_watchDepth(gDP.colorImage.address, gDP.colorImage.width, gDP.colorImage.size);
}

void FBSplit_ForgetKept()
{
	FBRewind_Clear();
	s_keepFrom = -1;
}

int FBSplit_RunFrame()
{
	return s_runFrame;
}

u32 FBSplit_SwapsAt(int _frame)
{
	const FrameRecord & r = s_records[static_cast<u32>(_frame) % kRunFrames];
	return _frame >= 0 && r.swapsFrame == _frame ? r.swaps : ~0U;
}

bool FBSplit_Recording()
{
	return s_usesRun >= 0 && FBSplit_Active();
}

bool FBSplit_StandsRerun()
{
	return s_standsRerun && !s_fullRerun && s_inHidden;
}

// the buffer has the whole picture the first run of its last frame drew
static bool _standsWhole(const FrameBuffer & _b)
{
	return !_b.m_fbsLost && _b.m_fbsFrame == _b.m_fbsStandsFrame;
}

bool FBSplit_KeepScreen(const FrameBuffer * _pBuffer, bool _cpuWrote)
{
	if (_pBuffer == nullptr || !_pBuffer->m_fbsStands || _cpuWrote || s_inHidden || s_runList != 0 || !_standsOn())
		return false;
	const int last = _lastMainDraw(s_runFrame);
	if (last < 0)
		return false;
	// then what the frame's first run drew is shown, or it waits until it is drawn again (FBSplit_NoteShownBuffer)
	const int over = s_runFrame - last - _drawInterval(last);
	const bool keep = over < 0 || (over < 2 && !(s_heldAsked && _pBuffer->m_fbsStandsFrame == s_heldStood) && !_standsWhole(*_pBuffer));
	// the screen does not show the newest picture yet: it comes when it is due (_evenSteps)
	if (keep && _pictureWaits())
		return false;
	if (keep)
		_screenKept();
	// the game has shown its buffer all the same: that cycle of lists ends here
	if (keep && FBSplit_Active())
		_taskCycle(*REG.VI_ORIGIN);
	return keep;
}

namespace {
const u32 kWaitUpdates = 3;		// screen updates the last picture stays (FBSplit_NoPictureYet)
u32 s_waitLeft = kWaitUpdates;	// of them until a picture as wide as the screen is shown again
const u32 kStoodUpdates = 30;	// a picture of another size drawn anew after so many: once more, the screen is to follow
u32 s_waitDrawVi = 0;			// when that one was drawn last
}

bool FBSplit_OutdatedPicture(const FrameBuffer * _pOrigin)
{
	return FBSplit_Active() && _pOrigin != nullptr && _pOrigin->m_fbsOldSize && _pOrigin->m_width != VI.width &&
		(s_waitLeft == 0 || (FBBc_Has(_pOrigin) && FBBc_UnchangedPercent(_pOrigin) < 75));
}

bool FBSplit_NoPictureYet(const FrameBuffer * _pOrigin)
{
	if (!FBSplit_Active() || s_inHidden)
		return false;
	// (the depth image the game just cleared there is no picture)
	const bool depth = _pOrigin != nullptr && _pOrigin->m_isDepthBuffer && _pOrigin->m_fbsDepthClear;
	if (_pOrigin != nullptr && _pOrigin->m_width == VI.width && !depth) {
		s_waitLeft = kWaitUpdates;
		return false;
	}
	if (_pOrigin != nullptr && !depth) {
		if (_pOrigin->m_fbsLastDrawVi > s_waitDrawVi + kStoodUpdates)
			s_waitLeft = std::max(s_waitLeft, 1U);
		s_waitDrawVi = _pOrigin->m_fbsLastDrawVi;
	}
	if (s_waitLeft == 0)
		return false;
	if (_pOrigin != nullptr) {
		// (made from RDRAM: the CPU's picture)
		if (_pOrigin->m_fbsLastDrawVi == 0)
			return false;
	} else {
		const u32 size = *REG.VI_STATUS & VI_STATUS_TYPE_32;
		if (size < G_IM_SIZ_16b || !FBBc_NoPicture(*REG.VI_ORIGIN & 0xFFFFFF, VI.width * VI.real_height << size >> 1))
			return false;
	}
	--s_waitLeft;
	_screenKept();
	if (s_log != nullptr)
		std::fprintf(s_log, "O fr=%u vi=%u no picture yet, origin=%06x buf=%06x w=%u screen=%u\n", s_frame, s_vi, *REG.VI_ORIGIN & 0xFFFFFF,
			_pOrigin != nullptr ? _pOrigin->m_startAddress : 0, _pOrigin != nullptr ? _pOrigin->m_width : 0, VI.width);
	return true;
}

void FBSplit_NoteDropped(FrameBuffer * _pBuffer)
{
	if (s_runFrame >= 0 && _isMain(_pBuffer))
		s_ranFrames[s_runFrame % kMainFrames] = s_runFrame;
	_pBuffer->m_fbsStands = FBSplit_StandsRerun();
	if (_pBuffer->m_fbsStands) {
		// drawn again already: once more when the re-runs no longer reach it
		if (s_runFrame == s_heldStood)
			s_stoodShown = s_shownFrame;
		_pBuffer->m_fbsStandsFrame = s_runFrame;
		// it is the one its run before drew here, or a later one
		if (_pBuffer->m_fbsFrame >= s_runFrame)
			return;
		s_droppedFrom = s_droppedFrom < 0 ? s_runFrame : std::min(s_droppedFrom, s_runFrame);
	}
	_pBuffer->m_fbsFrame = s_runFrame;
	_pBuffer->m_fbsLost = true;
}

bool FBSplit_FullRerun()
{
	return s_fullRerun && s_inHidden;
}

u32 FBSplit_PictureSerial()
{
	return s_shownVi + s_rerunSerial;
}

int FBSplit_TakeRedrawFrame(int _oldest)
{
	_checkScans();
	// what a skipped list made new: its first frame's own pictures are kept, or the buffers' pictures are redrawn too
	const int asked = s_redo ? -1 : s_usesAsk;
	const bool exact = asked >= 0 && (s_redrawFrom < 0 || asked <= s_redrawFrom) && s_keepFrom >= 0 && s_keepFrom <= asked &&
		s_runFrame - asked < kKeepFrames;
	s_usesAsk = -1;
	if (asked >= 0)
		s_redrawFrom = s_redrawFrom < 0 ? asked : std::min(s_redrawFrom, asked);
	const int from = s_redrawFrom;
	s_askedFrom = from;
	// a held picture waits for the game's next one, while it can still be drawn again
	const int held = s_heldOver && s_heldFrom < _oldest ? -1 : s_heldDue || s_heldFrom <= _oldest ? s_heldFrom : -1;
	if (s_heldOver && held >= 0)
		s_overAsked = held;
	s_heldOver = false;
	s_redrawFrom = s_heldFrom = -1;
	if ((from < 0 && held < 0) || !FBSplit_Private())
		return -1;
	s_showAgain = s_showAgain || held >= 0;
	s_heldAsked = s_heldAsked || held >= 0;
	if (held >= 0) {
		s_heldStood = held;
		s_stoodShown = -1;
	}
	s_heldRedo = from < 0;
	s_redo = true;
	s_rerunStarted = false;
	return from < 0 ? held : (exact ? from : std::max(0, from - kLeadFrames));
}

void FBSplit_NoteShownBuffer(const FrameBuffer * _pBuffer)
{
	s_heldOver = false;
	// the game has stopped at another picture than the wrong guess shown: that is drawn again once, at the latest while
	// its state is still there, but in the buffer shown only when the guess may go (_guessGone)
	const int over = _pBuffer == nullptr || s_inHidden || !_standsOn() || !FBSplit_Private() ? -1 : _lastBeforeGuess(0);
	if (over >= 0 && over != s_overAsked && _pBuffer->m_fbsFrame > over && !(_pBuffer->m_fbsStands && _pBuffer->m_fbsStandsFrame == over) &&
		(_lastBeforeGuess(kStopFrames) >= 0 || _pBuffer->m_fbsStandsFrame != over)) {
		s_heldFrom = over;
		s_heldId = _pBuffer->m_lmId;
		s_heldDue = _lastBeforeGuess(kStopFrames) >= 0;
		s_heldOver = true;
		return;
	}
	const bool stands = _pBuffer != nullptr && _pBuffer->m_fbsStands && _standsOn();
	if (_pBuffer == nullptr || (!stands && (!_pBuffer->m_fbsLost || s_droppedFrom < 0)) || s_inHidden || s_runFrame < 0 ||
		!FBSplit_Private() || frameBufferList().fbsDrewMain(s_runFrame))
		return;
	const bool again = stands && (_pBuffer->m_fbsStandsFrame != s_heldStood || (s_stoodShown >= 0 && s_stoodShown + 1 < s_runFrame));
	if (s_heldAsked && !again)
		return;
	const int last = _lastMainDraw(s_runFrame);
	s_heldId = _pBuffer->m_lmId;
	s_heldFrom = stands ? _pBuffer->m_fbsStandsFrame : _pBuffer->m_fbsFrame >= 0 ? _pBuffer->m_fbsFrame : s_droppedFrom;
	s_heldDue = last < 0 || s_runFrame - last >= _drawInterval(last) + (stands && _standsWhole(*_pBuffer) ? 1 : 0) || s_runFrame - s_heldFrom >= kKeepFrames;
	// the game has drawn a newer one since and shows that next
	if (stands && !s_heldDue && _pBuffer->m_fbsStandsFrame < last)
		s_heldFrom = -1;
	if (s_log != nullptr)
		std::fprintf(s_log, "H frame=%d buf=%06x from=%d due=%d\n", s_runFrame, _pBuffer->m_startAddress, s_heldFrom, s_heldDue ? 1 : 0);
}

bool FBSplit_TakeShowAgain()
{
	const bool again = s_showAgain;
	s_showAgain = false;
	return again;
}

void FBSplit_RedrawNotRun()
{
	if (!s_redo)
		return;
	s_redo = s_heldRedo = s_heldAsked = s_showAgain = false;
	// it is still wanted, unless its frames are too old by now
	if (s_askedFrom >= 0 && s_runFrame - s_askedFrom < static_cast<int>(kRunFrames))
		s_redrawFrom = s_askedFrom;
}

// the pictures before the draws are kept from here on
static void _keepPictures()
{
	if (g_fbSplitWatchDraws || (s_inHidden && !s_fullRerun))
		return;
	g_fbSplitWatchDraws = true;
	if (s_keepFrom < 0)
		s_keepFrom = s_runFrame;
}

void FBSplit_BeforeDraws(FrameBuffer * _pBuffer, bool _new)
{
	if (_pBuffer == nullptr || g_fbSplitDrop || s_hiddenRun || s_runFrame < 0 || _pBuffer->m_fbsFrame == s_runFrame)
		return;
	if (!g_fbLight && FBSplit_Active() && _onScreen(_pBuffer->m_startAddress, _pBuffer->m_width, _pBuffer->m_size)) {
		if (!s_inHidden && (s_runFrame != s_pieceFrame || _pBuffer->m_startAddress != s_pieceAddress)) {
			s_pieceMoves = _pBuffer->m_startAddress == s_pieceAddress || s_runFrame - s_pieceFrame > kPieceFrames ? 0 : s_pieceMoves + 1;
			s_pieceAddress = _pBuffer->m_startAddress;
			s_pieceFrame = s_runFrame;
		}
		if (_drawsPieces()) {
			s_mainRead = std::max(s_mainRead, s_runFrame);
			_keepPictures();
		}
	}
	if (g_fbSplitWatchDraws && _pBuffer->m_fbsKeptFrame != s_runFrame) {
		_pBuffer->m_fbsKeptFrame = s_runFrame;
		FBRewind_Keep(*_pBuffer, s_runFrame, _new);
	}
	// A new picture replaces what was lost. It is no new one when the last frame drew into the buffer too and the
	// VI has not come to it
	const u32 origin = *REG.VI_ORIGIN & 0xFFFFFF;
	if (_pBuffer->m_fbsFrame != s_runFrame - 1 || (origin >= _pBuffer->m_startAddress && origin <= _pBuffer->m_endAddress))
		_pBuffer->m_fbsLost = false;
	if (!_pBuffer->m_fbsLost)
		_pBuffer->m_fbsStands = false;
}

void FBSplit_BeforeDepth(bool _clear)
{
	const FrameBuffer * pUser = frameBufferList().getCurrent();
	DepthBuffer * pDepth = pUser != nullptr ? pUser->m_pDepthBuffer : nullptr;
	if (pDepth == nullptr || s_runFrame < 0 || pDepth->m_fbsFrame == s_runFrame || (!_clear && !_usesDepth()))
		return;
	FBRewind_KeepDepth(*pDepth, *pUser, s_runFrame, _clear);
}

void FBSplit_NoteMainRead(const FrameBuffer & _src, u32 _framesBack)
{
	if (s_runFrame < 0 || !FBSplit_Active() || !_isMain(&_src))
		return;
	if (s_log != nullptr) {
		const FrameBuffer * pDst = frameBufferList().getCurrent();
		std::fprintf(s_log, "M frame=%d src=%06x lost=%d dst=%06x\n", s_runFrame, _src.m_startAddress, _src.m_fbsLost ? 1 : 0,
			pDst != nullptr ? pDst->m_startAddress : 0);
	}
	s_mainRead = std::max(s_mainRead, s_runFrame - (s_inHidden ? 0 : static_cast<int>(_framesBack)));
	// this frame may draw over the picture next
	_keepPictures();
	// a copy only a skipped re-run frame made, or a list that is never skipped took a picture there
	const int of = s_runFrame - (s_inHidden ? 0 : static_cast<int>(_framesBack));
	if (!s_redo && of >= 0 && s_stoodFrames[of % kMainFrames] == of) {
		s_redrawFrom = s_redrawFrom >= 0 ? std::min(s_redrawFrom, of) : of;
		return;
	}
	// taken from a picture a re-run did not draw: the frames since are run once more (FBSplit_TakeRedrawFrame)
	if (s_redo || s_droppedFrom < 0 || (!_src.m_fbsLost && !(s_inHidden && !s_fullRerun)))
		return;
	// an earlier re-run than the last one may have dropped them
	const int from = _src.m_fbsLost && _src.m_fbsFrame >= 0 ? std::min(s_droppedFrom, _src.m_fbsFrame) : s_droppedFrom;
	s_redrawFrom = s_redrawFrom >= 0 ? std::min(s_redrawFrom, from) : from;
}

void FBSplit_NoteBufferRead()
{
	const FrameBuffer * pDst = frameBufferList().getCurrent();
	if (s_runFrame < 0 || pDst == nullptr || !FBSplit_Active())
		return;
	const FrameBuffer * pSrc[2] = { _tileBuffer(0), _tileBuffer(1) };
	const u32 key[4] = { FBSplit_CallSerial(), pDst->m_lmId, pSrc[0] != nullptr ? pSrc[0]->m_lmId : 0, pSrc[1] != nullptr ? pSrc[1]->m_lmId : 0 };
	if (std::memcmp(key, s_lastRead, sizeof(key)) == 0)
		return;
	std::memcpy(s_lastRead, key, sizeof(key));
	for (const FrameBuffer * p : pSrc)
		if (p != nullptr && p != pDst)
			FBSplit_NoteMainRead(*p, 0);
}

// an off-screen draw used the depth of this clear
static void _noteUsed(const OpenClear & _o)
{
	FrameRecord & r = _record(_o.frame);
	if (r.frame == _o.frame)
		r.clearsUsed |= _o.bits;
}

bool FBSplit_LeaveOutDepthClear()
{
	s_clearLeftOut = false;
	if (s_runFrame < 0 || !FBSplit_Active())
		return false;
	const u32 index = s_runList < 8 && s_listClears < 8 ? s_runList * 8 + s_listClears : 64;
	const u64 bit = index < 64 ? u64(1) << index : 0;
	++s_listClears;
	const u32 address = gDP.colorImage.address;
	FrameRecord & r = _record(s_runFrame);
	if (s_runKnown) {
		// (the re-run may have other clears than the first run: only the same one is left out)
		s_clearLeftOut = s_hiddenRun && (r.clears & bit) != 0 && (r.clearsUsed & bit) == 0 && r.clearAddress[index] == address;
		if (s_clearLeftOut) {
			g_fbSplitClearOwed = true;
			s_owedAddress = address;
			s_owedBit = bit;
		} else if (address == s_owedAddress)
			g_fbSplitClearOwed = false;
		return s_clearLeftOut;
	}
	if (index < 64)
		r.clearAddress[index] = address;
	OpenClear * pOpen = nullptr;
	for (u32 i = 0; i < s_numOpen; ++i)
		if (s_openClears[i].address == address)
			pOpen = &s_openClears[i];
	if (pOpen == nullptr && s_numOpen < kOpenClears) {
		pOpen = &s_openClears[s_numOpen++];
		pOpen->frame = -1;
	}
	if (pOpen == nullptr) {
		// the oldest one goes if it is an earlier frame's, and a re-run repeats it
		pOpen = std::min_element(s_openClears, s_openClears + kOpenClears,
			[](const OpenClear & _a, const OpenClear & _b) { return _a.frame < _b.frame; });
		if (pOpen->frame == s_runFrame)
			return false;	// not recorded, so a re-run repeats it
		_noteUsed(*pOpen);
		pOpen->frame = -1;
	}
	OpenClear & o = *pOpen;
	if (o.frame != s_runFrame)
		o = { address, s_runFrame, 0, false, false };
	if (o.done)
		o.bits = 0;
	o.done = false;
	o.bits |= bit;
	o.depth = o.depth || address == gDP.depthImageAddress;
	if (o.depth)
		r.clears |= bit;
	return false;
}

void FBSplit_OnDepthImage(u32 _address)
{
	if (s_runKnown || s_runFrame < 0)
		return;
	for (u32 i = 0; i < s_numOpen; ++i) {
		OpenClear & o = s_openClears[i];
		if (o.address == _address && o.frame == s_runFrame && !o.depth) {
			o.depth = true;
			_record(s_runFrame).clears |= o.bits;
		}
	}
}

bool FBSplit_DepthClearLeftOut()
{
	return s_clearLeftOut;
}

void FBSplit_NoteDepthUse()
{
	if (!_usesDepth())
		return;
	for (u32 i = 0; i < s_numOpen; ++i) {
		if (s_openClears[i].address == gDP.depthImageAddress)
			_noteUsed(s_openClears[i]);
	}
}

void FBSplit_MakeOwedDepthClear()
{
	if (!_usesDepth() || gDP.depthImageAddress != s_owedAddress)
		return;
	g_fbSplitClearOwed = false;
	_record(s_runFrame).clearsUsed |= s_owedBit;
	dwnd().getDrawer().clearDepthBuffer();
}

void FBSplit_BeginHiddenRun()
{
	s_hiddenRun = true;
	g_fbSplitDrop = _drops(gDP.colorImage.address, gDP.colorImage.width, gDP.colorImage.size);
}

void FBSplit_EndList()
{
	if (s_hiddenRun)
		frameBufferList().fbsHiddenRunEnd();
	s_hiddenRun = false;
	g_fbSplitDrop = false;
	_noteMainDraw();
	_nextList();
}

bool FBSplit_InHiddenRun()
{
	return s_hiddenRun;
}

void FBSplit_OnColorImage(u32 _address, u32 _width, u32 _size)
{
	if (s_hiddenRun)
		g_fbSplitDrop = _drops(_address, _width, _size);
	// the depth of the last clears: do draws into a buffer that is not a main one use it (FBSplit_NoteDepthUse)
	if (!s_runKnown)
		for (u32 i = 0; i < s_numOpen; ++i)
			s_openClears[i].done = s_openClears[i].done || s_openClears[i].address != _address;
	_watchDepth(_address, _width, _size);
}

namespace {
// Early presentation: the colour image at the last full sync of a shown list,
// and per main buffer the sequence number of its last finish.
// whole: seq of the last one that made a whole picture there (_tasksComplete)
struct Finished { u32 address, width, size, seq, vi; bool readAfter; int frame; bool gone; u32 whole; };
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
// drew into it are counted until the VI points at it: one cycle. A list may be the first to see the VI there: a fast
// game draws its next picture into the buffer on the screen, and that is the next cycle. When a second screen update
// finds the buffer on the screen drawn into, the game draws nowhere else: every update ends a cycle.
// Early presentation takes a buffer only once its count reached s_tasksPerFrame. That is raised at once by a longer
// cycle; after kTaskLowCycles shorter ones in a row it is lowered to the largest count that two of the last
// kTaskCycles cycles reached.
// Lists before a break are no part of the picture after it (a game that stops may leave some in a buffer it never
// shows): the buffer's count starts again. The lists of one picture come within an update of each other. If a game
// takes longer, its picture is only shown later, at the VI origin. When nothing at all was drawn for that long, a new
// picture starts with the most lists one of the last cycles took, whatever was added up before the break.
// A game with three buffers may pass over a picture when the next one is ready as well. The VI never points at it: its
// cycle ends when lists come back to the buffer after they drew into two others.
// vi: the shown screen update of the last list; run: numbers the lists, one number for those in a row into one buffer
struct TaskCount { u32 address, tasks, vi, run; };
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
u32 s_taskOrigin = 0;		// the VI origin when a cycle ended last
bool s_taskHere = false;	// lists drew into the buffer there since the last screen update
u32 s_taskHereVis = 0;		// screen updates that found it so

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

// Even steps (_evenSteps): the game's own swaps come every n screen updates, but its drawing may end just before a
// screen update or just after it. For each of the last pictures: was it finished n - 1 or n + 1 updates after the one
// before? Many of those turn the waiting on, few turn it off.
const u32 kSwapSame = 6;		// so many of the last kSwapSteps swaps came n after the one before, the last too
const u32 kUnevenOn = 8, kUnevenOff = 4;
struct FinishSteps {
	std::bitset<64> uneven;
	u32 address, vi;		// the last picture finished
	bool wait;
};
FinishSteps s_finishSteps = {};

struct TaskSnap {
	u32 shownVi;
	bool valid;
	TaskCount counts[kOrigins];
	TaskCount countsNew[kTaskNew];
	TaskStall stall;
	FinishSteps steps;
	u32 tasksPerFrame, lowCycles, cyclePos, cycles[kTaskCycles], origin, hereVis;
};
TaskSnap s_taskSnaps[kTaskSnaps] = {};
struct TaskEvent { u32 address, origin; bool frameEnd, main; };
const u32 kTaskEvents = 256;
struct TaskRerun {
	bool active = false;
	bool lost = false;		// too many events: the counts stay as they are
	int from = 0;			// the first of its frames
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
			VI_PictureWidth() << ((*REG.VI_STATUS & 3) == 3 ? 2 : 1);
		for (u32 i = 0; i < kOrigins && c == nullptr; ++i)
			if (s_taskCount[i].address != 0 && s_taskCount[i].tasks != 0 && s_taskCount[i].address <= origin &&
				origin - s_taskCount[i].address < 16 * stride)
				c = &s_taskCount[i];
	}
	return c;
}

// the screen updates from one swap of the game to the next, 0: not regular, or it has stopped
u32 _swapInterval()
{
	const u32 step = s_swapSteps[(s_swapPos + kSwapSteps - 1) % kSwapSteps];
	if (step < 2 || s_shownVi - s_lastSwap > step + 1)
		return 0;
	return std::count(s_swapSteps, s_swapSteps + kSwapSteps, step) >= static_cast<int>(kSwapSame) ? step : 0;
}

// a whole picture is in the main buffer at _address, at the shown screen update _vi
void _finishStep(u32 _address, u32 _vi)
{
	FinishSteps & f = s_finishSteps;
	if (_address == f.address)
		return;
	const u32 n = _swapInterval(), step = _vi - f.vi;
	f.uneven <<= 1;
	f.uneven[0] = n != 0 && (step + 1 == n || step == n + 1);
	f.address = _address;
	f.vi = _vi;
	f.wait = f.uneven.count() >= (f.wait ? kUnevenOff : kUnevenOn);
}

void _taskCycleCount(u32 _tasks);

// a list more in a main buffer, at the shown screen update _vi: a longer cycle raises the count at once
void _taskList(TaskCount & _count, u32 _vi)
{
	u32 newest = 0, others = 0;
	for (const TaskCount & c : s_taskCount) {
		newest = std::max(newest, c.run);
		others += c.run > _count.run ? 1 : 0;
	}
	if (others >= 2 && _count.tasks != 0) {
		_taskCycleCount(_count.tasks);
		_count.tasks = 0;
	}
	if (others != 0 || newest == 0)
		_count.run = newest + 1;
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
	if (++_count.tasks >= s_tasksPerFrame)
		_finishStep(_count.address, _vi);
	if (_count.tasks <= s_tasksPerFrame || s_unpaced)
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

// the cycle of the buffer at the VI origin ends, at the shown screen update _vi
void _taskEnd(u32 _viOrigin, u32 _vi)
{
	TaskCount * c = _taskSlotAtOrigin(_viOrigin);
	if (c == nullptr || c->tasks == 0)
		return;
	const u32 tasks = c->tasks;
	c->tasks = 0;
	_stallEnd(_vi);
	_taskCycleCount(tasks);
}

// the VI went to another buffer
void _taskSwap(u32 _viOrigin, u32 _vi)
{
	if (_samePicture(_viOrigin & 0xFFFFFF, s_taskOrigin))
		return;
	s_taskOrigin = _viOrigin & 0xFFFFFF;
	s_taskHere = false;
	s_taskHereVis = 0;
	_taskEnd(_viOrigin, _vi);
}

// a list drew into the main buffer at _address while the VI was at _viOrigin
void _taskMainList(u32 _address, u32 _viOrigin, u32 _vi)
{
	_taskSwap(_viOrigin, _vi);
	TaskCount * c = _taskSlot(_address, true);
	s_taskHere = s_taskHere || c == _taskSlotAtOrigin(_viOrigin);
	_taskList(*c, _vi);
}

void _taskUpdate(u32 _viOrigin, u32 _vi)
{
	_taskSwap(_viOrigin, _vi);
	if (s_taskHere && ++s_taskHereVis >= 2)
		_taskEnd(_viOrigin, _vi);
	s_taskHere = false;
}

// once per screen update
void _taskCycle(u32 _viOrigin)
{
	_taskRerunApply();
	if (s_taskCycleVi == s_vi)
		return;
	s_taskCycleVi = s_vi;
	_taskUpdate(_viOrigin, s_shownVi);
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
	r.events[r.numEvents++] = { _address, *REG.VI_ORIGIN & 0xFFFFFF, _frameEnd, _main };
}

// keeps the counts as they are after the shown screen update _vi
void _taskKeep(u32 _vi)
{
	TaskSnap & sn = s_taskSnaps[_vi % kTaskSnaps];
	sn.shownVi = _vi;
	sn.valid = true;
	std::memcpy(sn.counts, s_taskCount, sizeof(s_taskCount));
	std::memcpy(sn.countsNew, s_taskNew, sizeof(s_taskNew));
	sn.stall = s_taskStall;
	sn.steps = s_finishSteps;
	sn.tasksPerFrame = s_tasksPerFrame;
	sn.lowCycles = s_taskLowCycles;
	sn.cyclePos = s_taskCyclePos;
	std::memcpy(sn.cycles, s_taskCycles, sizeof(s_taskCycles));
	sn.origin = s_taskOrigin;
	sn.hereVis = s_taskHereVis;
}

// the first shown work after a run of hidden frames: rewind the counts to the frame the rollback loaded and
// count the hidden frames' lists and cycles into them. The next rollback may load one of these frames, so they
// replace what was kept of the first run.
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
	s_finishSteps = sn.steps;
	s_tasksPerFrame = sn.tasksPerFrame;
	s_taskLowCycles = sn.lowCycles;
	s_taskCyclePos = sn.cyclePos;
	std::memcpy(s_taskCycles, sn.cycles, sizeof(s_taskCycles));
	s_taskOrigin = sn.origin;
	s_taskHereVis = sn.hereVis;
	s_taskHere = false;
	u32 vi = at;
	for (u32 i = 0; i < r.numEvents; ++i) {
		const TaskEvent & e = r.events[i];
		if (e.frameEnd) {
			_taskUpdate(e.origin, vi);
			_taskKeep(++vi);
		} else if (e.main)
			_taskMainList(e.address, e.origin, vi);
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
		_taskRerunEvent(0, true);
	}
}

// the hidden frame that starts is _frame: when an older state was loaded again before a frame was shown, what the
// hidden frames from there on counted goes, so every frame counts once
static void _taskRerunFrame(int _frame)
{
	TaskRerun & r = s_taskRerun;
	if (!r.active)
		return;
	if (r.frames == 0 || _frame <= r.from) {
		r.from = _frame;
		r.frames = r.numEvents = 0;
		r.lost = false;
		return;
	}
	const u32 keep = static_cast<u32>(_frame - r.from);
	if (keep >= r.frames)
		return;
	u32 ends = 0, i = 0;
	while (i < r.numEvents && ends < keep)
		ends += r.events[i++].frameEnd ? 1 : 0;
	r.numEvents = i;
	r.frames = keep;
}

void FBSplit_TaskHiddenSkipped()
{
	_nextList();
	// not scanned: it may have drawn
	if (!s_scanFresh && s_runFrame >= 0)
		s_ranFrames[s_runFrame % kMainFrames] = s_runFrame;
	// the main buffers it would have drawn into hold another picture
	for (u32 i = 0; s_scanFresh && i < s_scan.numTargets; ++i) {
		const Target & t = s_scan.t[i];
		FrameBuffer * p = t.main && !t.isZ && _draws(t) ? frameBufferList().getBuffer(t.address) : nullptr;
		if (p != nullptr)
			FBSplit_NoteDropped(p);
	}
	_noteMainDraw();
	if (s_scanFresh && !s_scan.unknown) {
		const Target & t = s_scan.t[s_scan.last];
		s_left = { true, t.address, t.width, t.size, t.format, s_scan.zimg };
	}
	// a hidden list skipped whole: the main buffers its full syncs finished, as a shown list counts them
	if (!s_inHidden || !s_scanFresh)
		return;
	for (u32 i = 0; i < s_scan.numSyncs; ++i)
		_taskRerunEvent(s_scan.syncs[i].address, false, s_scan.syncs[i].main);
}

void FBSplit_BeginList(bool _walked)
{
	const bool known = _walked && s_scanFresh && !s_scan.unknown;
	const bool draws = known && _draws(s_scan.t[0]);
	const bool left = s_left.on;
	// (a list that sets none and needs none leaves it to the next)
	if (!known || draws || s_scan.last != 0)
		s_left.on = false;
	if (!draws)
		return;
	if (left) {
		if (gDP.depthImageAddress != s_left.zimg)
			gDPSetDepthImageAt(s_left.zimg);
		gDPSetColorImageAt(s_left.format, s_left.size, s_left.width, s_left.address);
	} else if (!g_fbLight)
		FBSplit_BeforeDraws(frameBufferList().getCurrent());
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
	if (s_any.size < G_IM_SIZ_16b || s_any.width != VI_PictureWidth())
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

// the last frame the game drew, if only a wrong guess drew the newest finished picture (s_cand) and the game has
// drawn nothing since for longer than between its last pictures and than _wait frames, else -1
static int _lastBeforeGuess(int _wait)
{
	const int frame = s_cand.frame;
	if (frame < 0 || frame >= s_runFrame || s_runFrame - frame >= kMainFrames || s_ranFrames[frame % kMainFrames] == frame)
		return -1;
	const int last = _lastMainDraw(s_runFrame, s_ranFrames);
	return last < frame && last >= 0 && s_runFrame - last > std::max(_wait, _drawInterval(last, s_ranFrames)) ? last : -1;
}

static void _setFinished(const Finished & _finished)
{
	u32 slot = 0;
	for (u32 i = 0; i < kOrigins; ++i) {
		if (s_finished[i].address == _finished.address) {
			slot = i;
			break;
		}
		if (s_finished[i].seq < s_finished[slot].seq)
			slot = i;
	}
	s_finished[slot] = _finished;
}

void FBSplit_NoteFullSync()
{
	bool drawn = false;
	for (u32 i = 0; i < s_numDrawn; ++i)
		drawn = drawn || s_drawn[i] == gDP.colorImage.address;
	s_numDrawn = 0;
	if (g_fbLight) {
		const FrameBuffer * p = frameBufferList().getCurrent();
		if (!s_inHidden && p != nullptr) {
			s_cand = { p->m_startAddress, p->m_width, p->m_size, ++s_finishSeq, s_vi, false, s_runFrame, false };
			s_any = s_cand;
			_setFinished(s_cand);
		}
		return;
	}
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
	const u32 origin = *REG.VI_ORIGIN & 0xFFFFFF;
	if (FBSplit_Active()) {
		// catch-up (s_unpaced): the game swapped twice with no screen update between, or lists are skipped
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
	s_any = { address, gDP.colorImage.width, gDP.colorImage.size, 0, s_vi, false, s_runFrame, false };
	if (!FBSplit_IsMain(address, gDP.colorImage.width, gDP.colorImage.size)) {
		if (_screenSized(gDP.colorImage.width, gDP.colorImage.size))
			_taskNewList(address, s_shownVi);
		return;
	}
	s_cand = { address, gDP.colorImage.width, gDP.colorImage.size, ++s_finishSeq, s_vi, false, s_runFrame, false };
	_taskMainList(address, origin, s_shownVi);
	if (_tasksComplete(address))
		s_cand.whole = s_cand.seq;
	else
		for (const Finished & f : s_finished)
			if (f.address == address)
				s_cand.whole = f.whole;
	_setFinished(s_cand);
}

namespace {
// the buffer shown at the last screen update with a drawn picture, and the
// screen update and session frame (-1: none) its last draw was at
struct Shown { u32 address, drawVi, vi; int frame; };
Shown s_shown = {};
bool s_holdScreen = false;	// FBSplit_TakeHoldScreen

// the buffer still holds the picture drawn at the screen update _drawVi, or a re-run drew that frame's again
bool _stillHolds(const FrameBuffer & _b, u32 _drawVi, int _frame)
{
	return _b.m_fbsLastDrawVi == _drawVi || (_frame >= 0 && _b.m_fbsFrame == _frame && !_b.m_fbsLost);
}

void _noteShown(u32 _origin)
{
	const FrameBuffer * p = frameBufferList().findBuffer(_origin & 0xFFFFFF);
	if (p == nullptr || p->m_fbsLastDrawVi == 0)
		s_shown = {};
	else
		s_shown = { p->m_startAddress, p->m_fbsLastDrawVi, s_vi, p->m_fbsFrame };
}

// Only a wrong guess drew the newest finished picture, and the origin holds the last one the game did draw. Until
// the game has stopped the guess stays, as the game may only draw a frame later.
bool _guessGone(const FrameBuffer * _pOrigin)
{
	if (s_cand.gone)
		return true;
	const int last = _lastBeforeGuess(kStopFrames);
	if (last < 0)
		return false;
	s_cand.gone = _pOrigin->m_fbsFrame == last && !_pOrigin->m_fbsLost;
	return s_cand.gone;
}

// Never a step back: frame buffer emulation off always shows what lists drew
// last. If the picture chosen was drawn before the one shown at the last
// screen update, that one is shown again; when lists draw over it already, the
// screen stays as it is, unless the game went to another picture itself.
u32 _noStepBack(u32 _early, u32 _viOrigin)
{
	if (s_shown.address == 0 || s_shown.vi + 1 != s_vi)
		return _early;
	if (s_cand.gone && s_shown.address == s_cand.address && s_shown.drawVi == s_cand.vi)
		return _early;
	const FrameBuffer * pChosen = frameBufferList().findBuffer(_early != 0 ? _early : (_viOrigin & 0xFFFFFF));
	if (pChosen == nullptr || pChosen->m_fbsLastDrawVi == 0 || pChosen->m_fbsLastDrawVi >= s_shown.drawVi)
		return _early;
	FrameBuffer * pPrev = frameBufferList().findBuffer(s_shown.address);
	if (pPrev == nullptr || pPrev->m_startAddress != s_shown.address || pPrev->m_width != pChosen->m_width)
		return _early;
	if (!_stillHolds(*pPrev, s_shown.drawVi, s_shown.frame)) {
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
// origin's (_originSeq), as the origin of its buffer, or 0. _fresh: only one finished since the last screen update or
// in the one before
u32 _newestWhole(u32 _viOrigin, const FrameBuffer * _pOrigin, u32 _originSeq, bool _fresh = false)
{
	const Finished * pBest = nullptr;
	const FrameBuffer * pBuffer = nullptr;
	for (const Finished & f : s_finished) {
		if (f.address == 0 || f.address == s_cand.address || f.seq <= _originSeq || f.readAfter || (pBest != nullptr && f.seq < pBest->seq))
			continue;
		// drawn before the origin's, by lists that were not noted
		if (_originSeq == 0 && _pOrigin->m_fbsLastDrawVi >= f.vi)
			continue;
		if (_fresh && f.vi + 1 < s_vi)
			continue;
		// only a wrong guess drew it
		if (f.frame >= 0 && f.frame < s_runFrame && s_runFrame - f.frame < kMainFrames && s_ranFrames[f.frame % kMainFrames] != f.frame)
			continue;
		if (!FBSplit_IsMain(f.address, f.width, f.size) || !_tasksComplete(f.address))
			continue;
		const FrameBuffer * p = frameBufferList().findBuffer(f.address);
		if (p == nullptr || p->m_startAddress != f.address || p->m_width != _pOrigin->m_width || p->m_size != _pOrigin->m_size ||
			p->m_width != f.width || p->m_size != f.size || !_stillHolds(*p, f.vi, f.frame))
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
	if (s_cand.address == _pOrigin->m_startAddress) {
		// the origin is the newest, but the game may draw its next picture there already
		const u32 whole = s_cand.whole != 0 && s_cand.whole != s_cand.seq ? _newestWhole(_viOrigin, _pOrigin, s_cand.whole, true) : 0;
		s_earlyWhy = whole != 0 ? 'W' : 's';
		return whole;
	}
	if (_guessGone(_pOrigin))
		return no('g');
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

namespace {
// Even steps. While pictures are often finished at uneven times (s_finishSteps), one finished before the last one
// stood as long as between the game's own swaps waits: at most n - 1 updates, and never past the game's own swap to
// it. The first picture shown at the regular pace sets the beat, however short the one before stood. Otherwise a
// finished picture is shown at once.
u32 s_onScreen = 0;				// Finished::seq of the picture on the screen (0: not known)
u32 s_onScreenSince = 0;
u32 s_onScreenInterval = 0;		// _swapInterval when it came
Finished s_waiting = {};		// the picture that waits, seq 0: none
u32 s_waitingSince = 0;

// _early: the origin chosen (0: the VI's). The one to show; s_holdScreen: the picture waits
u32 _evenSteps(u32 _early, u32 _viOrigin, const FrameBuffer * _pOrigin)
{
	const FrameBuffer * p = _early != 0 ? frameBufferList().findBuffer(_early) : _pOrigin;
	if (p == nullptr || s_holdScreen)
		return _early;
	u32 seq = _finishedSeq(p->m_startAddress);
	// one that waits is not passed over for the next
	if (s_waiting.seq != 0 && s_waiting.seq < seq && s_waiting.seq > s_onScreen && _finishedSeq(s_waiting.address) == s_waiting.seq) {
		const FrameBuffer * q = frameBufferList().findBuffer(s_waiting.address);
		if (q != nullptr && q->m_startAddress == s_waiting.address && q->m_width == p->m_width && q->m_size == p->m_size &&
			_stillHolds(*q, s_waiting.vi, s_waiting.frame)) {
			p = q;
			seq = s_waiting.seq;
			_early = q == _pOrigin ? 0 : q->m_startAddress + ((_viOrigin & 0xFFFFFF) - _pOrigin->m_startAddress);
			s_earlyWhy = 'Q';
		}
	}
	if (seq != 0 && seq == s_onScreen)
		return _early;
	const u32 interval = _swapInterval();
	const u32 stood = s_shownVi - s_onScreenSince;
	if (seq != s_waiting.seq) {
		s_waiting = {};
		s_waitingSince = s_shownVi;
	}
	const u32 waited = s_shownVi - s_waitingSince;
	if (s_finishSteps.wait && interval >= 2 && interval == s_onScreenInterval && _early != 0 && seq != 0 &&
		s_shown.address != 0 && s_shown.vi + 1 == s_vi && waited + 1 < interval && stood < interval) {
		s_waiting = { p->m_startAddress, p->m_width, p->m_size, seq, p->m_fbsLastDrawVi, false, p->m_fbsFrame, false };
		s_holdScreen = true;
		return _early;
	}
	s_onScreen = seq;
	s_onScreenSince = s_shownVi;
	s_onScreenInterval = interval;
	s_waiting.seq = 0;
	return _early;
}
} // namespace

static bool _pictureWaits()
{
	const FrameBuffer * p = s_waiting.seq != 0 ? frameBufferList().findBuffer(s_waiting.address) : nullptr;
	return p != nullptr && p->m_startAddress == s_waiting.address && _finishedSeq(s_waiting.address) == s_waiting.seq &&
		!p->m_fbsLost && _stillHolds(*p, s_waiting.vi, s_waiting.frame);
}

// this screen update presents nothing (FBSplit_KeepScreen): the picture shown before is still there
static void _screenKept()
{
	if (s_shown.address != 0 && s_shown.vi + 1 == s_vi)
		s_shown.vi = s_vi;
}

u32 FBSplit_EarlyOrigin(u32 _viOrigin, const FrameBuffer * _pOrigin)
{
	s_earlyWhy = '-';
	s_holdScreen = false;
	if (!FBSplit_Active())
		return 0;
	_taskCycle(_viOrigin);
	u32 early = _earlyOrigin(_viOrigin, _pOrigin);
	if (_pOrigin != nullptr)
		early = _evenSteps(_noStepBack(early, _viOrigin), _viOrigin, _pOrigin);
	if (s_holdScreen) {
		s_shown.vi = s_vi;
		if (s_log != nullptr)
			std::fprintf(s_log, "O fr=%u vi=%u keep buf=%06x drawn=%u why=%c waits=%06x\n", s_frame, s_vi, s_shown.address, s_shown.drawVi, s_earlyWhy,
				s_waiting.seq != 0 ? s_waiting.address : 0);
	} else
		_noteShown(early != 0 ? early : _viOrigin);
	return early;
}

bool FBSplit_TakeHoldScreen(const FrameBuffer ** _pNext)
{
	const bool hold = s_holdScreen;
	s_holdScreen = false;
	*_pNext = hold && s_waiting.seq != 0 ? frameBufferList().findBuffer(s_waiting.address) : nullptr;
	return hold;
}

u32 FBSplit_NewestMain()
{
	// a picture drawn by several lists is shown only when whole, which the light path does not follow
	const bool whole = s_tasksPerFrame == 1 && s_cand.address != 0 && !s_cand.readAfter && s_cand.width == VI_PictureWidth() &&
		s_any.address == s_cand.address && _tasksComplete(s_cand.address);
	return whole ? s_cand.address : 0;
}

void FBSplit_LightStarted()
{
	s_numOpen = 0;
	FBSplit_ForgetKept();
	g_fbSplitWatchDraws = false;
	s_numDrawn = 0;
	g_fbSplitWatchDepth = false;
	s_standsRerun = false;
	_usesForget();
	if (s_runFrame >= 0)
		_record(s_runFrame).frame = -1;
}

void FBSplit_LightSkipped(bool _draws)
{
	_nextList();
	FrameBuffer * p = _draws ? frameBufferList().getCurrent() : nullptr;
	if (p == nullptr)
		return;
	p->m_fbsFrame = s_runFrame;
	p->m_fbsLost = true;
	_noteMainDraw();
}

u32 FBSplit_LightOrigin()
{
	const u32 origin = *REG.VI_ORIGIN & 0xFFFFFF;
	const FrameBuffer * pShown = frameBufferList().getCurrent();
	const FrameBuffer * pOrigin = frameBufferList().lightFind(origin);
	if (pShown == nullptr || pOrigin == nullptr)
		return 0;
	s_originOffsetPx = (origin - pOrigin->m_startAddress) << 1 >> pOrigin->m_size;
	s_originOffsetW = pOrigin->m_width;
	s_originOffsetSize = pOrigin->m_size;
	s_earlyWhy = 'L';
	const u32 early = pShown->m_startAddress + (origin - pOrigin->m_startAddress);
	_noteShown(early);
	return early;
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
	_endSession();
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
		_taskKeep(s_shownVi);
		frameBufferList().fbsLimit();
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
	frameBufferList().fbsTrimAside(s_runFrame - kKeepFrames);
}

u32 FBSplit_CallSerial()
{
	return s_callSerial;
}

bool FBSplit_SavedCopyBuffer(const FrameBuffer * _pBuffer)
{
	return FBSplit_Private() && _pBuffer != nullptr && !_pBuffer->m_isMainBuffer &&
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

const u8 * FBSplit_WrittenPages(const FrameBuffer * _pBuffer, u32 _since)
{
	if (g_rmgkPagesWrittenSince == nullptr || _since == 0 || _pBuffer->m_endAddress < _pBuffer->m_startAddress)
		return nullptr;
	// one query of the whole buffer per list (the CPU does not run during one)
	const u32 first = _pBuffer->m_startAddress >> 12;
	const u32 count = (_pBuffer->m_endAddress >> 12) - first + 1;
	if (count > 512)
		return nullptr;
	if (_pBuffer->m_fbsStaleSerial != s_callSerial || _pBuffer->m_fbsStaleSince != _since ||
		_pBuffer->m_fbsStalePages.size() != count) {
		_pBuffer->m_fbsStalePages.assign(count, 0);
		_pBuffer->m_fbsStaleKnown = g_rmgkPagesWrittenSince(first, count, _since, _pBuffer->m_fbsStalePages.data()) != 0;
		if (!_pBuffer->m_fbsStaleKnown)
			_pBuffer->m_fbsStalePages.assign(count, 0);
		_pBuffer->m_fbsStaleSerial = s_callSerial;
		_pBuffer->m_fbsStaleSince = _since;
	}
	return _pBuffer->m_fbsStaleKnown ? _pBuffer->m_fbsStalePages.data() : nullptr;
}

// _whole: only pages that lie in the buffer as a whole count
static bool _loadWritten(const FrameBuffer * _pBuffer, u32 _address, u32 _bytes, u32 _since, bool _whole)
{
	if (_bytes == 0 || g_rmgkPagesWrittenSince == nullptr)
		return false;
	const u32 start = std::max(_address, _pBuffer->m_startAddress);
	const u32 end = std::min(_address + _bytes - 1, _pBuffer->m_endAddress);
	if (end < start)
		return false;
	const u32 first = _pBuffer->m_startAddress >> 12;
	const u32 count = (_pBuffer->m_endAddress >> 12) - first + 1;
	const u8 * pages = FBSplit_WrittenPages(_pBuffer, _since);
	if (pages == nullptr)
		return false;
	u32 written = 0;
	for (u32 p = (start >> 12) - first; p <= (end >> 12) - first && p < count; ++p)
		if (!_whole || (((first + p) << 12) >= _pBuffer->m_startAddress && ((first + p) << 12) + 0xFFF <= _pBuffer->m_endAddress))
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

bool FBSplit_StaleTexture(const FrameBuffer * _pBuffer, u32 _address, u32 _bytes)
{
	return _loadWritten(_pBuffer, _address, _bytes, _pBuffer->m_fbsDrawnStamp, false);
}

bool FBSplit_AsideStale(const FrameBuffer * _pBuffer, u32 _address, u32 _bytes)
{
	return _pBuffer->m_fbsPicStamp != 0 && _loadWritten(_pBuffer, _address, _bytes, _pBuffer->m_fbsPicStamp, true);
}

bool FBSplit_IdleMainStale(const FrameBuffer * _pBuffer, u32 _address, u32 _bytes)
{
	return _pBuffer->m_fbsPicStamp != 0 && _pBuffer->m_fbsLastDrawShown + kIdleFrames < s_shownVi &&
		!_originSince(_pBuffer->m_startAddress, _pBuffer->m_width, _pBuffer->m_size, kIdleFrames) &&
		_loadWritten(_pBuffer, _address, _bytes, _pBuffer->m_fbsPicStamp, true);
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

int FBSplit_StoreGateMode()
{
	if (s_storeGate)
		return FBSplit_StoreGateIni() ? 1 : 0;
	// asked once per session, which may start on the light path
	return FBSplit_Lock() && g_rmgkLockTakeDraws != nullptr && g_rmgkLockStoreOn != nullptr ? 2 : 0;
}

// The core's draw records (RDRAM offset, bytes), taken and drawn: each buffer gets the pixels the records
// touch, from RDRAM (through the lock view), over its picture at full alpha. The chip's later drawing covers
// what it really covers. Records outside every buffer are dropped (the core journals inside listed buffers).
void FBSplit_TakeDraws()
{
	const bool last = !s_storeGate && FBSplit_Lock() && g_rmgkLockStoreOn != nullptr && g_rmgkLockStoreOn() == 2;
	if (!last && !FBSplit_StoreGate())
		return;
	static std::vector<unsigned int> recs;
	static std::vector<u32> addrs;
	if (recs.size() < 2 * 4096)
		recs.resize(2 * 4096);
	for (int pass = 0; pass < 64; ++pass) {
		const int n = g_rmgkLockTakeDraws(recs.data(), 4096);
		if (n <= 0)
			return;
		if (last) {
			FBLight_NoteUse();
			FBLight_Wake("cpudraw");
			if (!FBSplit_Active())
				return;
		}
		FrameBuffer * pCur = nullptr;
		addrs.clear();
		const auto flush = [&]() {
			if (pCur != nullptr && !addrs.empty()) {
				std::sort(addrs.begin(), addrs.end());
				addrs.erase(std::unique(addrs.begin(), addrs.end()), addrs.end());
				RDRAMtoColorBuffer::get().copyCpuDraw(pCur, addrs);
				pCur->m_fbsCpuDrew = s_frame + 1;	// the core reports its writes after this screen update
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
