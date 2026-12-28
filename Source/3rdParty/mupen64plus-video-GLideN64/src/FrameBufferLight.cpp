// RMG-K: the light path of the split and lock modes, see FrameBufferLight.h.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "FrameBufferLight.h"
#include "FrameBufferSplit.h"
#include "FrameBuffer.h"
#include "DepthBuffer.h"
#include "FBProv.h"
#include "FBLoadMap.h"
#include "Config.h"
#include "N64.h"
#include "gDP.h"
#include "gSP.h"
#include "RSP.h"
#include "VI.h"
#include "Textures.h"
#include "DisplayWindow.h"

bool g_fbLight = false;
bool g_fbLightDepth = false;

namespace {

// shown screen updates without a use before the light path starts; doubled up to kQuietMax when it lasted less
// than kShort
const u32 kQuiet = 90;
const u32 kQuietMax = 3600;
const u32 kShort = 300;

u32 s_quiet = kQuiet;
u32 s_lastUse = 0;
u32 s_since = 0;
u32 s_pages[64] = {};	// RDRAM pages of the buffers and copies when the light path started, one bit each (it makes none)
bool s_hiddenRun = false;	// a hidden list is drawn whole

bool _on()
{
	static const bool on = []() {
		const char * v = std::getenv("RMGK_FBLIGHT");
		return v != nullptr && v[0] != '\0' && v[0] != '0';
	}();
	return on;
}

bool _allowed()
{
	return FBSplit_Lock() && g_fbLockArmed != nullptr && !FBSplit_StoreGateIni() &&
		(config.generalEmulation.hacks & hack_SmashTransitions) != 0 &&
		config.video.multisampling == 0 &&
		config.frameBufferEmulation.N64DepthCompare == Config::dcDisable &&
		config.frameBufferEmulation.copyDepthToMainDepthBuffer == 0;
}

void _log(const char * _what, const char * _why, u32 _us)
{
	if (!FBSplit_LogOn())
		return;
	char line[120];
	std::snprintf(line, sizeof(line), "W fr=%u vi=%u shown=%u hid=%d %s %s us=%u quiet=%u cmd=%02x cyc=%u", FBSplit_Frame(), FBSplit_Vi(),
		FBSplit_ShownVi(), FBSplit_Hidden() ? 1 : 0, _what, _why, _us, s_quiet, RSP.cmd, gDP.otherMode.cycleType);
	FBSplit_LogText(line);
}

// the tiles and textures that name a buffer go; everything else is set again at the next draw
void _dropState()
{
	textureCache().current[0] = textureCache().current[1] = nullptr;
	for (u32 i = 0; i < 8; ++i) {
		gDPTile & tile = gDP.tiles[i];
		if (tile.textureMode == TEXTUREMODE_FRAMEBUFFER || tile.textureMode == TEXTUREMODE_FRAMEBUFFER_BG)
			tile.textureMode = TEXTUREMODE_NORMAL;
		tile.frameBufferAddress = 0;
		tile.fbFromCopy = 0;
		tile.fbBufId = 0;
	}
	gSP.changed = 0xFFFFFFFF;
	// not the CPU frame buffer write: the next screen update would copy RDRAM over the picture
	gDP.changed |= ~CHANGED_CPU_FB_WRITE;
}

u32 _usSince(std::chrono::steady_clock::time_point _t0)
{
	return static_cast<u32>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - _t0).count());
}

void _sleep()
{
	const auto t0 = std::chrono::steady_clock::now();
	GraphicsDrawer & drawer = dwnd().getDrawer();
	drawer.flush();
	drawer.dropRenderState();
	FBLoadMap_Settle();
	if (!frameBufferList().lightEnter(FBSplit_NewestMain(), s_pages)) {
		// not now: the last picture is no main buffer's
		s_lastUse = FBSplit_ShownVi();
		return;
	}
	FBLock_CopyPages(s_pages);
	FBProv_Pages(s_pages);
	FBLoadMap_Reset();
	g_fbLight = true;
	g_fbLightDepth = false;
	config.frameBufferEmulation.enable = 0;
	FBSplit_LightStarted();
	_dropState();
	s_since = FBSplit_ShownVi();
	_log("light", "-", _usSince(t0));
}

} // namespace

void FBLight_NoteUse()
{
	s_lastUse = FBSplit_ShownVi();
}


void FBLight_Update(bool _hidden)
{
	if (!_on())
		return;
	if (g_fbLight) {
		if (!_allowed() || config.frameBufferEmulation.enable != 0)
			FBLight_Wake("mode");
		else
			FBLight_CheckVi();
		return;
	}
	if (_hidden || !FBSplit_Active() || !_allowed() || FBSplit_ShownVi() - s_lastUse < s_quiet)
		return;
	_sleep();
}

void FBLight_Wake(const char * _why, bool _bind, bool _flush)
{
	if (!g_fbLight)
		return;
	const auto t0 = std::chrono::steady_clock::now();
	GraphicsDrawer & drawer = dwnd().getDrawer();
	if (_flush) {
		drawer.flush();
		drawer.dropRenderState();
	}
	g_fbLight = false;
	g_fbLightDepth = false;
	config.frameBufferEmulation.enable = 1;
	frameBufferList().lightLeave();
	FBSplit_WindowChanged();	// the lists drawn since belong to no counted frame
	_dropState();
	const FrameBuffer * pCurrent = frameBufferList().getCurrent();
	if (_bind && (pCurrent == nullptr || pCurrent->m_startAddress != gDP.colorImage.address)) {
		frameBufferList().saveBuffer(gDP.colorImage.address, static_cast<u16>(gDP.colorImage.format),
			static_cast<u16>(gDP.colorImage.size), static_cast<u16>(gDP.colorImage.width), false);
		FBSplit_OnColorImage(gDP.colorImage.address, gDP.colorImage.width, gDP.colorImage.size);
	}
	if (s_hiddenRun) {
		s_hiddenRun = false;
		FBSplit_BeginHiddenRun();
	}
	const u32 now = FBSplit_ShownVi();
	s_quiet = now - s_since < kShort ? std::min(std::max(s_quiet, 1u) * 2, kQuietMax) : kQuiet;
	s_lastUse = now;
	_log("full", _why, _usSince(t0));
}

bool FBLight_ColorImage(u32 _address, u32 _width, u32 _size)
{
	if (_address == gDP.depthImageAddress && !g_fbLightDepth)
		dwnd().getDrawer().flush();	// triangles still waiting belong to the picture
	g_fbLightDepth = _address == gDP.depthImageAddress;
	if (g_fbLightDepth || frameBufferList().lightImage(_address, _width, _size))
		return true;
	FBLight_Wake("image");
	return false;
}

bool FBLight_Load(const FBLightLoad & _load)
{
	if (!g_fbLight || _load.bytes == 0 || _load.rowBytes == 0 || _load.rows == 0)
		return false;
	bool any = false;
	const u32 last = std::min((_load.address + _load.bytes - 1) >> 12, 2047u);
	for (u32 page = _load.address >> 12; page <= last && !any; ++page)
		any = ((s_pages[page >> 5] >> (page & 31)) & 1) != 0;
	if (!any)
		return false;
	const FrameBuffer * pUsed = frameBufferList().lightUsed(_load);
	const char * why = pUsed != nullptr ? "load" : nullptr;
	const bool background = _load.kind == FBLightLoad::Background || _load.kind == FBLightLoad::Sprite;
	if (why == nullptr && FBLock_CopyCount() != 0) {
		if (background)
			pUsed = FBLock_FindCopy(_load.address, 0, _load.bytes, _load.width, _load.kind == FBLightLoad::Background);
		else
			pUsed = FBLock_FindCopy(_load.address, _load.bytes, 0, _load.kind == FBLightLoad::Tile ? _load.width : 0);
		if (pUsed != nullptr)
			why = "loadcopy";
	}
	if (why == nullptr && !background && FBProv_Holds(_load.address, _load.rowBytes, _load.rows, _load.stride))
		why = "loadmap";
	if (why == nullptr)
		return false;
	FBLight_Wake(why, true);
	return true;
}

void FBLight_HiddenRun(bool _on)
{
	s_hiddenRun = _on && g_fbLight;
}

bool FBLight_DepthDraw()
{
	// a depth clear drawn as a rectangle (enableFragmentDepthWrite)
	if (gDP.otherMode.cycleType == G_CYC_FILL && gDP.fillColor.color == DepthClearColor)
		return true;
	// the full mode keeps these pixels in a texture of their own, apart from the picture and its depth
	if (gDP.otherMode.cycleType >= G_CYC_COPY || gDP.otherMode.depthUpdate == 0)
		return false;
	FBLight_Wake("depth", true, false);
	return true;
}

void FBLight_CheckVi()
{
	if (!g_fbLight)
		return;
	if (VI_SizeRegsChanged())
		FBLight_Wake("screen");
	else if (frameBufferList().lightFind(*REG.VI_ORIGIN & 0xffffff) == nullptr)
		FBLight_Wake("origin");
}

bool FBLight_UsesColorImage(u32 _address)
{
	return _address != gDP.depthImageAddress && !frameBufferList().lightIsBuffer(_address);
}

void FBLight_Reset()
{
	if (g_fbLight)
		config.frameBufferEmulation.enable = 1;
	g_fbLight = false;
	g_fbLightDepth = false;
	s_hiddenRun = false;
	s_quiet = kQuiet;
	s_lastUse = FBSplit_ShownVi();
}
