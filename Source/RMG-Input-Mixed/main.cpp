// RMG-Input-Mixed: lets each player use their own controller type. The core
// loads this one input plugin; it loads the plugin of each type a player uses
// (RMG-Input for USB controllers and the keyboard, raphnetraw, RMG-Input-GCA)
// and hands every player's calls to the plugin for their type. Only used while
// the players' types differ: with one type, that type's plugin is loaded as is.
#define CORE_PLUGIN
#define M64P_PLUGIN_PROTOTYPES 1
#define INPUT_PLUGIN_API_VERSION 0x020100

#include <RMG-Core/m64p/api/m64p_common.h>
#include <RMG-Core/m64p/api/m64p_plugin.h>
#include <RMG-Core/m64p/api/m64p_custom.h>
#include <RMG-Core/m64p/api/m64p_types.h>

#include <RMG-Core/Directories.hpp>
#include <RMG-Core/Settings.hpp>
#include <RMG-Core/Library.hpp>
#include <RMG-Core/Plugins.hpp>

#include <RMG-Input-GCA/Adapter.hpp>

#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

namespace
{
enum Type
{
    Usb = 0,
    Raphnet = 1,
    Gamecube = 2,
    TypeCount = 3
};

const char* const kTypeNames[TypeCount] = {"USB/keyboard", "raphnet", "GameCube"};
#ifdef _WIN32
const char* const kFiles[TypeCount] = {"RMG-Input.dll", "mupen64plus-input-raphnetraw.dll", "RMG-Input-GCA.dll"};
#elif defined(__APPLE__)
const char* const kFiles[TypeCount] = {"RMG-Input.dylib", "mupen64plus-input-raphnetraw.dylib", "RMG-Input-GCA.dylib"};
#else
const char* const kFiles[TypeCount] = {"RMG-Input.so", "mupen64plus-input-raphnetraw.so", "RMG-Input-GCA.so"};
#endif

using PadSample = void (*)(std::uint64_t, std::uint32_t);
using ArmPadSamples = void (CALL*)(int, std::uint64_t, PadSample);
using ArmRaphnetPadSamples = void (CALL*)(int, std::uint64_t, PadSample);
using PadSchedule = int (CALL*)(int, int*, int*, int*);
using PadStateAge = int (CALL*)(int);
using SetOwned = void (CALL*)(int);
using ConfigureLive = m64p_error (CALL*)(void (*)(void*), void*);
using ReadGamecube = void (CALL*)(int, GameCubeAdapterControllerState&);
using SetHealthCallback = void (CALL*)(void (*)(int));
using PauseMonitoring = void (CALL*)(int);
using EndSession = void (CALL*)(void);
using SetRumble = int (CALL*)(int, int);
using GetPak = int (CALL*)(int);

struct SubPlugin
{
    CoreLibraryHandle handle = nullptr;
    ptr_PluginShutdown shutdown = nullptr;
    ptr_InitiateControllers initiate = nullptr;
    ptr_GetKeys getKeys = nullptr;
    ptr_ControllerCommand command = nullptr;
    ptr_ReadController read = nullptr;
    ptr_RomOpen romOpen = nullptr;
    ptr_RomClosed romClosed = nullptr;
    ptr_SDL_KeyDown keyDown = nullptr;
    ptr_SDL_KeyUp keyUp = nullptr;
    ArmPadSamples armPadSamples = nullptr;
    ArmRaphnetPadSamples armRaphnetPadSamples = nullptr;
    PadSchedule schedule = nullptr;
    PadStateAge stateAge = nullptr;
    SetOwned setOwned = nullptr;
    ConfigureLive configureLive = nullptr;
    ReadGamecube readGamecube = nullptr;
    SetHealthCallback setHealthCallback = nullptr;
    PauseMonitoring pauseMonitoring = nullptr;
    EndSession endSession = nullptr;
    SetRumble setRumble = nullptr;
    GetPak getPak = nullptr;
    // what this plugin made of the controllers: the core's own entries are
    // copied from here for the players this plugin plays
    std::array<CONTROL, 4> controls{};
};

std::recursive_mutex l_Mutex;
// Libraries stay loaded once opened, as RMG-Core keeps its plugins: one that
// stopped may still have its threads' objects waiting to be deleted.
std::array<CoreLibraryHandle, TypeCount> l_Libraries{};
bool l_Started = false;
m64p_dynlib_handle l_CoreHandle = nullptr;
void* l_DebugContext = nullptr;
void (*l_DebugCallback)(void*, int, const char*) = nullptr;
std::array<SubPlugin, TypeCount> l_Plugins;
std::array<int, 4> l_Types{};
CONTROL* l_CoreControls = nullptr;
// the core's entries as last exchanged with the playing plugin
std::array<CONTROL, 4> l_Exchanged{};
void (*l_HealthCallback)(int) = nullptr;
int l_MonitoringPaused = 0;

void debug_message(int level, const std::string& message)
{
    if (l_DebugCallback != nullptr)
    {
        l_DebugCallback(l_DebugContext, level, message.c_str());
    }
}

template <typename T> T symbol(CoreLibraryHandle handle, const char* name)
{
    return reinterpret_cast<T>(CoreGetLibrarySymbol(handle, name));
}

// Each player's type as saved; USB/keyboard where it's missing.
std::array<int, 4> saved_types(void)
{
    const std::vector<int> saved = CoreSettingsGetIntListValue(SettingsID::GUI_InputPlayerTypes);
    std::array<int, 4> types{};
    for (size_t i = 0; i < types.size(); i++)
    {
        types[i] = i < saved.size() && saved[i] >= 0 && saved[i] < TypeCount ? saved[i] : Usb;
    }
    return types;
}

CONTROL empty_control(void)
{
    CONTROL control{};
    control.Present = 0;
    control.RawData = 0;
    control.Plugin = PLUGIN_NONE;
    control.Type = CONT_TYPE_STANDARD;
    return control;
}

void unload(int type)
{
    SubPlugin& plugin = l_Plugins[static_cast<size_t>(type)];
    if (plugin.handle == nullptr)
    {
        return;
    }
    // it may be loaded on its own next, for all four players
    if (plugin.setOwned != nullptr)
    {
        plugin.setOwned(0xf);
    }
    plugin.shutdown();
    plugin = SubPlugin{};
    if (type == Raphnet && l_HealthCallback != nullptr)
    {
        l_HealthCallback(0); // no adapter to warn about any more
    }
    debug_message(M64MSG_VERBOSE, std::string("RMG-Input-Mixed: unloaded the ") + kTypeNames[type] + " plugin");
}

bool load(int type)
{
    SubPlugin& plugin = l_Plugins[static_cast<size_t>(type)];
    if (plugin.handle != nullptr)
    {
        return true;
    }

    const std::filesystem::path path = CoreGetPluginDirectory() / "Input" / kFiles[type];
    CoreLibraryHandle& handle = l_Libraries[static_cast<size_t>(type)];
    if (handle == nullptr)
    {
        handle = CoreOpenLibrary(path);
    }
    if (handle == nullptr)
    {
        debug_message(M64MSG_ERROR, "RMG-Input-Mixed: can't load " + path.string() + ": " + CoreGetLibraryError());
        return false;
    }

    SubPlugin loaded;
    loaded.handle = handle;
    const auto startup = symbol<ptr_PluginStartup>(handle, "PluginStartup");
    loaded.shutdown = symbol<ptr_PluginShutdown>(handle, "PluginShutdown");
    loaded.initiate = symbol<ptr_InitiateControllers>(handle, "InitiateControllers");
    loaded.getKeys = symbol<ptr_GetKeys>(handle, "GetKeys");
    loaded.command = symbol<ptr_ControllerCommand>(handle, "ControllerCommand");
    loaded.read = symbol<ptr_ReadController>(handle, "ReadController");
    loaded.romOpen = symbol<ptr_RomOpen>(handle, "RomOpen");
    loaded.romClosed = symbol<ptr_RomClosed>(handle, "RomClosed");
    loaded.keyDown = symbol<ptr_SDL_KeyDown>(handle, "SDL_KeyDown");
    loaded.keyUp = symbol<ptr_SDL_KeyUp>(handle, "SDL_KeyUp");
    loaded.armPadSamples = symbol<ArmPadSamples>(handle, "InputArmPadSamples");
    loaded.armRaphnetPadSamples = symbol<ArmRaphnetPadSamples>(handle, "RaphnetArmControllerPadSamples");
    loaded.schedule = symbol<PadSchedule>(handle, "InputGetPadSchedule");
    loaded.stateAge = symbol<PadStateAge>(handle, "InputGetPadStateAgeUs");
    loaded.setOwned = symbol<SetOwned>(handle, "RMGKInputSetOwnedControllers");
    loaded.configureLive = symbol<ConfigureLive>(handle, "RMGInputConfigureLive");
    loaded.readGamecube = symbol<ReadGamecube>(handle, "RMGGameCubeReadControllerState");
    loaded.setHealthCallback = symbol<SetHealthCallback>(handle, "RaphnetSetHealthCallback");
    loaded.pauseMonitoring = symbol<PauseMonitoring>(handle, "RaphnetPauseMonitoring");
    loaded.endSession = symbol<EndSession>(handle, "RaphnetEndSession");
    loaded.setRumble = symbol<SetRumble>(handle, "RMGKInputSetRumble");
    loaded.getPak = symbol<GetPak>(handle, "RMGKInputGetPak");

    if (startup == nullptr || loaded.shutdown == nullptr || loaded.initiate == nullptr || loaded.getKeys == nullptr ||
        loaded.command == nullptr || loaded.read == nullptr || loaded.romOpen == nullptr || loaded.romClosed == nullptr ||
        loaded.keyDown == nullptr || loaded.keyUp == nullptr)
    {
        debug_message(M64MSG_ERROR, "RMG-Input-Mixed: " + path.string() + " isn't an input plugin");
        return false;
    }

    const m64p_error ret = startup(l_CoreHandle, l_DebugContext, l_DebugCallback);
    if (ret != M64ERR_SUCCESS)
    {
        debug_message(M64MSG_ERROR, "RMG-Input-Mixed: " + path.string() + " didn't start (" + std::to_string(ret) + ")");
        loaded.shutdown();
        return false;
    }

    // what the frontend asked of the raphnet plugin, before this one loaded it
    if (loaded.pauseMonitoring != nullptr && l_MonitoringPaused)
    {
        loaded.pauseMonitoring(1);
    }
    if (loaded.setHealthCallback != nullptr && l_HealthCallback != nullptr)
    {
        loaded.setHealthCallback(l_HealthCallback);
    }

    plugin = loaded;
    debug_message(M64MSG_INFO, std::string("RMG-Input-Mixed: loaded ") + kFiles[type] + " for the " + kTypeNames[type] + " players");
    return true;
}

// The players of a type, bit 0 for player 1.
int owned_mask(int type)
{
    int owned = 0;
    for (int i = 0; i < 4; i++)
    {
        if (l_Types[static_cast<size_t>(i)] == type) owned |= 1 << i;
    }
    return owned;
}

// Loads the plugin of each type a player uses, and lets go of the others.
void apply_types(const std::array<int, 4>& types)
{
    l_Types = types;
    for (int type = 0; type < TypeCount; type++)
    {
        bool used = false;
        for (int player : types)
        {
            used = used || player == type;
        }
        if (used)
        {
            load(type);
        }
        else
        {
            unload(type);
        }
    }
    for (int type = 0; type < TypeCount; type++)
    {
        SubPlugin& plugin = l_Plugins[static_cast<size_t>(type)];
        if (plugin.setOwned != nullptr)
        {
            plugin.setOwned(owned_mask(type));
        }
    }
}

SubPlugin* player_plugin(int control)
{
    if (control < 0 || control >= 4)
    {
        return nullptr;
    }
    SubPlugin& plugin = l_Plugins[static_cast<size_t>(l_Types[static_cast<size_t>(control)])];
    return plugin.handle != nullptr ? &plugin : nullptr;
}

// The core switches a controller's pak itself (and turns one it can't have
// into none); the playing plugin needs to see that before it's called.
void controls_to_plugin(SubPlugin& plugin, int control)
{
    if (l_CoreControls == nullptr)
    {
        return;
    }
    CONTROL& core = l_CoreControls[control];
    CONTROL& exchanged = l_Exchanged[static_cast<size_t>(control)];
    if (core.Plugin != exchanged.Plugin)
    {
        plugin.controls[static_cast<size_t>(control)].Plugin = core.Plugin;
        exchanged.Plugin = core.Plugin;
    }
}

// And the plugin can unplug a controller or switch its pak while the game
// runs; the core reads those after each call.
void controls_to_core(SubPlugin& plugin, int control)
{
    if (l_CoreControls == nullptr)
    {
        return;
    }
    const CONTROL& own = plugin.controls[static_cast<size_t>(control)];
    CONTROL& exchanged = l_Exchanged[static_cast<size_t>(control)];
    if (own.Present != exchanged.Present || own.Plugin != exchanged.Plugin)
    {
        l_CoreControls[control].Present = own.Present;
        l_CoreControls[control].Plugin = own.Plugin;
        exchanged.Present = own.Present;
        exchanged.Plugin = own.Plugin;
    }
}

struct LiveChain
{
    std::vector<ConfigureLive> steps;
    size_t next = 0;
    void (*showDialog)(void*) = nullptr;
    void* context = nullptr;
    m64p_error result = M64ERR_SUCCESS;
};

// Each plugin that can be configured while a game runs gets ready for it in
// turn; the last one shows the dialog.
void live_chain_step(void* data)
{
    LiveChain& chain = *static_cast<LiveChain*>(data);
    if (chain.next < chain.steps.size())
    {
        const ConfigureLive step = chain.steps[chain.next++];
        const m64p_error result = step(live_chain_step, data);
        if (result != M64ERR_SUCCESS && chain.result == M64ERR_SUCCESS)
        {
            chain.result = result;
        }
        return;
    }
    chain.showDialog(chain.context);
}
} // namespace

//
// Basic plugin functions
//

EXPORT m64p_error CALL PluginStartup(m64p_dynlib_handle CoreLibHandle, void* Context, void (*DebugCallback)(void*, int, const char*))
{
    std::lock_guard<std::recursive_mutex> lock(l_Mutex);
    if (l_Started)
    {
        return M64ERR_ALREADY_INIT;
    }
    l_CoreHandle = CoreLibHandle;
    l_DebugContext = Context;
    l_DebugCallback = DebugCallback;
    l_Started = true;
    // Loaded now, so that the raphnet plugin can tell about a slow adapter
    // before a game starts, as it does when it's loaded on its own.
    apply_types(saved_types());
    return M64ERR_SUCCESS;
}

EXPORT m64p_error CALL PluginShutdown(void)
{
    std::lock_guard<std::recursive_mutex> lock(l_Mutex);
    if (!l_Started)
    {
        return M64ERR_NOT_INIT;
    }
    for (int type = 0; type < TypeCount; type++)
    {
        unload(type);
    }
    l_CoreControls = nullptr;
    l_Started = false;
    return M64ERR_SUCCESS;
}

EXPORT m64p_error CALL PluginGetVersion(m64p_plugin_type* pluginType, int* pluginVersion,
    int* apiVersion, const char** pluginNamePtr, int* capabilities)
{
    if (pluginType != nullptr)
    {
        *pluginType = M64PLUGIN_INPUT;
    }
    if (pluginVersion != nullptr)
    {
        *pluginVersion = 0x010000;
    }
    if (apiVersion != nullptr)
    {
        *apiVersion = INPUT_PLUGIN_API_VERSION;
    }
    if (pluginNamePtr != nullptr)
    {
        *pluginNamePtr = "RMG-K - Mixed Controller Types";
    }
    if (capabilities != nullptr)
    {
        *capabilities = 0;
    }
    return M64ERR_SUCCESS;
}

//
// Input plugin functions
//

EXPORT void CALL InitiateControllers(CONTROL_INFO ControlInfo)
{
    std::lock_guard<std::recursive_mutex> lock(l_Mutex);
    // Input settings may have changed since the last game.
    apply_types(saved_types());
    l_CoreControls = ControlInfo.Controls;

    std::string summary = "RMG-Input-Mixed: controller types:";
    for (int type = 0; type < TypeCount; type++)
    {
        SubPlugin& plugin = l_Plugins[static_cast<size_t>(type)];
        if (plugin.handle == nullptr)
        {
            continue;
        }
        plugin.controls.fill(empty_control());
        CONTROL_INFO info = ControlInfo;
        info.Controls = plugin.controls.data();
        plugin.initiate(info);
    }

    for (int i = 0; i < 4; i++)
    {
        SubPlugin* plugin = player_plugin(i);
        const CONTROL control = plugin != nullptr ? plugin->controls[static_cast<size_t>(i)] : empty_control();
        if (l_CoreControls != nullptr)
        {
            l_CoreControls[i] = control;
        }
        l_Exchanged[static_cast<size_t>(i)] = control;
        summary += " player " + std::to_string(i + 1) + " " + kTypeNames[l_Types[static_cast<size_t>(i)]] +
            (plugin == nullptr ? " (not loaded)" : control.Present ? (control.RawData ? " (raw)" : "") : " (none)");
        summary += i < 3 ? "," : "";
    }
    debug_message(M64MSG_INFO, summary);
}

EXPORT void CALL GetKeys(int Control, BUTTONS* Keys)
{
    SubPlugin* plugin = player_plugin(Control);
    if (plugin == nullptr)
    {
        if (Keys != nullptr) Keys->Value = 0;
        return;
    }
    controls_to_plugin(*plugin, Control);
    plugin->getKeys(Control, Keys);
    controls_to_core(*plugin, Control);
}

EXPORT void CALL ControllerCommand(int Control, unsigned char* Command)
{
    if (Control == -1)
    { // the end of the PIF's commands: every plugin may be waiting for it
        for (SubPlugin& plugin : l_Plugins)
        {
            if (plugin.handle != nullptr) plugin.command(-1, Command);
        }
        return;
    }
    SubPlugin* plugin = player_plugin(Control);
    if (plugin == nullptr)
    {
        return;
    }
    controls_to_plugin(*plugin, Control);
    plugin->command(Control, Command);
    controls_to_core(*plugin, Control);
}

EXPORT void CALL ReadController(int Control, unsigned char* Command)
{
    if (Control == -1)
    { // raphnetraw exchanges a frame's raw commands with its adapter here
        for (SubPlugin& plugin : l_Plugins)
        {
            if (plugin.handle != nullptr) plugin.read(-1, Command);
        }
        return;
    }
    SubPlugin* plugin = player_plugin(Control);
    if (plugin != nullptr)
    {
        plugin->read(Control, Command);
    }
}

EXPORT int CALL RomOpen(void)
{
    int opened = 1;
    for (SubPlugin& plugin : l_Plugins)
    {
        if (plugin.handle != nullptr && !plugin.romOpen()) opened = 0;
    }
    return opened;
}

EXPORT void CALL RomClosed(void)
{
    for (SubPlugin& plugin : l_Plugins)
    {
        if (plugin.handle != nullptr) plugin.romClosed();
    }
}

EXPORT void CALL SDL_KeyDown(int keymod, int keysym)
{
    for (SubPlugin& plugin : l_Plugins)
    {
        if (plugin.handle != nullptr) plugin.keyDown(keymod, keysym);
    }
}

EXPORT void CALL SDL_KeyUp(int keymod, int keysym)
{
    for (SubPlugin& plugin : l_Plugins)
    {
        if (plugin.handle != nullptr) plugin.keyUp(keymod, keysym);
    }
}

//
// RMG-K extensions, each handed to the plugin of the player it's about
//

// Input settings were saved: load what the players' types need now, on the
// UI thread, instead of when the next game starts.
extern "C" EXPORT void CALL RMGKInputSettingsChanged(void)
{
    std::lock_guard<std::recursive_mutex> lock(l_Mutex);
    if (l_Started)
    {
        apply_types(saved_types());
    }
}

extern "C" EXPORT void CALL InputArmPadSamples(int control, std::uint64_t ticket, PadSample publish)
{
    SubPlugin* plugin = player_plugin(control);
    if (plugin == nullptr)
    {
        return;
    }
    if (plugin->armPadSamples != nullptr)
    {
        plugin->armPadSamples(control, ticket, publish);
    }
    else if (plugin->armRaphnetPadSamples != nullptr)
    {
        plugin->armRaphnetPadSamples(control, ticket, publish);
    }
}

extern "C" EXPORT int CALL InputGetPadSchedule(int control, int* intervalUs, int* dueInUs, int* marginUs)
{
    SubPlugin* plugin = player_plugin(control);
    if (plugin == nullptr || plugin->schedule == nullptr)
    {
        if (intervalUs != nullptr) *intervalUs = 0;
        if (dueInUs != nullptr) *dueInUs = 0;
        if (marginUs != nullptr) *marginUs = 0;
        return 0;
    }
    return plugin->schedule(control, intervalUs, dueInUs, marginUs);
}

extern "C" EXPORT int CALL InputGetPadStateAgeUs(int control)
{
    SubPlugin* plugin = player_plugin(control);
    return plugin != nullptr && plugin->stateAge != nullptr ? plugin->stateAge(control) : -1;
}

// An online match's rumble pak (RMG-Core's NetplayControllers.hpp).
extern "C" EXPORT int CALL RMGKInputSetRumble(int control, int on)
{
    SubPlugin* plugin = player_plugin(control);
    return plugin != nullptr && plugin->setRumble != nullptr ? plugin->setRumble(control, on) : 0;
}

// The pak in a player's own controller, where their plugin can tell (the
// raphnet plugin's RMGKInputGetPak), else -1; also -1 rather than waiting
// while the plugins are being set up (a game starting, or new settings).
extern "C" EXPORT int CALL RMGKInputGetPak(int control)
{
    std::unique_lock<std::recursive_mutex> lock(l_Mutex, std::try_to_lock);
    if (!lock.owns_lock())
    {
        return -1;
    }
    SubPlugin* plugin = player_plugin(control);
    return plugin != nullptr && plugin->getPak != nullptr ? plugin->getPak(control) : -1;
}

extern "C" EXPORT void CALL RaphnetSetHealthCallback(void (*callback)(int))
{
    std::lock_guard<std::recursive_mutex> lock(l_Mutex);
    l_HealthCallback = callback;
    SubPlugin& raphnet = l_Plugins[Raphnet];
    if (raphnet.setHealthCallback != nullptr)
    {
        raphnet.setHealthCallback(callback);
    }
}

extern "C" EXPORT void CALL RaphnetPauseMonitoring(int pause)
{
    std::lock_guard<std::recursive_mutex> lock(l_Mutex);
    l_MonitoringPaused = pause;
    SubPlugin& raphnet = l_Plugins[Raphnet];
    if (raphnet.pauseMonitoring != nullptr)
    {
        raphnet.pauseMonitoring(pause);
    }
}

extern "C" EXPORT void CALL RaphnetEndSession(void)
{
    std::lock_guard<std::recursive_mutex> lock(l_Mutex);
    SubPlugin& raphnet = l_Plugins[Raphnet];
    if (raphnet.endSession != nullptr)
    {
        raphnet.endSession();
    }
}

// Input settings can open during a game unless a player reads a raphnet
// adapter: that plugin can't let go of it while it plays.
extern "C" EXPORT int CALL RMGInputCanConfigureLive(void)
{
    std::lock_guard<std::recursive_mutex> lock(l_Mutex);
    if (l_Plugins[Raphnet].handle != nullptr)
    {
        return 0;
    }
    for (const SubPlugin& plugin : l_Plugins)
    {
        if (plugin.configureLive != nullptr) return 1;
    }
    return 0;
}

extern "C" EXPORT m64p_error CALL RMGInputConfigureLive(void (*showDialog)(void*), void* context)
{
    if (showDialog == nullptr)
    {
        return M64ERR_INPUT_ASSERT;
    }
    LiveChain chain;
    {
        std::lock_guard<std::recursive_mutex> lock(l_Mutex);
        for (const SubPlugin& plugin : l_Plugins)
        {
            if (plugin.configureLive != nullptr) chain.steps.push_back(plugin.configureLive);
        }
    }
    if (chain.steps.empty())
    {
        return M64ERR_UNSUPPORTED;
    }
    chain.showDialog = showDialog;
    chain.context = context;
    live_chain_step(&chain);
    return chain.result;
}

extern "C" EXPORT void CALL RMGGameCubeReadControllerState(int port, GameCubeAdapterControllerState& state)
{
    SubPlugin& gamecube = l_Plugins[Gamecube];
    if (gamecube.readGamecube != nullptr)
    {
        gamecube.readGamecube(port, state);
        return;
    }
    state = GameCubeAdapterControllerState{};
}
