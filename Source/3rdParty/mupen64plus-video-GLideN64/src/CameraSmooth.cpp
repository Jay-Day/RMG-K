// RMG-K: Smash 64 camera smoothing after rollbacks, for Super Smash Bros. (U),
// Smash Remix and the Japanese release. Drawing only: the game's camera is
// read from RDRAM and never written.
//
// Who turns it on. The app's "Smash 64 camera smoothing" setting (Settings,
// Netplay, Enhancements) calls RmgkSetCameraSmooth(1 or 0) when emulation
// starts and when the setting is saved; the app only sends 1 for ROMs with
// the SSB64 header (game ID ?AL?).
//
// Which matrix. In VS battle, the game loads its main camera as one
// G_MTX_PROJECTION|G_MTX_LOAD matrix, M = View * Persp
// (gmCameraLookAtFuncMatrix), and keeps the float copy in gGMCameraMatrix. A
// loaded matrix is the main camera only if it equals that float copy (within
// the fixed-point step) and View(eye, at, up) of the camera object explains it
// (View^-1 * M has the shape of a perspective matrix). Then it is replaced by
// C * M with C = View(eye + e_eye, at + e_at, up) * View^-1: the same
// perspective seen from the presented eye/at.
//
// The offset e = presented - true. Every frame a rollback re-simulates runs
// with RSP_SetSkipHiddenRendering(true); its display list is skipped, but the
// camera it would draw is read first. At the next shown display list, the jolt
// is j = (true camera shown last time) - (re-simulated camera of that frame),
// and e += j: the presented camera is then exactly the camera shown last, i.e.
// frozen during the re-simulation. Before each shown frame is drawn, e takes
// one step of the game's own camera easing (src/gm/gmcamera.c in the SSB64
// decompilation), using this frame's target_dist and focus angle from RDRAM:
//   e_at  <- e_at * (1 - s)                      s: func_ovl2_8010C4D0
//   e_eye <- 0.9 e_eye + 0.1 (tgt(at_C + e_at) - tgt(at_C))
// with tgt(at) = at + target_dist * angle(at) (the eye's goal,
// func_ovl2_8010C5C0) and the quake velocity term. So the picture is the one
// the game would draw if its camera's eye and focal point had been frozen
// while the rollback re-simulated, then released to ease back with the game's
// camera code. All of this is plugin memory; RDRAM is only read.
//
// The game itself reads the camera for gameplay (Star KO, the Star item, Link's
// boomerang), which is why this never writes it. With frame buffer emulation
// on it does nothing: copies to RDRAM would put the presented picture in RAM.
// The light path (FrameBufferLight.h) draws as with it off and never writes
// RDRAM. A frame it draws again after a rollback is drawn from the presented
// camera it was shown with.

#include <atomic>
#include <cmath>
#include <cstring>

#include "CameraSmooth.h"
#include "FrameBufferLight.h"
#include "FrameBufferSplit.h"
#include "Config.h"
#include "Log.h"
#include "N64.h"

namespace {

// --- addresses -----------------------------------------------------------------
// The game's globals and camera routines. Super Smash Bros. (U): decomp
// symbols_us.txt; Smash Remix keeps them. The Japanese release has the same
// code and struct layouts at other addresses (see kAddrsJP).
struct Addrs {
	u32 sceneCurrent;		// u8 gSCManagerSceneData.scene_curr
	u32 battleState;		// SCBattleState * gSCManagerBattleState
	u32 cameraGObj;			// GObj * gGMCameraGObj
	u32 pauseEyeY;			// f32 gGMCameraPauseCameraEyeY
	u32 pauseEyeX;			// f32 gGMCameraPauseCameraEyeX
	u32 cameraMatrix;		// Mtx44f gGMCameraMatrix (View * Persp)
	u32 cameraFunc;			// void (*gGMCameraStruct.func_camera)(GObj *) (+0x0C)
	u32 cameraTargetDist;	// f32 gGMCameraStruct.target_dist (+0x10)
	u32 cameraVelAt;		// Vec3f gGMCameraStruct.vel_at (+0x14)
	u32 groundData;			// MPGroundData * gMPCollisionGroundData
	u32 sinTable;			// f32 dLBCommonSinLookup[0x400] (lbCommonSin/Cos)
	u32 zebesAcidCurr;		// f32 gGRCommonStruct.zebes.acid_level_curr (+0x0C)
	u32 zebesAcidStep;		// f32 gGRCommonStruct.zebes.acid_level_step (+0x10)
	u32 zebesAcidStatus;	// u8 gGRCommonStruct.zebes.acid_status (+0x16)
	// the camera update routines the plugin models (gmcamera.c)
	u32 funcDefault;		// gmCameraDefaultFuncCamera
	u32 funcInishie;		// gmCameraInishieFuncCamera
	u32 funcZebes;			// gmCameraZebesFuncCamera
};

const Addrs kAddrsUS = {
	0x800A4AD0, 0x800A50E8,
	0x80131460, 0x80131464, 0x80131468, 0x80131470,
	0x801314BC, 0x801314C0, 0x801314C4,		// gGMCameraStruct at 0x801314B0
	0x80131300, 0x800D4CA0,
	0x801313FC, 0x80131400, 0x80131406,		// gGRCommonStruct at 0x801313F0
	0x8010C734, 0x8010CB48, 0x8010C8C4,
};

// Nintendo All-Star! Dairantou Smash Brothers (J). The decomp builds the
// Japanese ROM from the same gmcamera.c, scmanager.c, lbcommon.c and grzebes.c
// (no region differences), so only the addresses move. Each one was read from
// the Japanese ROM: the functions that use it were found there with their
// relocated fields masked, and their %hi/%lo pairs give its address; every
// global gets the same address from all of them (e.g. func_camera from
// gmCameraRunFuncCamera, gmCameraSetStatus and gmCameraMakeDefaultCamera), the
// routines also from dGMCameraFuncList (0x8012C764), the sine table also from
// its contents. The constants the model copies are the same bytes there.
const Addrs kAddrsJP = {
	0x800A2A90, 0x800A30A8,
	0x8012EFF0, 0x8012EFF4, 0x8012EFF8, 0x8012F000,
	0x8012F04C, 0x8012F050, 0x8012F054,		// gGMCameraStruct at 0x8012F040
	0x8012EE90, 0x800D2B50,
	0x8012EF8C, 0x8012EF90, 0x8012EF96,		// gGRCommonStruct at 0x8012EF80
	0x8010A344, 0x8010A758, 0x8010A4D4,
};

// The table for the loaded ROM, or null. Smash Remix and Super Smash Bros. (U)
// set GLideN64's Smash ROM flag (RSP.cpp), the Japanese release its own one:
// the other user of the Smash flag, FrameBufferTransitions.cpp, reads US
// addresses only.
const Addrs * romAddrs()
{
	if ((config.generalEmulation.hacks & hack_SmashTransitions) != 0)
		return &kAddrsUS;
	if ((config.generalEmulation.hacks & hack_SmashCameraJP) != 0)
		return &kAddrsJP;
	return nullptr;
}

// Values that do not move between releases.
const u32 kGameStatus = 0x11;			// u8 SCBattleState.game_status
const u8 kSceneVSBattle = 0x16;			// nSCKindVSBattle (the US-only nSCKindStartup comes after it)
const u8 kGameStatusGo = 1;
const u32 kGroundLightAngleZ = 0x68;	// f32 MPGroundData.light_angle.z (light_angle at +0x60)
const u8 kZebesAcidRise = 3;			// nGRZebesAcidStatusRise
const u32 kGObjKind = 0x0F;				// u8 GObj.obj_kind, 3 = CObj
const u32 kGObjObj = 0x74;				// void * GObj.obj
const u32 kCObjEye = 0x3C;				// Vec3f CObj.vec.eye
const u32 kCObjAt = 0x48;				// Vec3f CObj.vec.at
const u32 kCObjUp = 0x54;				// Vec3f CObj.vec.up

// Which camera update runs this frame. The camera GObj's process is
// gmCameraRunFuncCamera, which calls gGMCameraStruct.func_camera; the model is
// chosen from that pointer, not from gGMCameraStruct.status_curr. In vanilla
// SSB64 the two agree (gmCameraSetStatus sets func_camera =
// dGMCameraFuncList[status]), and the three routines and the helpers they call
// never read the status. Smash Remix (Camera.asm, Hazards.asm) changes the
// pointer without the status:
// - many Remix stages get status 3 and so the vanilla Inishie routine: modelled;
// - "Camera Mode" Bonus puts the Inishie routine in dGMCameraFuncList[0] and
//   [6] and in func_camera while the status stays 0 or 6: modelled as Inishie;
// - "Camera Mode" Scene puts the anim routine there instead, and the Time
//   Twister hazard sets func_camera to the anim, then the map zoom routine:
//   not modelled, off;
// - "Camera Mode" Fixed keeps func_camera but makes gmCameraRunFuncCamera run
//   the anim routine; the camera then stays still, so a rollback moves it by
//   nothing and no offset forms.
// Any routine other than the three: off. A change of routine between shown
// frames is a cut (gateAndReadCamera); the status itself is not read.
enum CamModel { kModelOff, kModelDefault, kModelInishie, kModelZebes };

CamModel modelOf(const Addrs & _a, u32 _func)
{
	if (_func == _a.funcDefault)
		return kModelDefault;
	if (_func == _a.funcInishie)
		return kModelInishie;
	if (_func == _a.funcZebes)
		return kModelZebes;
	return kModelOff;
}

// The offset is dropped once both its eye and focal-point parts are below this
// many world units.
const double kEps = 0.01;
// Safety net only: a jolt or offset above this many world units, or not
// finite, drops the offset.
const double kSafetyCut = 20000.0;
// View^-1 * M counts as a perspective matrix when its should-be-zero entries
// are below this fraction of its largest entry.
const double kSelfcheck = 1e-3;

struct Vec3 { double x, y, z; };
typedef double M4[4][4];

Vec3 sub(const Vec3 & a, const Vec3 & b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
Vec3 add(const Vec3 & a, const Vec3 & b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
Vec3 scale(const Vec3 & a, double s) { return { a.x * s, a.y * s, a.z * s }; }
double len(const Vec3 & a) { return std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z); }
double maxAbs(const Vec3 & a) { return std::fmax(std::fabs(a.x), std::fmax(std::fabs(a.y), std::fabs(a.z))); }

// The camera as the game left it for this frame. Vectors hold the game's f32
// values exactly (a float converts to double without loss).
struct Cam {
	Vec3 eye, at, up;
	Vec3 vel;		// gGMCameraStruct.vel_at: the quake push the next frame's update adds to at
	float dist;		// gGMCameraStruct.target_dist used by this frame's update
	CamModel model;	// the update routine that produced it
};

// --- state (RSP thread only, except s_hiddenPending) ---------------------------
std::atomic<u32> s_hiddenPending(0);	// NoteHidden calls since the last shown display list
bool s_snapValid = false;				// camera of the last hidden display list
u32 s_snapSeq = 0;						// ... taken during hidden frame number s_snapSeq
Cam s_snap;

bool s_dlGated = false;					// the shown display list being drawn passed the gates
bool s_dlMatched = false;
bool s_dlSubstitute = false;
bool s_dlRedraw = false;				// it is a re-simulated one that is drawn again (light path)
bool s_dlLight = false;					// it began in the light path, which can end inside a display list
Cam s_dlCam;
M4 s_dlC;

Vec3 s_eEye = { 0, 0, 0 }, s_eAt = { 0, 0, 0 };
bool s_shownValid = false;				// true camera of the last shown frame
Cam s_shownTrue;
bool s_prevValid = false;				// true camera of the frame before this one (shown, or re-simulated)
Cam s_prev;
u32 s_lastCamFunc = 0;					// func_camera of the last shown display list, 0 if a gate before it failed

int s_sinTable = -1;					// -1 not checked yet, 1 the game's table in RDRAM, 0 fallback
const Addrs * s_addrs = &kAddrsUS;		// the table of the ROM, set by the gates

// --- RDRAM reads (never writes) ----------------------------------------------
bool inRdram(u32 _address, u32 _size)
{
	_address &= 0x1FFFFFFF;
	return _address + _size - 1 <= RDRAMSize;
}

u8 readU8(u32 _address)
{
	_address &= 0x1FFFFFFF;
	if (_address > RDRAMSize)
		return 0;
	return RDRAM[_address ^ 3];
}

u32 readU32(u32 _address)
{
	_address &= 0x1FFFFFFC;
	if (_address + 3 > RDRAMSize)
		return 0;
	return *reinterpret_cast<const u32*>(RDRAM + _address);
}

float readF32(u32 _address)
{
	const u32 v = readU32(_address);
	float f;
	std::memcpy(&f, &v, sizeof(f));
	return f;
}

// 0 when not finite
float readF32Finite(u32 _address)
{
	const float f = readF32(_address);
	return std::isfinite(f) ? f : 0.0f;
}

bool isKseg0Ptr(u32 _p, u32 _size)
{
	return (_p & 0xE0000000) == 0x80000000 && (_p & 3) == 0 && inRdram(_p, _size);
}

bool readVec(u32 _address, Vec3 & _v)
{
	const float x = readF32(_address), y = readF32(_address + 4), z = readF32(_address + 8);
	if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z))
		return false;
	_v = { x, y, z };
	return true;
}

void readCameraMatrix(double _m[4][4])
{
	for (u32 i = 0; i < 4; ++i)
		for (u32 j = 0; j < 4; ++j)
			_m[i][j] = readF32(s_addrs->cameraMatrix + (i * 4 + j) * 4);
}

// Scene, battle and camera gates, then the camera object. _camFunc: the
// camera update routine read, 0 if a gate before it failed.
bool gateAndReadCamera(Cam & _cam, bool _shown, u32 & _camFunc)
{
	const Addrs * addrs = romAddrs();
	if (addrs == nullptr)
		return false;
	if (addrs != s_addrs) {
		s_addrs = addrs;
		s_sinTable = -1;
	}
	const Addrs & a = *addrs;
	if (config.frameBufferEmulation.enable != 0)
		return false;
	if (readU8(a.sceneCurrent) != kSceneVSBattle)
		return false;
	const u32 battle = readU32(a.battleState);
	if (!isKseg0Ptr(battle, 0x20) || readU8(battle + kGameStatus) != kGameStatusGo)
		return false;
	_camFunc = readU32(a.cameraFunc);
	const CamModel model = modelOf(a, _camFunc);
	if (model == kModelOff)
		return false;
	// a change of camera routine (e.g. into or out of a stage's special
	// camera) is a cut: start over
	if (_shown && s_lastCamFunc != _camFunc)
		return false;
	const u32 gobj = readU32(a.cameraGObj);
	if (!isKseg0Ptr(gobj, 0x78) || readU8(gobj + kGObjKind) != 3)
		return false;
	const u32 cobj = readU32(gobj + kGObjObj);
	if (!isKseg0Ptr(cobj, 0x60))
		return false;
	if (!readVec(cobj + kCObjEye, _cam.eye) || !readVec(cobj + kCObjAt, _cam.at) || !readVec(cobj + kCObjUp, _cam.up))
		return false;
	_cam.dist = readF32(a.cameraTargetDist);
	if (!std::isfinite(_cam.dist))
		return false;
	if (!readVec(a.cameraVelAt, _cam.vel))
		_cam.vel = { 0, 0, 0 };
	_cam.model = model;
	return true;
}

// Updates s_lastCamFunc for shown display lists.
bool readGatedCamera(Cam & _cam, bool _shown)
{
	u32 camFunc = 0;
	const bool ok = gateAndReadCamera(_cam, _shown, camFunc);
	if (_shown)
		s_lastCamFunc = camFunc;
	return ok;
}

// --- the game's camera easing (decomp src/gm/gmcamera.c), in the game's f32 ----
// lbCommonSin / lbCommonCos (src/lb/lbcommon.c:321-358): a 1024-entry quarter
// wave table in RDRAM. Checked once per session; if it does not look like a
// sine table (another ROM), the same quantised angle goes through sinf.
float sinTableEntry(u32 _i)
{
	if (s_sinTable < 0) {
		s_sinTable = 1;
		static const u32 probe[] = { 0, 1, 100, 256, 512, 768, 1000, 1023 };
		for (u32 i : probe) {
			const float t = readF32(s_addrs->sinTable + i * 4);
			if (!std::isfinite(t) || std::fabs(t - std::sin(i * (6.283185307179586 / 4096.0))) > 1e-4) {
				s_sinTable = 0;
				break;
			}
		}
	}
	if (s_sinTable == 1)
		return readF32(s_addrs->sinTable + _i * 4);
	return static_cast<float>(std::sin(_i * (6.283185307179586 / 4096.0)));
}

float lbSinIndex(float _scaled)
{
	if (!(std::fabs(_scaled) < 1e9f))
		return 0.0f;
	const u16 index = static_cast<u16>(static_cast<s32>(_scaled)) & 0xFFF;
	const float s = sinTableEntry((index & 0x400) ? 0x3FF - (index & 0x3FF) : (index & 0x3FF));
	return (index & 0x800) ? -s : s;
}

float lbSin(float _angle)
{
	return lbSinIndex(_angle * 651.8986206F);
}

float lbCos(float _angle)
{
	// F_CST_DTOR32(90.0F) = (float)(90.0F * (float)(PI64 / 180))
	static const float kDtor90 = 90.0F * static_cast<float>(3.14159265358979323846 / 180.0);
	return lbSinIndex((_angle + kDtor90) * 651.8986206F);
}

// F_CLC_DTOR32 (include/macros.h:42)
float clcDtor(float _x)
{
	return (_x * 3.1415927F) / 180.0F;
}

// Per-frame inputs of the eye's goal that are not the camera itself.
struct FocusCtx {
	float pauseEyeY, pauseEyeX, lightZ;
	bool zebes;
	float acidFloor;
};

void readFocusCtx(CamModel _model, FocusCtx & _c)
{
	const Addrs & a = *s_addrs;
	_c.pauseEyeY = readF32Finite(a.pauseEyeY);
	_c.pauseEyeX = readF32Finite(a.pauseEyeX);
	const u32 ground = readU32(a.groundData);
	_c.lightZ = isKseg0Ptr(ground, kGroundLightAngleZ + 4) ? readF32Finite(ground + kGroundLightAngleZ) : 0.0f;
	_c.zebes = _model == kModelZebes;
	_c.acidFloor = 0.0f;
	if (_c.zebes) {
		// grZebesAcidGetLevelInfo (src/gr/grcommon/grzebes.c:245); the ground
		// process (priority 4) runs before the camera (3), so these are the
		// values this frame's camera update used
		const float curr = readF32Finite(a.zebesAcidCurr);
		const float step = readU8(a.zebesAcidStatus) == kZebesAcidRise ? readF32Finite(a.zebesAcidStep) : 0.0f;
		_c.acidFloor = curr + (step + 3000.0F);	// gmCameraUpdateAcidZoom
	}
}

// The eye's goal for a focal point at: gmcamera.c func_ovl2_8010C5C0 with the
// angle of func_ovl2_8010C3C0 (Default and Zebes routines: it depends on at) or
// gmCameraUpdateInishieFocus (Inishie routine: it does not); Zebes keeps the
// goal above the acid (gmCameraUpdateAcidZoom).
void eyeGoal(const float _at[3], float _dist, CamModel _model, const FocusCtx & _c, float _out[3])
{
	float x = 0.0f, y = 0.0f;
	if (_model != kModelInishie) {
		y = -clcDtor((_at[1] + (-900.0F)) / 133.0F);
		if (y > clcDtor(5.0F))
			y = clcDtor(5.0F);
		if (y < clcDtor(-7.0F))
			y = clcDtor(-7.0F);
		x = -clcDtor(_at[0] / 133.0F);
		if (x > clcDtor(17.5F))
			x = clcDtor(17.5F);
		if (x < clcDtor(-17.5F))
			x = clcDtor(-17.5F);
	}
	// gmCameraGetAdjustAtAngle (gmcamera.c:569-580)
	float v[3];
	const float angleX = _c.pauseEyeY + y + _c.lightZ;
	v[1] = -lbSin(angleX);
	v[2] = lbCos(angleX);
	const float angleY = _c.pauseEyeX + x;
	v[0] = lbSin(angleY) * v[2];
	v[2] *= lbCos(angleY);
	_out[0] = _at[0] + (_dist * v[0]);
	_out[1] = _at[1] + (_dist * v[1]);
	_out[2] = _at[2] + (_dist * v[2]);
	if (_c.zebes && _out[1] < _c.acidFloor)
		_out[1] = _c.acidFloor;
}

// func_ovl2_8010C4D0: the focal point's pan fraction for this frame
float panScale(float _dist)
{
	if (_dist > 15000.0F)
		return 0.1F;
	else if (_dist < 2000.0F)
		return 0.05F;
	return ((1.0F - ((_dist - 2000.0F) / 13000.0F)) * 0.05F) + .05F;
}

// efManagerQuakeProcUpdate (src/ef/efmanager.c:3757-3797): the push scales
// with the eye-at distance above EFCOMMON_QUAKE_MAGNITUDE
double quakeFactor(double _eyeAtDist)
{
	return _eyeAtDist > 6500.0 ? _eyeAtDist / 6500.0 : 1.0;
}

// One frame of the game's camera update applied to the offset e = S - C, where
// C is the true camera and S the camera that was frozen at the last shown
// position and released. Its targets (target at, target_dist, FOV) come from
// the fighters and do not depend on the camera; what does is the eye's goal
// (through angle(at)) and the quake push (through |at - eye|): both are
// computed for S and C. _prev: C one frame earlier (its pending quake push and
// its eye-at distance), or null.
void gameStep(const Cam & _cur, const Cam * _prev)
{
	const bool havePrev = _prev != nullptr && _prev->model == _cur.model;
	FocusCtx ctx;
	readFocusCtx(_cur.model, ctx);
	// gmCameraApplyVel adds the push set after the previous frame's update
	// (quake magnitude 1-3: process priority 2-0, after the camera's 3)
	Vec3 v = havePrev ? _prev->vel : Vec3{ 0, 0, 0 };
	// the focal point after gmCameraPan, before gmCameraApplyVel
	float atPanC[3] = { static_cast<float>(_cur.at.x - v.x), static_cast<float>(_cur.at.y - v.y), static_cast<float>(_cur.at.z - v.z) };
	float goalC[3];
	eyeGoal(atPanC, _cur.dist, _cur.model, ctx, goalC);

	if (havePrev) {
		// Check the model on the true camera: C.eye(N) from C.eye(N-1) and
		// this frame's goal (func_ovl2_8010C5C0's 0.1 step).
		const float pe[3] = { static_cast<float>(_prev->eye.x), static_cast<float>(_prev->eye.y), static_cast<float>(_prev->eye.z) };
		auto eyeErr = [&](const float _goal[3]) {
			const double ex = std::fabs(static_cast<double>(pe[0] + (_goal[0] - pe[0]) * 0.1F) - _cur.eye.x);
			const double ey = std::fabs(static_cast<double>(pe[1] + (_goal[1] - pe[1]) * 0.1F) - _cur.eye.y);
			const double ez = std::fabs(static_cast<double>(pe[2] + (_goal[2] - pe[2]) * 0.1F) - _cur.eye.z);
			return std::fmax(ex, std::fmax(ey, ez));
		};
		const double predErr = eyeErr(goalC);
		// A push the plugin cannot see (a magnitude-0 quake shares the
		// camera's process priority; if it runs first, its push is set and
		// applied within the frame and vel_at reads 0 at draw time): the true
		// eye then misses the goal. Recover the focal point the eye step really
		// used by inverting it, goal = 10 eye(N) - 9 eye(N-1) = a + D angle(a),
		// with angle piecewise constant: a few fixed-point steps. Kept only if
		// it explains the true eye. Not on Zebes while the acid floor holds y.
		if (predErr > 0.05 && !(ctx.zebes && goalC[1] == ctx.acidFloor)) {
			const double gx = 10.0 * _cur.eye.x - 9.0 * _prev->eye.x;
			const double gy = 10.0 * _cur.eye.y - 9.0 * _prev->eye.y;
			float a[3] = { atPanC[0], atPanC[1], atPanC[2] };
			float g[3];
			for (int it = 0; it < 6; ++it) {
				eyeGoal(a, _cur.dist, _cur.model, ctx, g);
				const float nx = static_cast<float>(gx - (static_cast<double>(g[0]) - a[0]));
				const float ny = static_cast<float>(gy - (static_cast<double>(g[1]) - a[1]));
				if (nx == a[0] && ny == a[1])
					break;
				a[0] = nx;
				a[1] = ny;
			}
			eyeGoal(a, _cur.dist, _cur.model, ctx, g);
			const double err2 = eyeErr(g);
			if (err2 < 0.05 && err2 < predErr) {
				v.x = _cur.at.x - a[0];
				v.y = _cur.at.y - a[1];
				atPanC[0] = a[0];
				atPanC[1] = a[1];
				goalC[0] = g[0];
				goalC[1] = g[1];
				goalC[2] = g[2];
			}
		}
	}

	// focal point: at += (target - at) * s for both, so the offset shrinks by s
	const double s = panScale(_cur.dist);
	const Vec3 eAtPan = scale(s_eAt, 1.0 - static_cast<double>(s));
	// quake push: S's is C's scaled by their eye-at distances one frame earlier
	Vec3 dv = { 0, 0, 0 };
	if (havePrev && (v.x != 0.0 || v.y != 0.0 || v.z != 0.0)) {
		const double fC = quakeFactor(len(sub(_prev->at, _prev->eye)));
		const double fS = quakeFactor(len(sub(add(_prev->at, s_eAt), add(_prev->eye, s_eEye))));
		dv = scale(v, fS / fC - 1.0);
	}
	// eye: eye += (goal(at) - eye) * 0.1 for both
	const float atPanS[3] = { static_cast<float>(atPanC[0] + eAtPan.x), static_cast<float>(atPanC[1] + eAtPan.y), static_cast<float>(atPanC[2] + eAtPan.z) };
	float goalS[3];
	eyeGoal(atPanS, _cur.dist, _cur.model, ctx, goalS);
	const Vec3 dGoal = { static_cast<double>(goalS[0]) - goalC[0], static_cast<double>(goalS[1]) - goalC[1], static_cast<double>(goalS[2]) - goalC[2] };
	s_eEye = add(scale(s_eEye, 0.9), scale(dGoal, 0.1));
	s_eAt = add(eAtPan, dv);
}

// --- matrix maths (row vectors, as libultra: v' = v * M) -----------------------
// syMatrixLookAtF / guLookAtF
bool lookAt(M4 _m, const Vec3 & _eye, const Vec3 & _at, const Vec3 & _up)
{
	Vec3 l = sub(_at, _eye);
	double n = len(l);
	if (n < 1e-6)
		return false;
	l = scale(l, -1.0 / n);
	Vec3 r = { _up.y * l.z - _up.z * l.y, _up.z * l.x - _up.x * l.z, _up.x * l.y - _up.y * l.x };
	n = len(r);
	if (n < 1e-9)
		return false;
	r = scale(r, 1.0 / n);
	Vec3 u = { l.y * r.z - l.z * r.y, l.z * r.x - l.x * r.z, l.x * r.y - l.y * r.x };
	n = len(u);
	if (n < 1e-9)
		return false;
	u = scale(u, 1.0 / n);
	_m[0][0] = r.x; _m[1][0] = r.y; _m[2][0] = r.z; _m[3][0] = -(_eye.x * r.x + _eye.y * r.y + _eye.z * r.z);
	_m[0][1] = u.x; _m[1][1] = u.y; _m[2][1] = u.z; _m[3][1] = -(_eye.x * u.x + _eye.y * u.y + _eye.z * u.z);
	_m[0][2] = l.x; _m[1][2] = l.y; _m[2][2] = l.z; _m[3][2] = -(_eye.x * l.x + _eye.y * l.y + _eye.z * l.z);
	_m[0][3] = 0; _m[1][3] = 0; _m[2][3] = 0; _m[3][3] = 1;
	return true;
}

// inverse of [R 0; t 1]: [R^T 0; -t R^T 1]
void rigidInverse(M4 _inv, M4 _v)
{
	for (int i = 0; i < 3; ++i)
		for (int j = 0; j < 3; ++j)
			_inv[i][j] = _v[j][i];
	for (int j = 0; j < 3; ++j)
		_inv[3][j] = -(_v[3][0] * _v[j][0] + _v[3][1] * _v[j][1] + _v[3][2] * _v[j][2]);
	_inv[0][3] = _inv[1][3] = _inv[2][3] = 0;
	_inv[3][3] = 1;
}

void mul(M4 _out, M4 _a, M4 _b)
{
	for (int i = 0; i < 4; ++i)
		for (int j = 0; j < 4; ++j)
			_out[i][j] = _a[i][0] * _b[0][j] + _a[i][1] * _b[1][j] + _a[i][2] * _b[2][j] + _a[i][3] * _b[3][j];
}

// View^-1 * M must be a perspective matrix (syMatrixPerspFastF): 11 entries
// zero. Returns the largest of them relative to the largest entry.
double selfcheckRatio(M4 _viewInv, M4 _m)
{
	M4 p;
	mul(p, _viewInv, _m);
	double maxAll = 0.0;
	for (int i = 0; i < 4; ++i)
		for (int j = 0; j < 4; ++j)
			maxAll = std::fmax(maxAll, std::fabs(p[i][j]));
	if (maxAll <= 0.0)
		return 1.0;
	static const int zeros[11][2] = { {0,1},{0,2},{0,3},{1,0},{1,2},{1,3},{2,0},{2,1},{3,0},{3,1},{3,3} };
	double maxZero = 0.0;
	for (const auto & z : zeros)
		maxZero = std::fmax(maxZero, std::fabs(p[z[0]][z[1]]));
	return maxZero / maxAll;
}

bool cameraExplains(const Cam & _cam, M4 _m)
{
	M4 v, vInv;
	if (!lookAt(v, _cam.eye, _cam.at, _cam.up))
		return false;
	rigidInverse(vInv, v);
	return selfcheckRatio(vInv, _m) < kSelfcheck;
}

double offsetMag(const Vec3 & _a, const Vec3 & _b)
{
	return std::fmax(len(_a), len(_b));
}

void resetOffset()
{
	s_eEye = s_eAt = { 0, 0, 0 };
}

void resetState()
{
	resetOffset();
	s_shownValid = false;
	s_prevValid = false;
	s_snapValid = false;
	s_dlGated = s_dlMatched = s_dlSubstitute = s_dlRedraw = false;
	s_lastCamFunc = 0;
	s_hiddenPending = 0;
}

// A shown display list after hidden ones: a rollback happened.
void onRollback(u32 _depth)
{
	if (!s_shownValid)
		return;
	// the re-simulated camera of the last frame shown, if its display list
	// was read in the last hidden frame; else the camera about to be drawn
	const Cam & ref = (s_snapValid && s_snapSeq == _depth) ? s_snap : s_dlCam;
	const Vec3 jEye = sub(s_shownTrue.eye, ref.eye);
	const Vec3 jAt = sub(s_shownTrue.at, ref.at);
	const double j = offsetMag(jEye, jAt);
	// the freeze: the presented camera stays where it was shown last
	// (e += j), whatever the size; only absurd values are dropped
	if (!std::isfinite(j) || j > kSafetyCut) {
		resetOffset();
	} else if (j > 0.0) {
		s_eEye = add(s_eEye, jEye);
		s_eAt = add(s_eAt, jAt);
		const double e = offsetMag(s_eEye, s_eAt);
		if (!std::isfinite(e) || e > kSafetyCut)
			resetOffset();
	}
}

} // namespace

int g_camSmoothMode = 0;
std::atomic<int> g_camSmoothRequested(0);

void CamSmooth_SetFromCore(int _mode)
{
	g_camSmoothRequested.store(_mode == 1 ? 1 : 0, std::memory_order_relaxed);
}

void CamSmooth_ApplyRequested()
{
	const int mode = g_camSmoothRequested.load(std::memory_order_relaxed);
	if (mode == g_camSmoothMode)
		return;
	// start over either way: no offset or rollback signal crosses a switch
	resetState();
	g_camSmoothMode = mode;
	LOG(LOG_VERBOSE, "Smash 64 camera smoothing %s", mode != 0 ? "on" : "off");
}

void CamSmooth_NoteHidden()
{
	s_hiddenPending.fetch_add(1, std::memory_order_relaxed);
}

void CamSmooth_BeginDList(bool _hidden)
{
	// the previous shown display list was gated but nothing matched: it was
	// drawn with the true camera, start over
	if (s_dlGated && !s_dlMatched) {
		resetOffset();
		s_shownValid = false;
		s_prevValid = false;
	}
	s_dlGated = s_dlMatched = s_dlSubstitute = s_dlRedraw = false;
	s_dlLight = g_fbLight;

	if (_hidden) {
		// a frame a rollback re-simulates: remember the camera it would draw
		Cam cam;
		M4 m;
		s_snapValid = false;
		if (readGatedCamera(cam, false)) {
			readCameraMatrix(m);
			if (cameraExplains(cam, m)) {
				s_snap = cam;
				s_snapValid = true;
				s_snapSeq = s_hiddenPending.load(std::memory_order_relaxed);
				if (g_fbLight && FBSplit_FullRerun() && s_shownValid) {
					s_dlCam = cam;
					s_dlGated = s_dlRedraw = true;
				}
			}
		}
		return;
	}

	const u32 depth = s_hiddenPending.exchange(0, std::memory_order_relaxed);

	if (!readGatedCamera(s_dlCam, true)) {
		resetOffset();
		s_shownValid = false;
		s_prevValid = false;
		s_snapValid = false;
		return;
	}
	s_dlGated = true;
	if (depth > 0) {
		onRollback(depth);
		// the frame before this one is the last re-simulated one
		s_prevValid = s_snapValid && s_snapSeq == depth;
		if (s_prevValid)
			s_prev = s_snap;
	}
	s_snapValid = false;
}

void CamSmooth_OnProjectionLoad(f32 _mtx[4][4])
{
	if (!s_dlGated || (config.frameBufferEmulation.enable != 0 && !s_dlLight))
		return;

	// the loaded matrix must equal gGMCameraMatrix within the fixed-point step
	M4 g;
	readCameraMatrix(g);
	if (s_dlMatched) {
		// a second load of the same camera in one display list: same C
		bool same = true;
		for (int i = 0; i < 4 && same; ++i)
			for (int j = 0; j < 4 && same; ++j)
				same = std::fabs(_mtx[i][j] - g[i][j]) <= 2.0 / 65536.0 + 1e-6 * std::fabs(g[i][j]);
		if (!same)
			return;
	} else {
		for (int i = 0; i < 4; ++i)
			for (int j = 0; j < 4; ++j)
				if (std::fabs(_mtx[i][j] - g[i][j]) > 2.0 / 65536.0 + 1e-6 * std::fabs(g[i][j]))
					return;
		M4 m;
		for (int i = 0; i < 4; ++i)
			for (int j = 0; j < 4; ++j)
				m[i][j] = _mtx[i][j];
		M4 vT, vTInv;
		if (!lookAt(vT, s_dlCam.eye, s_dlCam.at, s_dlCam.up))
			return;
		rigidInverse(vTInv, vT);
		if (!(selfcheckRatio(vTInv, m) < kSelfcheck)) {
			// the camera object no longer belongs to this display list
			return;
		}
		s_dlMatched = true;

		// this frame's camera update, applied to the offset before drawing:
		// the first frame after a rollback shows the frozen camera after one
		// step of the game's easing, as the game would
		Vec3 drawEye = { 0, 0, 0 }, drawAt = { 0, 0, 0 };	// the offset this frame is drawn with
		if (s_dlRedraw) {
			// the presented camera stays, and has eased for this frame already
			s_eEye = add(s_eEye, sub(s_shownTrue.eye, s_dlCam.eye));
			s_eAt = add(s_eAt, sub(s_shownTrue.at, s_dlCam.at));
			const double e = offsetMag(s_eEye, s_eAt);
			if (!std::isfinite(e) || e > kSafetyCut)
				resetOffset();
			drawEye = s_eEye;
			drawAt = s_eAt;
		} else if (offsetMag(s_eEye, s_eAt) > 0.0) {
			gameStep(s_dlCam, s_prevValid ? &s_prev : nullptr);
			const double e = offsetMag(s_eEye, s_eAt);
			if (!std::isfinite(e) || e > kSafetyCut) {
				resetOffset();
			} else if (maxAbs(s_eEye) < kEps && maxAbs(s_eAt) < kEps) {
				resetOffset();
			} else {
				drawEye = s_eEye;
				drawAt = s_eAt;
			}
		}

		if (offsetMag(drawEye, drawAt) > 0.0) {
			M4 vP;
			if (lookAt(vP, add(s_dlCam.eye, drawEye), add(s_dlCam.at, drawAt), s_dlCam.up)) {
				mul(s_dlC, vP, vTInv);
				s_dlSubstitute = true;
			}
		}
		s_shownTrue = s_dlCam;
		s_shownValid = true;
		if (!s_dlRedraw) {
			s_prev = s_dlCam;
			s_prevValid = true;
		}
	}

	if (s_dlSubstitute) {
		M4 m, out;
		for (int i = 0; i < 4; ++i)
			for (int j = 0; j < 4; ++j)
				m[i][j] = _mtx[i][j];
		mul(out, s_dlC, m);
		for (int i = 0; i < 4; ++i)
			for (int j = 0; j < 4; ++j)
				_mtx[i][j] = static_cast<f32>(out[i][j]);
	}
}

void CamSmooth_Reset()
{
	resetState();
	s_sinTable = -1;
}
