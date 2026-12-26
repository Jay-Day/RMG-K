#include <atomic>
#include <mutex>
#include "../N64.h"
#include "../Config.h"
#include "../RSP.h"
#include "../PluginAPI.h"
#include "../GLideNUI/GLideNUI.h"
#include "../FrameBufferTransitions.h"
#include "../FrameBufferSplit.h"
#include <DisplayWindow.h>


Config config;

// RMG-K: in netplay the game runs on while the settings window is open. The
// window loads and changes settings of its own on the UI thread. When it is
// closed they wait here for the emulation thread, which takes them at the next
// VI (Config_TakeChanges).
static Config s_edited;
static std::mutex s_editedMutex;
static std::atomic<bool> s_editedWaits(false);
static bool s_editedRestart = false; // under s_editedMutex

void Config_DoConfig(void* parent)
{
	if (ConfigOpen)
		return;

	wchar_t strIniFolderPath[PLUGIN_PATH_SIZE];
	wchar_t strSharedIniFolderPath[PLUGIN_PATH_SIZE];

#ifdef M64P_GLIDENUI
	api().GetSharedDataPath(strSharedIniFolderPath);
	api().GetUserConfigPath(strIniFolderPath);
#else
	api().FindPluginPath(strSharedIniFolderPath);
	api().FindPluginPath(strIniFolderPath);
#endif // M64P_GLIDENUI

	ConfigOpen = true;
	{
		// changes not taken yet are saved, so this window loads them again
		std::lock_guard<std::mutex> lock(s_editedMutex);
		s_editedWaits = false;
	}
	const u32 maxMsaa = dwnd().maxMSAALevel();
	const u32 maxAnisotropy = dwnd().maxAnisotropy();
	const bool bRestart = RunConfig(s_edited, parent, strIniFolderPath, strSharedIniFolderPath, api().isRomOpen() ? RSP.romname : nullptr, maxMsaa, maxAnisotropy);
	if (s_edited.generalEmulation.enableCustomSettings != 0)
		LoadCustomRomSettings(s_edited, strIniFolderPath, strSharedIniFolderPath, RSP.romname);
	s_edited.validate();
	s_edited.frameBufferEmulation.byteCompareLite = RmgkIniByteCompareLite(strSharedIniFolderPath, RSP.romname) != 0 ? 1 : 0;
	{
		std::lock_guard<std::mutex> lock(s_editedMutex);
		s_editedRestart |= bRestart;
		s_editedWaits = true;
	}
	ConfigOpen = false;
}

void Config_TakeChanges()
{
	if (!s_editedWaits)
		return;

	bool bRestart = false;
	{
		std::lock_guard<std::mutex> lock(s_editedMutex);
		if (!s_editedWaits)
			return; // the window was opened again
		const u32 hacks = config.generalEmulation.hacks; // set when the game was opened
		config = s_edited;
		config.generalEmulation.hacks = hacks;
		bRestart = s_editedRestart;
		s_editedRestart = false;
		s_editedWaits = false;
	}
	FBTransitions_SettingsReloaded();
	if (bRestart)
		dwnd().restart();
}

void Config_LoadConfig()
{
	wchar_t strIniFolderPath[PLUGIN_PATH_SIZE];
	wchar_t strSharedIniFolderPath[PLUGIN_PATH_SIZE];

#ifdef M64P_GLIDENUI
	api().GetSharedDataPath(strSharedIniFolderPath);
	api().GetUserConfigPath(strIniFolderPath);
#else
	api().FindPluginPath(strSharedIniFolderPath);
	api().FindPluginPath(strIniFolderPath);
#endif // M64P_GLIDENUI

	{
		// loaded from the files here
		std::lock_guard<std::mutex> lock(s_editedMutex);
		s_editedWaits = false;
		s_editedRestart = false;
	}
	LoadConfig(config, strIniFolderPath, strSharedIniFolderPath);
	if (config.generalEmulation.enableCustomSettings != 0)
		LoadCustomRomSettings(config, strIniFolderPath, strSharedIniFolderPath, RSP.romname);
	config.validate();
	// RMG-K lockstep: the store gate from the game's shipped ini entry only (FrameBufferSplit.h)
	FBSplit_SetStoreGate(RmgkIniStoreGate(strSharedIniFolderPath, RSP.romname) != 0);
	// RMG-K byte compare lite: the game's shipped ini entry only (Config.h)
	config.frameBufferEmulation.byteCompareLite = RmgkIniByteCompareLite(strSharedIniFolderPath, RSP.romname) != 0 ? 1 : 0;
}
