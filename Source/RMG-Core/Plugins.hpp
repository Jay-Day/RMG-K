/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef CORE_PLUGINS_HPP
#define CORE_PLUGINS_HPP

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

enum class CorePluginType
{
    Rsp = 1,
    Gfx = 2,
    Audio = 3,
    Input = 4,
    Count = 4,
    Invalid,
};

struct CorePlugin
{
    std::string    File;
    std::string    Name;
    CorePluginType Type;
};

// retrieves all available plugins
std::vector<CorePlugin> CoreGetAllPlugins(void);

// applies updated plugin settings,
// i.e when you've changed a plugin
bool CoreApplyPluginSettings(void);

// applies ROM plugin settings,
// i.e when you launch a ROM
bool CoreApplyRomPluginSettings(void);

// checks wether all plugins are
// hooked and ready for emulation
bool CoreArePluginsReady(void);

// retrieves the file and name of the currently
// loaded plugin of given type, returns false
// when none is loaded
bool CorePluginsGetCurrent(CorePluginType type, CorePlugin& plugin);

// returns wether the currently used plugin
// of given type has a config GUI
bool CorePluginsHasConfig(CorePluginType type);

// opens the config GUI for the currently
// used plugin of given type
bool CorePluginsOpenConfig(CorePluginType type, void* parent = nullptr);

// Runs the frontend's binding editor through the active plugin. The dialog
// receives a raw adapter state reader when the native GameCube plugin is active.
struct GameCubeAdapterControllerState;
using ReadGameCubeControllerState = void (*)(int port, GameCubeAdapterControllerState& state);
using ShowLiveInputDialog = void (*)(void* context, ReadGameCubeControllerState readGameCubeState);
bool CorePluginsCanConfigureInputLive(void);
bool CorePluginsConfigureInputLive(ShowLiveInputDialog showDialog, void* context);

// The input plugin that lets players use different controller types: the core
// loads it, and it hands each player's calls to the plugin for their type.
#ifdef _WIN32
#define CORE_MIXED_INPUT_PLUGIN "RMG-Input-Mixed.dll"
#elif defined(__APPLE__)
#define CORE_MIXED_INPUT_PLUGIN "RMG-Input-Mixed.dylib"
#else
#define CORE_MIXED_INPUT_PLUGIN "RMG-Input-Mixed.so"
#endif
bool CoreIsMixedInputPlugin(const std::string& file);
// Each player's controller type, 0 USB/keyboard, 1 raphnet, 2 GameCube: the
// configured input plugin's for every player, or with the mixed plugin, each
// player's own.
std::array<int, 4> CoreGetInputPlayerTypes(void);
// The same with this input plugin in place of the configured one, such as the
// one that's running (CorePluginsGetCurrent), which a game can override.
std::array<int, 4> CoreGetInputPlayerTypes(const std::string& file);
// Tells the loaded mixed plugin that the players' types were saved, so it loads
// what they need now. Does nothing with another input plugin.
void CorePluginsInputSettingsChanged(void);
// Turns the rumble of this PC's controller (0-3, its player in the input
// settings) on or off for an online match's rumble pak. False when the input
// plugin can't.
bool CorePluginsInputSetRumble(int controller, bool on);
// The pak in this PC's controller (0-3), where the input plugin can tell (the
// raphnet plugin): 0 none, 1 another pak than a Rumble Pak (a Controller
// Pak), 2 a Rumble Pak; -1 not known. Doesn't wait on the controller.
int CorePluginsInputGetPak(int controller);

// returns wether the currently used plugin
// of the given type has a ROM config GUI
bool CorePluginsHasROMConfig(CorePluginType type);

// opens the ROM config GUI for the currently
// used plugin of given type
bool CorePluginsOpenROMConfig(CorePluginType type, void* parent = nullptr, std::filesystem::path file = "");

// attaches all used plugins
bool CoreAttachPlugins(void);

// detaches all used plugins
bool CoreDetachPlugins(void);

// shuts down all currently used plugins
bool CorePluginsShutdown(void);

// Asks the graphics plugin to skip rendering display lists where the game can't
// tell, while a recording fast-forwards. Returns false when the plugin can't.
// skipped/rendered receive the display lists skipped and still rendered since the last call.
bool CorePluginsSetGfxSkipRendering(bool skip, unsigned int* skipped = nullptr, unsigned int* rendered = nullptr);

// The same for the frames a rollback re-simulates and never shows. The plugin
// only skips while its drawing can't change what the game sees. Returns false
// when the plugin can't.
bool CorePluginsSetGfxSkipHiddenRendering(bool skip);

// Tells the graphics plugin the rollback session's number of the frame about to run, shown or
// re-simulated, so it knows a frame it already drew. -1 when the session ends.
void CorePluginsSetGfxSessionFrame(int frame);

// the re-run frame about to run (CorePluginsSetGfxSessionFrame): 1 it draws for real, 2 its lists are skipped and what
// its run before drew and copied stands, 0 its draws are dropped
int CorePluginsGetGfxRerunDraws(void);

// the frame to re-run from once more, drawing, or -1: a picture was taken
// from draws a re-run had dropped, or the game holds one. oldest: the first
// frame that can still run again
int CorePluginsTakeGfxRedrawFrame(int oldest);

// those frames could not be run
void CorePluginsGfxRedrawNotRun(void);

// A function the graphics plugin exports by that name, or nullptr.
void* CorePluginsGetGfxSymbol(const char* name);

// Smash 64 camera smoothing (Settings, Netplay, Enhancements): after a
// rollback the graphics plugin eases the battle camera to where the corrected
// game puts it instead of letting it jump. Drawing only, on this PC only: it
// never writes game memory, and nothing about it is sent to other players or
// kept in a match, its replay or its states, so players with it on and off
// stay in sync. Only GLideN64 has it, with frame buffer emulation off.
//
// Tells the graphics plugin to turn it on when
// SettingsID::Netplay_SmashCameraSmoothing is on and the ROM's header is
// Super Smash Bros. 64's (game ID ?AL?, Smash Remix included), else off.
// romOpened: CoreStartEmulation, with the ROM just opened, which decides
// whether the ROM counts; otherwise (the setting changed) the ROM of the last
// start counts. Takes effect at the next display list. Returns false when the
// plugin can't (not GLideN64), changing nothing.
bool CoreApplyCameraSmoothSetting(bool romOpened = false);

// Smash 64 music volume and reverb: changes this PC's copy of the game's sound
// in the HLE RSP plugin, for RMG-Audio to play. Game memory is never written,
// and nothing about it is sent to other players or kept in a match or its
// states. Super Smash Bros. (US, JP) and hacks of the US release that keep its
// header, such as Smash Remix.
//
// Applies SettingsID::Audio_SmashMusicVolume and Audio_SmashReverb.
// romOpened: CoreStartEmulation, with the ROM just opened, which decides
// whether the ROM counts; otherwise (the settings changed) the ROM of the last
// start counts. Heard within a frame or two. Returns false when the ROM or a
// plugin can't.
bool CoreApplySmashVolumeSettings(bool romOpened = false);

// The reverb on the music, as kept in the settings.
enum class CoreSmashReverb
{
    Original = 0, // the game's own
    Studio   = 1  // RMG-Audio's
};

// The same with this music volume, 0 to 100, and reverb, leaving the settings
// alone (a slider being dragged).
bool CoreSetSmashVolumes(int music, CoreSmashReverb reverb);

// Whether the plugins in use can, whatever the ROM.
bool CoreHasSmashVolumes(void);

// Whether they can with the running ROM, or any ROM if none is running.
bool CoreCanSetSmashVolumes(void);

// The audio plugin's volume and whether it's muted, if it's the one the
// Audio_Volume setting is for. Returns false for any other plugin.
bool CorePluginsGetVolume(int& volume, bool& muted);

#ifdef CORE_INTERNAL
// A rollback state was saved to or loaded from this buffer.
void CoreSmashVolumesStateSaved(const void* buffer, int frame);
void CoreSmashVolumesStateLoaded(const void* buffer, int frame);

// The console was reset, or any other state was loaded.
void CoreSmashVolumesReset(void);
#endif // CORE_INTERNAL

// Hands a graphics plugin that renders with Vulkan the hooks it calls to have
// the app's on-screen display drawn into its frames (see VulkanOverlay.h).
// Returns false when the plugin can't.
struct RmgkVulkanOverlayHooks;
bool CorePluginsSetGfxVulkanOverlay(const RmgkVulkanOverlayHooks* hooks);

// Prepares the loaded plugins for a session that has to stay in sync with
// other machines (netplay, replays), or puts them back for normal play.
// Synced: loads the RSP plugin that matches the loaded graphics plugin
// (HLE for GLideN64, cxd4 for the others; the user's RSP setting is left
// alone and comes back with CoreApplyPluginSettings) and has the graphics
// plugin use the shared interrupt timing.
bool CorePluginsApplyNetplayMode(bool synced);

// With the plugins attached: lets the loaded RSP plugin reach the bytes of RAM
// past 8 MB the game is about to run with (see CoreNetplayGameOptions::ExtraRam).
// Returns false, with an error, when it can't.
bool CorePluginsSetRspExtraRam(uint32_t size);

// Whether the loaded graphics plugin writes RDRAM only with the CPU, inside its
// plugin calls, so the core's RDRAM write tracking (rollback delta saves) sees
// every write. False for plugins it doesn't know.
bool CorePluginsGfxRdramWritesTracked(void);

// Whether the loaded graphics plugin has frame buffer emulation on: 1 on, 0 off,
// -1 when the plugin has no such setting (ParaLLEl-RDP, angrylion) or none is
// loaded. For GLideN64 this is the user's setting for the open ROM, including
// its per-game custom settings, not counting the temporary forcing for Smash 64's
// results transition.
int CorePluginsGetGfxFrameBufferEmulation(void);

// The shape of the picture the loaded graphics plugin draws, centered in its
// window: its width over its height, 0 when it fills the whole window, or -1
// for a plugin whose placement isn't known.
float CorePluginsGetGfxPictureAspect(void);

bool CoreRaphnetAutoUsesCache(void);
// The raphnet adapter ports a controller answers on, as the plugin numbers
// them: bit zero is the first adapter's first port. Players pick their port in
// Input settings (RaphnetRaw_Player1AdapterPort to Player4).
unsigned CoreRaphnetRespondingPorts(void);
bool CoreHasRaphnetLatencyWarning(void);
using RaphnetHintCallback = void (*)(std::uint64_t, unsigned int, unsigned int);
using RaphnetArmHint = void (*)(std::uint64_t, unsigned int, RaphnetHintCallback);
RaphnetArmHint CoreGetRaphnetArmHint();
// Pad samples use rollback input order (two button bytes, signed X, signed Y).
using InputPadSample = void (*)(std::uint64_t, std::uint32_t);
using ArmInputPadSamples = void (*)(int control, std::uint64_t ticket, InputPadSample);
ArmInputPadSamples CoreGetInputArmPadSamples();
// When the controller's next state is due, from the input plugin's own
// measurements: its report interval, microseconds until the next state is due
// (negative when due but maybe still on its way), and how long after that it
// has usually arrived. Returns 1 when that schedule is steady enough to wait
// for, 0 otherwise. Null when the plugin can't tell.
using InputPadScheduleFn = int (*)(int control, int* intervalUs, int* dueInUs, int* marginUs);
InputPadScheduleFn CoreGetInputPadSchedule();
// How long ago, in microseconds, the input plugin saw the controller's state
// change, or -1 when it can't tell right now. Lock-free, for rollback netplay's
// pad_wait log. Null when the plugin doesn't measure it.
using InputPadStateAgeFn = int (*)(int control);
InputPadStateAgeFn CoreGetInputPadStateAge();
using RaphnetPadSample = InputPadSample;
using RaphnetArmPadSamples = void (*)(std::uint64_t, RaphnetPadSample);
RaphnetArmPadSamples CoreGetRaphnetArmPadSamples();
void CorePauseRaphnetMonitoring(bool pause);

#endif // CORE_PLUGINS_HPP
