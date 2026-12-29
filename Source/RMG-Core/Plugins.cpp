/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#define CORE_INTERNAL
#include "CachedRomHeaderAndSettings.hpp"
#include "Directories.hpp"
#include "RomSettings.hpp"
#include "Emulation.hpp"
#include "RomHeader.hpp"
#include "Callback.hpp"
#include "Settings.hpp"
#include "Library.hpp"
#include "Plugins.hpp"
#include "Error.hpp"

#include "m64p/PluginApi.hpp"
#include "m64p/Api.hpp"

#include <3rdParty/mupen64plus-input-raphnetraw/src/polling_health.h>

#include <filesystem>
#include <algorithm>
#include <cctype>
#include <stdexcept>
#include <cstring>
#include <array>
#include <atomic>
#include <bit>
#include <mutex>

//
// Local Variables
//

static m64p::PluginApi l_Plugins[4];
static std::string     l_PluginFiles[4];
static char l_PluginContext[4][20];
static std::atomic<CoreLibraryHandle> l_LiveInputConfigHandle{nullptr};
static std::atomic<int> l_RaphnetHealth{0};
static std::atomic<int> l_RaphnetMonitorPauseDepth{0};
static void raphnet_health_changed(int state) { l_RaphnetHealth.store(state); }

//
// Local Functions
//

static m64p::PluginApi& get_plugin(CorePluginType type)
{
    if (static_cast<int>(type) < 1 || 
        static_cast<int>(type) > 4)
    {
        throw std::runtime_error("get_plugin: called with invalid type");
    }

    return l_Plugins[static_cast<int>(type) - 1];
}

static CorePluginType get_plugin_type(m64p::PluginApi& plugin)
{
    m64p_error ret;
    m64p_plugin_type m64p_type = M64PLUGIN_NULL;

    ret = plugin.GetVersion(&m64p_type, nullptr, nullptr, nullptr, nullptr);
    if (ret != M64ERR_SUCCESS)
    {
        return CorePluginType::Invalid;
    }

    if (m64p_type < static_cast<int>(CorePluginType::Rsp) || 
        m64p_type > static_cast<int>(CorePluginType::Input))
    {
        return CorePluginType::Invalid;
    }

    return static_cast<CorePluginType>(m64p_type);
}

static std::string get_plugin_name(m64p::PluginApi& plugin, const std::string& filename)
{
    m64p_error ret;
    const char* name = nullptr;
    
    ret = plugin.GetVersion(nullptr, nullptr, nullptr, &name, nullptr);
    if (ret != M64ERR_SUCCESS || 
        name == nullptr)
    {
        return filename;
    }

    return std::string(name);
}

static std::string get_plugin_type_name(CorePluginType type)
{
    std::string name;

    switch (type)
    {
        default:
            name = "Unknown";
            break;
        case CorePluginType::Rsp:
            name = "Rsp";
            break;
        case CorePluginType::Gfx:
            name = "Gfx";
            break;
        case CorePluginType::Audio:
            name = "Audio";
            break;
        case CorePluginType::Input:
            name = "Input";
            break;
    }

    return name + " Plugin";
}

static std::string get_plugin_context_name(CorePluginType type)
{
    std::string name;

    switch (type)
    {
        default:
            name = "[UNKNOWN]";
            break;
        case CorePluginType::Rsp:
            name = "[RSP]   ";
            break;
        case CorePluginType::Gfx:
            name = "[GFX]   ";
            break;
        case CorePluginType::Audio:
            name = "[AUDIO] ";
            break;
        case CorePluginType::Input:
            name = "[INPUT] ";
            break;
    }

    return name;
}

static std::string get_plugin_path(CorePluginType type, std::string settingsValue)
{
    std::string pluginPath;
    std::string path;
    std::string typeName;

    // return an empty string when the value is empty
    if (settingsValue.empty())
    {
        return std::string();
    }

    pluginPath = CoreGetPluginDirectory().string();

    // if the full plugin path is in the settings value,
    // we know it's the old type
    if (settingsValue.find(pluginPath) != std::string::npos)
    {
        return settingsValue;
    }

    switch (type)
    {
    case CorePluginType::Rsp:
        typeName = "RSP";
        break;
    case CorePluginType::Gfx:
        typeName = "GFX";
        break;
    case CorePluginType::Audio:
        typeName = "Audio";
        break;
    case CorePluginType::Input:
        typeName = "Input";
        break;
    default:
        return path;
    }

    path = pluginPath;
    path += CORE_DIR_SEPERATOR_STR;
    path += typeName;
    path += CORE_DIR_SEPERATOR_STR;
    path += settingsValue;

    return path;
}

static bool apply_plugin_settings(const std::array<std::string, 4>& pluginSettings)
{
    std::string       error;
    std::string       settingValue;
    CorePluginType    pluginType;
    CoreLibraryHandle handle;
    m64p_error        ret;

    for (int i = 0; i < static_cast<int>(CorePluginType::Count); i++)
    {
        pluginType = static_cast<CorePluginType>(i + 1);
        settingValue = get_plugin_path(pluginType, pluginSettings[i]);
        if (settingValue.empty())
        { // skip invalid setting value
            continue;
        }

        // copy context string to a c string using strcpy
        std::strcpy(l_PluginContext[i], get_plugin_context_name(pluginType).c_str());

        if (settingValue != l_PluginFiles[i])
        {
            if (pluginType == CorePluginType::Input) l_RaphnetHealth.store(0);
            m64p::PluginApi& plugin = l_Plugins[i];

            // shutdown plugin when hooked
            if (plugin.IsHooked())
            {
                ret = plugin.Shutdown();
                if (ret != M64ERR_SUCCESS)
                {
                    error = "apply_plugin_settings (";
                    error += get_plugin_type_name(pluginType);
                    error += ")->Shutdown() Failed: ";
                    error += m64p::Core.ErrorMessage(ret);
                    CoreSetError(error);
                    return false;
                }

                // reset plugin
                plugin.Unhook();
                if (pluginType == CorePluginType::Input)
                {
                    l_LiveInputConfigHandle.store(nullptr);
                    l_RaphnetHealth.store(0);
                }
            }

            // ensure library file exists
            if (!std::filesystem::is_regular_file(settingValue))
            {
                // force a re-load next time,
                // because we've unhooked
                // the existing one
                l_PluginFiles[i].clear();
                continue;
            }

            // attempt to open the library
            handle = CoreOpenLibrary(settingValue.c_str());
            if (handle == nullptr)
            {
                error = "apply_plugin_settings CoreOpenLibrary Failed: ";
                error += CoreGetLibraryError();
                CoreSetError(error);
                return false;
            }

            // attempt to hook the library
            if (!plugin.Hook(handle))
            {
                error = "apply_plugin_settings (";
                error += get_plugin_type_name(pluginType);
                error += ")->Hook() Failed: ";
                error += plugin.GetLastError();
                CoreSetError(error);
                plugin.Unhook();
                return false;
            }

            // make sure the plugin type is the expected type
            if (get_plugin_type(plugin) != pluginType)
            {
                error = "apply_plugin_settings plugin type ";
                error += get_plugin_type_name(get_plugin_type(plugin));
                error += " doesn't match expected type ";
                error += get_plugin_type_name(pluginType);
                error += "!";
                CoreSetError(error);
                plugin.Unhook();
                return false;
            }

            // attempt to start plugin
            ret = plugin.Startup(m64p::Core.GetHandle(), l_PluginContext[i], CoreDebugCallback);
            if (ret != M64ERR_SUCCESS)
            {
                error = "apply_plugin_settings (";
                error += get_plugin_type_name(pluginType);
                error += ")->Startup() Failed: ";
                error += m64p::Core.ErrorMessage(ret);
                CoreSetError(error);
                plugin.Shutdown();
                plugin.Unhook();
                // force a re-load next time,
                // because this plugin isn't
                // the one we've stored in 
                // l_PluginFiles[i]
                l_PluginFiles[i].clear();
                return false;
            }

            if (pluginType == CorePluginType::Input) {
                if (CoreGetLibrarySymbol(handle, "RMGInputConfigureLive"))
                    l_LiveInputConfigHandle.store(handle);
                using SetHealthCallback = void (*)(void (*)(int));
                auto setCallback = reinterpret_cast<SetHealthCallback>(
                    CoreGetLibrarySymbol(handle, "RaphnetSetHealthCallback"));
                if (l_RaphnetMonitorPauseDepth.load() > 0) {
                    using Pause = void (*)(int);
                    auto pause = reinterpret_cast<Pause>(CoreGetLibrarySymbol(handle, "RaphnetPauseMonitoring"));
                    if (pause) pause(1);
                }
                if (setCallback) setCallback(raphnet_health_changed);
            }
            l_PluginFiles[i] = settingValue;

            CoreAddCallbackMessage(CoreDebugMessageType::Info, 
                "Loaded plugin " + std::filesystem::path(settingValue).filename().string());
        }
    }

    return true;
}

static bool open_plugin_config(CorePluginType type, void* parent, bool romConfig, std::filesystem::path file)
{
    std::string error;
    m64p_error ret;
    bool resumeEmulation = false;
    m64p::PluginApi& plugin = get_plugin(type);
    std::string functionName;
    CoreRomHeader romHeader;
    CoreRomSettings romSettings;

    if (!romConfig && !CorePluginsHasConfig(type))
    {
        error = "open_plugin_config Failed: ";
        error += get_plugin_type_name(type);
        error += " doesn't have the config or config2 function!";
        CoreSetError(error);
        return false;
    }
    else if (romConfig && !CorePluginsHasROMConfig(type))
    {
        error = "open_plugin_config Failed: ";
        error += get_plugin_type_name(type);
        error += " doesn't support ROM specific configuration!";
        CoreSetError(error);
        return false;
    }

    // try to pause emulation,
    // when emulation is running
    // and try to resume afterwards
    if (CoreIsEmulationRunning())
    {
        // only resume emulation
        // after running the config function
        // when pausing succeeds
        resumeEmulation = CorePauseEmulation();
    }

    if (romConfig && !file.empty())
    {
        // try to retrieve cached rom header & settings
        if (!CoreGetCachedRomHeaderAndSettings(file, nullptr, &romHeader, nullptr, &romSettings))
        {
            return false;
        }
    }

    // check if the plugin has the ConfigWithRomConfig
    // or Config function, the ConfigWithRomConfig function
    // has priority
    if (plugin.ConfigWithRomConfig != nullptr)
    {
        ret = plugin.ConfigWithRomConfig(parent, romConfig ? 1 : 0, &romHeader, &romSettings);
        functionName = "Config2";
    }
    else
    {
        ret = plugin.Config(parent);
        functionName = "Config";
    }

    if (ret != M64ERR_SUCCESS)
    {
        error = "open_plugin_config (";
        error += get_plugin_type_name(type);
        error += ")->";
        error += functionName;
        error += "() Failed: ";
        error += m64p::Core.ErrorMessage(ret);
        CoreSetError(error);
    }

    // try to resume emulation when needed
    if (resumeEmulation)
    {
        CoreResumeEmulation();
    }

    return ret == M64ERR_SUCCESS;
}

//
// Exported Functions
//

CORE_EXPORT std::vector<CorePlugin> CoreGetAllPlugins(void)
{
    std::vector<CorePlugin> plugins;
    std::string             plugin_name;
    CorePluginType          plugin_type;
    CoreLibraryHandle       handle;
    m64p::PluginApi         plugin;

    for (const auto& entry : std::filesystem::recursive_directory_iterator(CoreGetPluginDirectory()))
    {
        std::string path = entry.path().string();
        std::string file = entry.path().filename().string();
        if (!entry.is_directory() &&
            path.ends_with(CORE_LIBRARY_EXT_STR))
        {
            handle = CoreOpenLibrary(path.c_str());
            if (handle == nullptr || !plugin.Hook(handle))
            { // skip invalid libs
                continue;
            }

            plugin_name = get_plugin_name(plugin, entry.path().filename().string());
            plugin_type = get_plugin_type(plugin);

            plugin.Unhook();
            CoreCloseLibrary(handle);

            if (plugin_type == CorePluginType::Invalid)
            { // skip unsupported plugin types
                continue;
            }

            CorePlugin corePlugin = {file, plugin_name, plugin_type};
            plugins.emplace_back(corePlugin);
        }
    }

    std::sort(plugins.begin(), plugins.end(), [](CorePlugin& a, CorePlugin& b)
    {
        return a.Name > b.Name;
    });

    return plugins;
}

CORE_EXPORT bool CoreApplyPluginSettings(void)
{
    const std::array<std::string, 4> settings = 
    {
        CoreSettingsGetStringValue(SettingsID::Core_RSP_Plugin),
        CoreSettingsGetStringValue(SettingsID::Core_GFX_Plugin),
        CoreSettingsGetStringValue(SettingsID::Core_AUDIO_Plugin),
        CoreSettingsGetStringValue(SettingsID::Core_INPUT_Plugin)
    };

    return apply_plugin_settings(settings);
}

CORE_EXPORT bool CoreApplyRomPluginSettings(void)
{
    CoreRomSettings romSettings;

    if (!CoreGetCurrentDefaultRomSettings(romSettings))
    {
        return false;
    }

    const std::array<std::string, 4> settings =
    {
        CoreSettingsGetStringValue(SettingsID::Game_RSP_Plugin, romSettings.MD5),
        CoreSettingsGetStringValue(SettingsID::Game_GFX_Plugin, romSettings.MD5),
        CoreSettingsGetStringValue(SettingsID::Game_AUDIO_Plugin, romSettings.MD5),
        CoreSettingsGetStringValue(SettingsID::Game_INPUT_Plugin, romSettings.MD5)
    };

    return apply_plugin_settings(settings);
}

CORE_EXPORT bool CoreArePluginsReady(void)
{
    std::string error;

    for (int i = 0; i < static_cast<int>(CorePluginType::Count); i++)
    {
        if (!l_Plugins[i].IsHooked())
        {
            error = "CoreArePluginsReady Failed: ";
            error += "(";
            error += get_plugin_type_name(static_cast<CorePluginType>(i + 1));
            error += ")->IsHooked() returned false!";
            CoreSetError(error);
            return false;
        }
    }

    return true;
}

CORE_EXPORT bool CorePluginsGetCurrent(CorePluginType type, CorePlugin& plugin)
{
    if (static_cast<int>(type) < 1 ||
        static_cast<int>(type) > 4)
    {
        return false;
    }

    m64p::PluginApi& api = get_plugin(type);
    const std::string& file = l_PluginFiles[static_cast<int>(type) - 1];
    if (!api.IsHooked() || file.empty())
    {
        return false;
    }

    const std::string fileName = std::filesystem::path(file).filename().string();
    plugin = {fileName, get_plugin_name(api, fileName), type};
    return true;
}

CORE_EXPORT bool CorePluginsHasConfig(CorePluginType type)
{
    std::string error;
    m64p::PluginApi& plugin = get_plugin(type);

    return plugin.Config != nullptr ||
            plugin.ConfigWithRomConfig != nullptr;
}

CORE_EXPORT bool CorePluginsOpenConfig(CorePluginType type, void* parent)
{
    return open_plugin_config(type, parent, false, "");
}

CORE_EXPORT bool CorePluginsHasROMConfig(CorePluginType type)
{
    m64p::PluginApi& plugin = get_plugin(type);

    return plugin.ConfigWithRomConfig != nullptr;
}

CORE_EXPORT bool CorePluginsOpenROMConfig(CorePluginType type, void* parent, std::filesystem::path file)
{
    return open_plugin_config(type, parent, true, file);
}

CORE_EXPORT bool CoreAttachPlugins(void)
{
    std::string error;
    m64p_error ret;
    const m64p_plugin_type plugin_types[] =
    {
        M64PLUGIN_GFX,
        M64PLUGIN_AUDIO,
        M64PLUGIN_INPUT,
        M64PLUGIN_RSP
    };

    if (!m64p::Core.IsHooked())
    {
        return false;
    }

    for (int i = 0; i < static_cast<int>(CorePluginType::Count); i++)
    {
        ret = m64p::Core.AttachPlugin(plugin_types[i], get_plugin(static_cast<CorePluginType>(plugin_types[i])).GetHandle());
        if (ret != M64ERR_SUCCESS)
        {
            error = "CoreAttachPlugins m64p::Core.AttachPlugin(";
            error += get_plugin_type_name(static_cast<CorePluginType>(plugin_types[i]));
            error += ") Failed: ";
            error += m64p::Core.ErrorMessage(ret);
            CoreSetError(error);
            break;
        }
    }

    return ret == M64ERR_SUCCESS;
}

CORE_EXPORT bool CoreDetachPlugins(void)
{
    std::string error;
    m64p_error ret;

    if (!m64p::Core.IsHooked())
    {
        return false;
    }

    for (int i = 0; i < static_cast<int>(CorePluginType::Count); i++)
    {
        ret = m64p::Core.DetachPlugin(static_cast<m64p_plugin_type>(i + 1));
        if (ret == M64ERR_SUCCESS && static_cast<CorePluginType>(i + 1) == CorePluginType::Input) {
            using EndSession = void (*)();
            auto fn = reinterpret_cast<EndSession>(CoreGetLibrarySymbol(
                get_plugin(CorePluginType::Input).GetHandle(), "RaphnetEndSession"));
            if (fn) fn();
        }
        if (ret != M64ERR_SUCCESS)
        {
            error = "CoreDetachPlugins m64p::Core.DetachPlugin(";
            error += get_plugin_type_name((CorePluginType)(i + 1));
            error += ") Failed: ";
            error += m64p::Core.ErrorMessage(ret);
            CoreSetError(error);
            break;
        }
    }

    return ret == M64ERR_SUCCESS;
}

CORE_EXPORT bool CorePluginsShutdown(void)
{
    std::string      error;
    m64p::PluginApi* plugin;
    m64p_error       ret;

    for (int i = 0; i < static_cast<int>(CorePluginType::Count); i++)
    {
        plugin = &l_Plugins[i];

        // shutdown plugin when hooked
        if (plugin->IsHooked())
        {
            ret = plugin->Shutdown();
            if (ret != M64ERR_SUCCESS)
            {
                error = "CorePluginsShutdown (";
                error += get_plugin_type_name(static_cast<CorePluginType>(i + 1));
                error += ")->Shutdown() Failed: ";
                error += m64p::Core.ErrorMessage(ret);
                CoreSetError(error);
                break;
            }

            // reset plugin
            plugin->Unhook();
            if (static_cast<CorePluginType>(i + 1) == CorePluginType::Input)
            {
                l_LiveInputConfigHandle.store(nullptr);
                l_RaphnetHealth.store(0);
            }
        }
    }

    return ret == M64ERR_SUCCESS;
}

ArmInputPadSamples CoreGetInputArmPadSamples()
{
    auto& plugin = get_plugin(CorePluginType::Input);
    return plugin.IsHooked() ? std::bit_cast<ArmInputPadSamples>(
        CoreGetLibrarySymbol(plugin.GetHandle(), "InputArmPadSamples")) : nullptr;
}

InputPadScheduleFn CoreGetInputPadSchedule()
{
    auto& plugin = get_plugin(CorePluginType::Input);
    return plugin.IsHooked() ? std::bit_cast<InputPadScheduleFn>(
        CoreGetLibrarySymbol(plugin.GetHandle(), "InputGetPadSchedule")) : nullptr;
}

InputPadStateAgeFn CoreGetInputPadStateAge()
{
    auto& plugin = get_plugin(CorePluginType::Input);
    return plugin.IsHooked() ? std::bit_cast<InputPadStateAgeFn>(
        CoreGetLibrarySymbol(plugin.GetHandle(), "InputGetPadStateAgeUs")) : nullptr;
}

RaphnetArmHint CoreGetRaphnetArmHint()
{
    auto& plugin = get_plugin(CorePluginType::Input);
    return plugin.IsHooked() ? std::bit_cast<RaphnetArmHint>(
        CoreGetLibrarySymbol(plugin.GetHandle(), "RaphnetArmButtonHint")) : nullptr;
}

RaphnetArmPadSamples CoreGetRaphnetArmPadSamples()
{
    auto& plugin = get_plugin(CorePluginType::Input);
    return plugin.IsHooked() ? std::bit_cast<RaphnetArmPadSamples>(
        CoreGetLibrarySymbol(plugin.GetHandle(), "RaphnetArmPadSamples")) : nullptr;
}

// The UI reads a core-owned atomic, never a possibly unloading plugin handle.
CORE_EXPORT bool CoreRaphnetAutoUsesCache(void)
{
    return (l_RaphnetHealth.load() & RAPHNET_HEALTH_AUTO_CACHED) != 0;
}

CORE_EXPORT bool CoreHasRaphnetLatencyWarning(void)
{
    return (l_RaphnetHealth.load() & RAPHNET_HEALTH_LATENCY_WARNING) != 0;
}

CORE_EXPORT unsigned CoreRaphnetRespondingPorts(void)
{
    return (l_RaphnetHealth.load() >> RAPHNET_HEALTH_PORT_SHIFT) & 15;
}

using ConfigureInputLive = m64p_error (CALL *)(void (*)(void*), void*);
using CanConfigureInputLive = int (CALL *)(void);

CORE_EXPORT bool CorePluginsCanConfigureInputLive(void)
{
    // The mixed plugin can while none of its players reads a raphnet adapter.
    const auto handle = l_LiveInputConfigHandle.load();
    const auto can = handle ? std::bit_cast<CanConfigureInputLive>(
        CoreGetLibrarySymbol(handle, "RMGInputCanConfigureLive")) : nullptr;
    return handle != nullptr && (can == nullptr || can() != 0);
}

static std::string lowered_file_name(const std::string& file)
{
    std::string name = std::filesystem::path(file).filename().string();
    std::transform(name.begin(), name.end(), name.begin(),
        [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return name;
}

CORE_EXPORT bool CoreIsMixedInputPlugin(const std::string& file)
{
    return lowered_file_name(file).rfind("rmg-input-mixed", 0) == 0;
}

CORE_EXPORT std::array<int, 4> CoreGetInputPlayerTypes(void)
{
    return CoreGetInputPlayerTypes(CoreSettingsGetStringValue(SettingsID::Core_INPUT_Plugin));
}

CORE_EXPORT std::array<int, 4> CoreGetInputPlayerTypes(const std::string& file)
{
    if (CoreIsMixedInputPlugin(file))
    {
        const std::vector<int> saved = CoreSettingsGetIntListValue(SettingsID::GUI_InputPlayerTypes);
        std::array<int, 4> types{};
        for (size_t i = 0; i < types.size(); i++)
        {
            types[i] = i < saved.size() && saved[i] >= 0 && saved[i] <= 2 ? saved[i] : 0;
        }
        return types;
    }
    const std::string name = lowered_file_name(file);
    const int type = name.find("raphnetraw") != std::string::npos ? 1 :
        name.find("gca") != std::string::npos ? 2 : 0;
    return {type, type, type, type};
}

CORE_EXPORT void CorePluginsInputSettingsChanged(void)
{
    auto& plugin = get_plugin(CorePluginType::Input);
    using SettingsChanged = void (CALL *)(void);
    const auto changed = plugin.IsHooked() ? reinterpret_cast<SettingsChanged>(
        CoreGetLibrarySymbol(plugin.GetHandle(), "RMGKInputSettingsChanged")) : nullptr;
    if (changed != nullptr)
    {
        changed();
    }
}

CORE_EXPORT bool CorePluginsInputSetRumble(int controller, bool on)
{
    auto& plugin = get_plugin(CorePluginType::Input);
    using SetRumble = int (CALL *)(int, int);
    const auto setRumble = plugin.IsHooked() ? reinterpret_cast<SetRumble>(
        CoreGetLibrarySymbol(plugin.GetHandle(), "RMGKInputSetRumble")) : nullptr;
    return setRumble != nullptr && setRumble(controller, on ? 1 : 0) != 0;
}

CORE_EXPORT int CorePluginsInputGetPak(int controller)
{
    auto& plugin = get_plugin(CorePluginType::Input);
    using GetPak = int (CALL *)(int);
    const auto getPak = plugin.IsHooked() ? reinterpret_cast<GetPak>(
        CoreGetLibrarySymbol(plugin.GetHandle(), "RMGKInputGetPak")) : nullptr;
    return getPak != nullptr ? getPak(controller) : -1;
}

CORE_EXPORT bool CorePluginsConfigureInputLive(ShowLiveInputDialog showDialog, void* context)
{
    // Resolve both functions from one handle. Plugin libraries stay loaded
    // when a ROM ends and the core restores the globally selected plugin.
    const auto handle = l_LiveInputConfigHandle.load();
    if (!handle || !showDialog)
    {
        CoreSetError("The active input plugin does not support live binding configuration.");
        return false;
    }
    const auto configure = std::bit_cast<ConfigureInputLive>(CoreGetLibrarySymbol(handle, "RMGInputConfigureLive"));
    struct DialogContext
    {
        ShowLiveInputDialog showDialog;
        void* context;
        ReadGameCubeControllerState readGameCubeState;
    } dialog{showDialog, context, std::bit_cast<ReadGameCubeControllerState>(
        CoreGetLibrarySymbol(handle, "RMGGameCubeReadControllerState"))};
    const m64p_error result = configure([](void* data)
    {
        const auto& config = *static_cast<DialogContext*>(data);
        config.showDialog(config.context, config.readGameCubeState);
    }, &dialog);
    if (result != M64ERR_SUCCESS)
        CoreSetError("Live input configuration failed: " + std::string(m64p::Core.ErrorMessage(result)));
    return result == M64ERR_SUCCESS;
}

using SetSkipRendering = void (CALL *)(int, unsigned int*, unsigned int*);

CORE_EXPORT bool CorePluginsSetGfxSkipRendering(bool skip, unsigned int* skipped, unsigned int* rendered)
{
    auto& plugin = get_plugin(CorePluginType::Gfx);
    const auto setSkipRendering = plugin.IsHooked() ? reinterpret_cast<SetSkipRendering>(
        CoreGetLibrarySymbol(plugin.GetHandle(), "RmgkSetSkipRendering")) : nullptr;
    if (setSkipRendering == nullptr)
    {
        return false;
    }
    unsigned int skippedCount = 0;
    unsigned int renderedCount = 0;
    setSkipRendering(skip ? 1 : 0, &skippedCount, &renderedCount);
    if (skipped != nullptr)
    {
        *skipped = skippedCount;
    }
    if (rendered != nullptr)
    {
        *rendered = renderedCount;
    }
    return true;
}

using SetVulkanOverlay = void (CALL *)(const RmgkVulkanOverlayHooks*);

CORE_EXPORT bool CorePluginsSetGfxVulkanOverlay(const RmgkVulkanOverlayHooks* hooks)
{
    auto& plugin = get_plugin(CorePluginType::Gfx);
    const auto setVulkanOverlay = plugin.IsHooked() ? reinterpret_cast<SetVulkanOverlay>(
        CoreGetLibrarySymbol(plugin.GetHandle(), "RmgkSetVulkanOverlay")) : nullptr;
    if (setVulkanOverlay == nullptr)
    {
        return false;
    }
    setVulkanOverlay(hooks);
    return true;
}

using SetSkipHiddenRendering = void (CALL *)(int);

CORE_EXPORT bool CorePluginsSetGfxSkipHiddenRendering(bool skip)
{
    auto& plugin = get_plugin(CorePluginType::Gfx);
    const auto setSkipRendering = plugin.IsHooked() ? reinterpret_cast<SetSkipHiddenRendering>(
        CoreGetLibrarySymbol(plugin.GetHandle(), "RmgkSetSkipHiddenRendering")) : nullptr;
    if (setSkipRendering == nullptr)
    {
        return false;
    }
    setSkipRendering(skip ? 1 : 0);
    return true;
}

CORE_EXPORT void CorePluginsSetGfxSessionFrame(int frame)
{
    using SetSessionFrame = void (CALL *)(int);
    const auto setSessionFrame = reinterpret_cast<SetSessionFrame>(CorePluginsGetGfxSymbol("RmgkSetSessionFrame"));
    if (setSessionFrame != nullptr)
    {
        setSessionFrame(frame);
    }
}

CORE_EXPORT int CorePluginsGetGfxRerunDraws(void)
{
    const auto rerunDraws = reinterpret_cast<int (CALL *)(void)>(CorePluginsGetGfxSymbol("RmgkRerunDraws"));
    return rerunDraws != nullptr ? rerunDraws() : 0;
}

CORE_EXPORT int CorePluginsTakeGfxRedrawFrame(int oldest)
{
    const auto takeRedrawFrame = reinterpret_cast<int (CALL *)(int)>(CorePluginsGetGfxSymbol("RmgkTakeRedrawFrame"));
    return takeRedrawFrame != nullptr ? takeRedrawFrame(oldest) : -1;
}

CORE_EXPORT void CorePluginsGfxRedrawNotRun(void)
{
    const auto redrawNotRun = reinterpret_cast<void (CALL *)(void)>(CorePluginsGetGfxSymbol("RmgkRedrawNotRun"));
    if (redrawNotRun != nullptr)
    {
        redrawNotRun();
    }
}

CORE_EXPORT void* CorePluginsGetGfxSymbol(const char* name)
{
    auto& plugin = get_plugin(CorePluginType::Gfx);
    return plugin.IsHooked() ? reinterpret_cast<void*>(CoreGetLibrarySymbol(plugin.GetHandle(), name)) : nullptr;
}

static bool camera_smooth_rom_supported(void)
{
    // A first filter: cartridge ID "AL" (Super Smash Bros. 64 and hacks that
    // keep its header, such as Smash Remix). GLideN64 narrows this further: it
    // only smooths ROMs whose camera addresses it has (RSP.cpp: Smash Remix,
    // Super Smash Bros. US, and the Japanese release with its own address
    // table), and CameraSmooth.cpp also checks the game's camera matrix itself.
    CoreRomHeader header;
    return CoreGetCurrentRomHeader(header) && header.GameID.size() == 4 &&
        header.GameID.compare(1, 2, "AL") == 0;
}

using SetCameraSmooth = void (CALL *)(int);

static std::atomic<bool> l_CameraSmoothRomSupported{false};

CORE_EXPORT bool CoreApplyCameraSmoothSetting(bool romOpened)
{
    if (romOpened)
    {
        // the ROM as it opened, before any game options patched it
        l_CameraSmoothRomSupported = camera_smooth_rom_supported();
    }
    auto& plugin = get_plugin(CorePluginType::Gfx);
    const auto setCameraSmooth = plugin.IsHooked() ? reinterpret_cast<SetCameraSmooth>(
        CoreGetLibrarySymbol(plugin.GetHandle(), "RmgkSetCameraSmooth")) : nullptr;
    if (setCameraSmooth == nullptr)
    {
        // another graphics plugin: the switch does nothing, quietly
        return false;
    }
    const bool on = l_CameraSmoothRomSupported && CoreSettingsGetBoolValue(SettingsID::Netplay_SmashCameraSmoothing);
    setCameraSmooth(on ? 1 : 0);
    return true;
}

//
// Smash 64 music volume and reverb
//

using SetGameVolumes    = void (CALL *)(unsigned int, int, int, int);
using SetMusicReverb    = void (CALL *)(int);
using GetGameSamples    = const void* (CALL *)(unsigned int, unsigned int, const void**, int*, int*);
using SetSampleSource   = void (CALL *)(GetGameSamples);
using DropGameSamples   = void (CALL *)(void);
using GameSamplesState  = void (CALL *)(const void*, int);

// gSYAudioCSPlayers of the ROM that was last started, 0 if it isn't one of these
static std::atomic<uint32_t> l_SmashSequencePlayers{0};
// the RSP plugin's for the emulation that was last started, or nullptr
static std::atomic<DropGameSamples> l_SmashVolumesReset{nullptr};
static GameSamplesState l_SmashVolumesStateSaved  = nullptr;
static GameSamplesState l_SmashVolumesStateLoaded = nullptr;

template<typename T>
static T get_plugin_symbol(CorePluginType type, const char* symbol)
{
    auto& plugin = get_plugin(type);
    return plugin.IsHooked() ? reinterpret_cast<T>(CoreGetLibrarySymbol(plugin.GetHandle(), symbol)) : nullptr;
}

static uint32_t get_smash_sequence_players(void)
{
    CoreRomHeader header;
    if (CoreGetCurrentRomHeader(header))
    {
        if (header.GameID == "NALE")
        {
            return 0x8009d960;
        }
        if (header.GameID == "NALJ")
        {
            return 0x8009a950;
        }
    }
    return 0;
}

CORE_EXPORT bool CoreHasSmashVolumes(void)
{
    return get_plugin_symbol<SetGameVolumes>(CorePluginType::Rsp, "RmgkSetGameVolumes") != nullptr &&
        get_plugin_symbol<SetSampleSource>(CorePluginType::Audio, "RmgkSetSampleSource") != nullptr;
}

CORE_EXPORT bool CorePluginsGetVolume(int& volume, bool& muted)
{
    typedef int (CALL *GetVolume)(int* muted);
    const auto getVolume = get_plugin_symbol<GetVolume>(CorePluginType::Audio, "RmgkGetVolume");
    if (getVolume == nullptr)
    {
        return false;
    }

    int mutedValue = 0;
    volume = getVolume(&mutedValue);
    muted  = mutedValue != 0;
    return true;
}

CORE_EXPORT bool CoreCanSetSmashVolumes(void)
{
    return CoreHasSmashVolumes() &&
        (l_SmashSequencePlayers != 0 || (!CoreIsEmulationRunning() && !CoreIsEmulationPaused()));
}

CORE_EXPORT bool CoreSetSmashVolumes(int music, CoreSmashReverb reverb)
{
    // one at a time, so that both plugins get the same
    static std::mutex mutex;
    const std::lock_guard<std::mutex> lock(mutex);

    if (!CoreHasSmashVolumes())
    {
        return false;
    }
    // the reverb first: the music's share of the sound is for it
    const auto setMusicReverb = get_plugin_symbol<SetMusicReverb>(CorePluginType::Audio, "RmgkSetMusicReverb");
    const bool studio = reverb == CoreSmashReverb::Studio && setMusicReverb != nullptr;
    if (setMusicReverb != nullptr)
    {
        setMusicReverb(studio ? 1 : 0);
    }
    // players: 0 turns it off for a ROM that isn't one of these. 100: the game's
    // own reverb stays as it is
    get_plugin_symbol<SetGameVolumes>(CorePluginType::Rsp, "RmgkSetGameVolumes")(l_SmashSequencePlayers,
        music, 100, studio ? 1 : 0);
    return l_SmashSequencePlayers != 0;
}

CORE_EXPORT bool CoreApplySmashVolumeSettings(bool romOpened)
{
    if (romOpened)
    {
        // the ROM as it opened, before any game options patched it
        l_SmashSequencePlayers = get_smash_sequence_players();
        const bool on = CoreHasSmashVolumes() && l_SmashSequencePlayers != 0;
        const auto setSampleSource = get_plugin_symbol<SetSampleSource>(CorePluginType::Audio, "RmgkSetSampleSource");
        if (setSampleSource != nullptr)
        {
            setSampleSource(on ? get_plugin_symbol<GetGameSamples>(CorePluginType::Rsp, "RmgkGetGameSamples") : nullptr);
        }
        l_SmashVolumesReset       = on ? get_plugin_symbol<DropGameSamples>(CorePluginType::Rsp, "RmgkDropGameSamples") : nullptr;
        l_SmashVolumesStateSaved  = on ? get_plugin_symbol<GameSamplesState>(CorePluginType::Rsp, "RmgkGameSamplesStateSaved") : nullptr;
        l_SmashVolumesStateLoaded = on ? get_plugin_symbol<GameSamplesState>(CorePluginType::Rsp, "RmgkGameSamplesStateLoaded") : nullptr;
    }
    return CoreSetSmashVolumes(CoreSettingsGetIntValue(SettingsID::Audio_SmashMusicVolume),
        static_cast<CoreSmashReverb>(CoreSettingsGetIntValue(SettingsID::Audio_SmashReverb)));
}

void CoreSmashVolumesStateSaved(const void* buffer, int frame)
{
    if (l_SmashVolumesStateSaved != nullptr)
    {
        l_SmashVolumesStateSaved(buffer, frame);
    }
}

void CoreSmashVolumesStateLoaded(const void* buffer, int frame)
{
    if (l_SmashVolumesStateLoaded != nullptr)
    {
        l_SmashVolumesStateLoaded(buffer, frame);
    }
}

void CoreSmashVolumesReset(void)
{
    const DropGameSamples reset = l_SmashVolumesReset;
    if (reset != nullptr)
    {
        reset();
    }
}

CORE_EXPORT bool CorePluginsGfxRdramWritesTracked(void)
{
    // GLideN64 writes RDRAM (frame buffer copies) with the CPU inside its plugin
    // calls, and so does angrylion-rdp-plus, whose worker threads finish before
    // its call returns. ParaLLEl-RDP hands RDRAM to Vulkan and the GPU writes it.
    const std::string gfxFile = std::filesystem::path(
        l_PluginFiles[static_cast<int>(CorePluginType::Gfx) - 1]).filename().string();
    return gfxFile.find("GLideN64") != std::string::npos ||
           gfxFile.find("angrylion") != std::string::npos;
}

using GetFrameBufferEmulation = int (CALL *)(void);

CORE_EXPORT int CorePluginsGetGfxFrameBufferEmulation(void)
{
    auto& plugin = get_plugin(CorePluginType::Gfx);
    if (!plugin.IsHooked())
    {
        return -1;
    }

    const std::string gfxFile = std::filesystem::path(
        l_PluginFiles[static_cast<int>(CorePluginType::Gfx) - 1]).filename().string();
    if (gfxFile.find("GLideN64") == std::string::npos)
    {
        return -1;
    }

    // RMG-K's GLideN64 reports what it runs with, per-game settings included
    const auto get = reinterpret_cast<GetFrameBufferEmulation>(
        CoreGetLibrarySymbol(plugin.GetHandle(), "RmgkGetFrameBufferEmulation"));
    if (get != nullptr)
    {
        return get() != 0 ? 1 : 0;
    }
    // A GLideN64 without the export: RMG builds it with GLideNUI, which keeps
    // its settings in its own ini rather than in mupen64plus.cfg, so the config
    // key says nothing. Unknown.
    return -1;
}

CORE_EXPORT float CorePluginsGetGfxPictureAspect(void)
{
    if (!get_plugin(CorePluginType::Gfx).IsHooked())
    {
        return -1.0f;
    }

    const std::string gfxFile = std::filesystem::path(
        l_PluginFiles[static_cast<int>(CorePluginType::Gfx) - 1]).filename().string();
    if (gfxFile.find("GLideN64") != std::string::npos)
    {
        // DisplayWindow::_setBufferSize: 4:3 and 16:9 are centered with bars,
        // stretch and the two "adjust" modes fill the window
        switch (CoreSettingsGetIntValue("Video-GLideN64", "AspectRatio", 1))
        {
        case 1:
            return 4.0f / 3.0f;
        case 2:
            return 16.0f / 9.0f;
        default:
            return 0.0f;
        }
    }
    if (gfxFile.find("parallel") != std::string::npos)
    {
        // calculate_viewport: a 640x480 picture, 854x480 when stretched to widescreen
        return CoreSettingsGetBoolValue("Video-Parallel", "WidescreenStretch", false) ? 854.0f / 480.0f : 640.0f / 480.0f;
    }
    return -1.0f;
}

CORE_EXPORT bool CorePluginsApplyNetplayMode(bool synced)
{
    auto& gfxPlugin = get_plugin(CorePluginType::Gfx);

    if (synced)
    {
        // GLideN64 draws from display lists, which needs the HLE RSP. The other
        // graphics plugins need the RSP emulated: cxd4 gives the same result
        // after a rollback, ParaLLEl-RSP doesn't (it keeps state of its own
        // across a load).
        const std::string gfxFile = std::filesystem::path(
            l_PluginFiles[static_cast<int>(CorePluginType::Gfx) - 1]).filename().string();
        const bool hle = gfxFile.find("GLideN64") != std::string::npos;
#ifdef _WIN32
        const std::string extension = ".dll";
#elif defined(__APPLE__)
        const std::string extension = ".dylib";
#else
        const std::string extension = ".so";
#endif
        if (!hle)
        {
            // cxd4 has to run the microcode itself here, with nothing that
            // depends on host timing.
            CoreSettingsSetValue("rsp-cxd4", "DisplayListToGraphicsPlugin", false);
            CoreSettingsSetValue("rsp-cxd4", "AudioListToAudioPlugin", false);
            CoreSettingsSetValue("rsp-cxd4", "WaitForCPUHost", false);
            CoreSettingsSetValue("rsp-cxd4", "SupportCPUSemaphoreLock", false);
        }
        const std::array<std::string, 4> settings =
        {
            (hle ? "mupen64plus-rsp-hle" : "mupen64plus-rsp-cxd4") + extension,
            std::string(), std::string(), std::string()
        };
        if (!apply_plugin_settings(settings))
        {
            return false;
        }
        if (!l_Plugins[static_cast<int>(CorePluginType::Rsp) - 1].IsHooked())
        {
            CoreSetError("CorePluginsApplyNetplayMode Failed: " + settings[0] + " is missing, netplay needs it");
            return false;
        }
    }

    using SetNetplayTiming = void (CALL *)(int);
    const auto setNetplayTiming = gfxPlugin.IsHooked() ? reinterpret_cast<SetNetplayTiming>(
        CoreGetLibrarySymbol(gfxPlugin.GetHandle(), "RmgkSetNetplayTiming")) : nullptr;
    if (setNetplayTiming != nullptr)
    {
        setNetplayTiming(synced ? 1 : 0);
    }
    return true;
}

CORE_EXPORT bool CorePluginsSetRspExtraRam(uint32_t size)
{
    // The HLE RSP reaches 16 MB as it is.
    const std::string rspFile = std::filesystem::path(
        l_PluginFiles[static_cast<int>(CorePluginType::Rsp) - 1]).filename().string();
    if (size == 0 || rspFile.find("rsp-hle") != std::string::npos)
    {
        return true;
    }

    auto& plugin = get_plugin(CorePluginType::Rsp);
    using SetExtraRam = void (CALL *)(unsigned int);
    const auto setExtraRam = plugin.IsHooked() ? reinterpret_cast<SetExtraRam>(
        CoreGetLibrarySymbol(plugin.GetHandle(), "RmgkSetExtraRam")) : nullptr;
    if (setExtraRam == nullptr)
    {
        CoreSetError("CorePluginsSetRspExtraRam Failed: " + rspFile + " can't use the extra RAM this match's game options need");
        return false;
    }
    setExtraRam(size);
    return true;
}

// Only called on the UI thread while emulation is stopped, before opening input
// configuration. Join the worker before handing exclusive USB access to preview.
CORE_EXPORT void CorePauseRaphnetMonitoring(bool pause)
{
    // Nested scans inside input setup must not resume the worker prematurely.
    if (pause) {
        if (l_RaphnetMonitorPauseDepth.fetch_add(1) != 0) return;
    } else {
        if (l_RaphnetMonitorPauseDepth.load() == 0) return;
        if (l_RaphnetMonitorPauseDepth.fetch_sub(1) != 1) return;
    }
    auto& plugin = get_plugin(CorePluginType::Input);
    if (!plugin.IsHooked()) return;
    using PauseMonitoring = void (*)(int);
    auto fn = reinterpret_cast<PauseMonitoring>(
        CoreGetLibrarySymbol(plugin.GetHandle(), "RaphnetPauseMonitoring"));
    if (fn) fn(pause ? 1 : 0);
}
