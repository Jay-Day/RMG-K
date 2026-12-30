// RMG-K: many players keep frame buffer emulation off for its lower display
// delay. With it off GLideN64 never writes what it draws back to RDRAM, so a
// game that copies its last frame with the CPU and shows the copy gets black.
// For the games below, frame buffer emulation is turned on just around such a
// copy and off again. The user's settings never change: the forced state lives
// here, and the config dialog and the ini only ever see the user's own values.

#include <atomic>
#include "FrameBufferTransitions.h"
#include "Config.h"
#include "N64.h"
#include "gDP.h"
#include "gSP.h"
#include "FrameBuffer.h"
#include "DepthBuffer.h"
#include "FrameBufferInfo.h"
#include "Textures.h"
#include "DisplayWindow.h"
#include "FrameBufferSplit.h"

// Super Smash Bros. (U) and Smash Remix, which is built on it and keeps these.
// The VS results scene starts by copying the frame on screen out of RDRAM
// (lbTransitionSetupTransition) and animates that copy away. GAME SET (or TIME
// UP) sets the battle's game status to End for one frame, then BossDefeat for
// 90 frames, then Set for 3 frames before the scene ends. Quitting from the
// pause menu (A+B+R+Z) goes to Set with is_reset, and the results scene then
// takes no copy.
static const u32 kSmashSceneCurrent = 0x800A4AD0;	// u8 gSCManagerSceneData.scene_curr
static const u32 kSmashSceneIsReset = 0x800A4AE2;	// u8 gSCManagerSceneData.is_reset
static const u32 kSmashBattleState = 0x800A50E8;	// SCBattleState * gSCManagerBattleState
static const u32 kSmashGameStatus = 0x11;			// u8 SCBattleState.game_status
static const u8 kSmashSceneVSBattle = 0x16;
static const u8 kSmashStatusEnd = 5;
static const u8 kSmashStatusSet = 7;

static bool s_forced = false;
static u32 s_userCopyToRDRAM = 0;
static u32 s_keepPictureVIs = 0;
static std::atomic<bool> s_settingsReloaded(false);

static u8 _readU8(u32 _address)
{
	_address &= 0x1FFFFFFF;
	if (_address > RDRAMSize)
		return 0;
	return RDRAM[_address ^ 3];
}

static u32 _readU32(u32 _address)
{
	_address &= 0x1FFFFFFC;
	if (_address + 3 > RDRAMSize)
		return 0;
	return *reinterpret_cast<u32*>(RDRAM + _address);
}

// On from GAME SET until the next scene draws its first frame: the results
// scene has taken its copy by then, and the copy is plain RDRAM.
//
// With frame buffer emulation on, every frame writes its picture and its depth
// buffer into RDRAM, so it has to be on or off for a frame the same way
// whether the frame is shown or re-simulated by a rollback, or players' RAM
// differs. It is decided from the frame's own RAM only. A GAME SET that a
// rollback takes back turns it on and off again, which only costs the two
// buffer rebuilds.
static bool _smashNeedsFrameBuffer()
{
	if (_readU8(kSmashSceneCurrent) != kSmashSceneVSBattle || _readU8(kSmashSceneIsReset) != 0)
		return false;
	const u32 battle = _readU32(kSmashBattleState);
	const u8 status = battle != 0 ? _readU8(battle + kSmashGameStatus) : 0;
	return status >= kSmashStatusEnd && status <= kSmashStatusSet;
}

static bool _canForce()
{
	// split frame buffer mode: decided from the user's own settings, as with
	// frame buffer emulation off
	if (FBSplit_Enabled())
		return FBSplit_TransitionsCanForce();
	return config.frameBufferEmulation.enable == 0 &&
		config.frameBufferEmulation.enableForTransitions != 0 &&
		// N64-style depth compare can't work with multisampled buffers (Config::validate)
		(config.frameBufferEmulation.N64DepthCompare == Config::dcDisable || config.video.multisampling == 0);
}

// The frame and depth buffers are made for one mode. Start over with new ones,
// as at ROM start: the compiled shaders and everything else don't depend on the
// mode and stay.
static void _rebuildBuffers()
{
	GraphicsDrawer & drawer = dwnd().getDrawer();
	drawer.flush();
	drawer.dropRenderState();
	FrameBuffer_Destroy();
	DepthBuffer_Destroy();
	DepthBuffer_Init();
	FrameBuffer_Init();
	FBInfo::fbInfo.reset();
	// the old buffers took their textures with them
	textureCache().current[0] = textureCache().current[1] = nullptr;
	for (u32 i = 0; i < 8; ++i) {
		if (gDP.tiles[i].textureMode == TEXTUREMODE_FRAMEBUFFER || gDP.tiles[i].textureMode == TEXTUREMODE_FRAMEBUFFER_BG)
			gDP.tiles[i].textureMode = TEXTUREMODE_NORMAL;
	}
	gSP.changed = gDP.changed = 0xFFFFFFFF;
}

static void _force(bool _on)
{
	if (FBSplit_Enabled()) {
		// split mode hands over to the same settings the hack runs with
		// frame buffer emulation off, and takes them back after
		FBSplit_SetTransitionsForced(_on);
		s_keepPictureVIs = _on ? 3 : 0;
		s_forced = _on;
		_rebuildBuffers();
		return;
	}
	if (_on) {
		s_userCopyToRDRAM = config.frameBufferEmulation.copyToRDRAM;
		config.frameBufferEmulation.enable = 1;
		// the copy the game takes has to be the frame it shows
		config.frameBufferEmulation.copyToRDRAM = Config::ctSync;
		s_keepPictureVIs = 3;
	} else {
		config.frameBufferEmulation.enable = 0;
		config.frameBufferEmulation.copyToRDRAM = s_userCopyToRDRAM;
		s_keepPictureVIs = 0;
	}
	s_forced = _on;
	_rebuildBuffers();
}

void FBTransitions_Update()
{
	bool rebuild = false;
	if (s_settingsReloaded.exchange(false) && s_forced) {
		// the dialog loaded the user's settings back, the buffers are not for them
		s_forced = false;
		rebuild = true;
	}

	if ((config.generalEmulation.hacks & hack_SmashTransitions) != 0) {
		const bool needed = _smashNeedsFrameBuffer();
		if (needed != s_forced && (!needed || _canForce())) {
			_force(needed);
			return;
		}
	}

	if (rebuild)
		_rebuildBuffers();
}

bool FBTransitions_IsForced()
{
	return s_forced;
}

void FBTransitions_Reset()
{
	if (s_forced && FBSplit_Enabled()) {
		FBSplit_SetTransitionsForced(false);
		s_forced = false;
	} else if (s_forced) {
		config.frameBufferEmulation.enable = 0;
		config.frameBufferEmulation.copyToRDRAM = s_userCopyToRDRAM;
		s_forced = false;
	}
	s_keepPictureVIs = 0;
	s_settingsReloaded = false;
}

void FBTransitions_SettingsReloaded()
{
	s_settingsReloaded = true;
}

// Right after the switch on, the frame on screen was drawn without frame
// buffer emulation: it has no buffer, and its RDRAM holds an old picture.
bool FBTransitions_KeepPicture(bool _originHasBuffer)
{
	if (s_keepPictureVIs == 0)
		return false;
	if (_originHasBuffer) {
		s_keepPictureVIs = 0;
		return false;
	}
	--s_keepPictureVIs;
	return true;
}
