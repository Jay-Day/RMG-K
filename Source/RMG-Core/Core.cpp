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
#include "MediaLoader.hpp"
#include "Callback.hpp"
#include "Settings.hpp"
#include "Library.hpp"
#include "Plugins.hpp"
#include "Error.hpp"
#include "Core.hpp"
#include "Replay/ReplaySession.hpp"
#include "rmgk_logwriter.hpp"
#ifdef RMGK_HAVE_P2P_TRANSPORT
#include "n02_client.h"
#endif

#include "m64p/Api.hpp"
#include "m64p/api/version.h"

#include <filesystem>
#include <string>
#include <cstring>
#include <cstdlib>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

//
// Local Variables
//

static CoreLibraryHandle l_CoreLibHandle;
static char l_CoreContextString[20];

//
// Local Functions
//

static std::filesystem::path find_core_lib(void)
{
    for (const auto& entry : std::filesystem::recursive_directory_iterator(CoreGetCoreDirectory()))
    {
        std::filesystem::path path = entry.path();
        if (path.has_extension() && 
            path.extension() == CORE_LIBRARY_EXT_STR)
        {
            return path;
        }
    }

    return std::filesystem::path();
}

static bool config_override_user_dirs(void)
{
    std::string error;
    m64p_error  ret;
    const std::string dataDir = CoreGetUserDataDirectory().string();
    const std::string cacheDir = CoreGetUserCacheDirectory().string();

    ret = m64p::Config.OverrideUserPaths(dataDir.c_str(), cacheDir.c_str());
    if (ret != M64ERR_SUCCESS)
    {
        error = "config_override_user_dirs m64p::Config.OverrideUserPaths() Failed: ";
        error += m64p::Core.ErrorMessage(ret);
        CoreSetError(error);
    }

    return ret == M64ERR_SUCCESS;
}

// The Enhanced frame buffer is switched on by variables that the core and the
// graphics plugin read once.
static const char* const l_EnhancedFrameBufferVariables[] = {"RMGK_FBSPLIT", "RMGK_FBLOCK", "RMGK_FBLIGHT"};

#ifndef _WIN32
// The number tells programs started from here, which inherit the variables, that
// the setting isn't theirs. The readers look at the first character only.
static std::string enhanced_frame_buffer_value(void)
{
    return "1 " + std::to_string(getpid());
}
#endif // !_WIN32

// If any of the variables is already set, all stay as they are.
static void apply_enhanced_frame_buffer_setting(void)
{
#ifdef NETPLAY
    CoreClearInheritedEnhancedFrameBuffer();

    if (!CoreEnhancedFrameBufferAvailable() || !CoreSettingsGetBoolValue(SettingsID::Core_EnhancedFrameBuffer))
    {
        return;
    }

    for (const char* name : l_EnhancedFrameBufferVariables)
    {
        if (std::getenv(name) != nullptr)
        {
            return;
        }
    }

    for (const char* name : l_EnhancedFrameBufferVariables)
    {
#ifdef _WIN32
        _putenv_s(name, "1");
        // Programs started from here don't inherit it: the setting is theirs to
        // read. getenv() still finds it, it keeps a list of its own.
        SetEnvironmentVariableA(name, nullptr);
#else
        setenv(name, enhanced_frame_buffer_value().c_str(), 1);
#endif // _WIN32
    }
#endif // NETPLAY
}

//
// Exported Functions
//

CORE_EXPORT bool CoreInit(void)
{
    std::string           error;
    std::filesystem::path core_file;
    m64p_error            m64p_ret;
    bool ret = false;

    // initialize context string
    std::strcpy(l_CoreContextString, "[CORE]  ");

    core_file = find_core_lib();
    if (core_file.empty())
    {
        error = "no core lib found";
        CoreSetError(error);
        return false;
    }

    l_CoreLibHandle = CoreOpenLibrary(core_file);
    if (l_CoreLibHandle == nullptr)
    {
        error = "CoreOpenLibrary Failed: ";
        error += CoreGetLibraryError();
        CoreSetError(error);
        return false;
    }

    ret = m64p::Core.Hook(l_CoreLibHandle);
    if (!ret)
    {
        error = m64p::Core.GetLastError();
        CoreSetError(error);
        return false;
    }

    ret = m64p::Config.Hook(l_CoreLibHandle);
    if (!ret)
    {
        error = m64p::Config.GetLastError();
        CoreSetError(error);
        return false;
    }

    m64p_ret = m64p::Core.Startup(FRONTEND_API_VERSION, 
                                    CoreGetUserConfigDirectory().string().c_str(), 
                                    CoreGetSharedDataDirectory().string().c_str(), 
                                    l_CoreContextString,
                                    CoreDebugCallback, 
                                    nullptr,
                                    CoreStateCallback);
    if (m64p_ret != M64ERR_SUCCESS)
    {
        error = "CoreInit m64p::Core.Startup() Failed: ";
        error += m64p::Core.ErrorMessage(m64p_ret);
        CoreSetError(error);
        return false;
    }

    CoreAddCallbackMessage(CoreDebugMessageType::Info, "Initialized " + core_file.filename().string());

    ret = CoreSetupMediaLoader();
    if (!ret)
    {
        return false;
    }

    ret = CoreSettingsUpgrade();
    if (!ret)
    {
        return false;
    }

    ret = CoreSettingsSetupDefaults();
    if (!ret)
    {
        return false;
    }

#ifdef RMGK_HAVE_P2P_TRANSPORT
    // Replay files are written like the logs, off the thread that runs the game.
    n02::setRecordingFileWriter({
        [](const std::filesystem::path& path, std::string bytes)
        {
            rmgk_logwriter::append(path, std::move(bytes), false);
        },
        &rmgk_logwriter::close,
        &rmgk_logwriter::flush});
#endif

    ret = config_override_user_dirs();
    if (!ret)
    {
        return false;
    }

    ret = CoreCreateDirectories();
    if (!ret)
    {
        return false;
    }

    CoreReadRomHeaderAndSettingsCache();
    apply_enhanced_frame_buffer_setting();
    return true;
}

CORE_EXPORT void CoreClearInheritedEnhancedFrameBuffer(void)
{
#ifndef _WIN32
    // Only another process's value: one set by hand is a choice made for this one.
    for (const char* name : l_EnhancedFrameBufferVariables)
    {
        const char* now = std::getenv(name);
        if (now != nullptr && std::strncmp(now, "1 ", 2) == 0 && enhanced_frame_buffer_value() != now)
        {
            unsetenv(name);
        }
    }
#endif // !_WIN32
}

CORE_EXPORT bool CoreEnhancedFrameBufferAvailable(void)
{
#if !defined(NETPLAY)
    // only builds with netplay pass the copies on to the plugin
    return false;
#elif defined(_WIN32)
    return true;
#else
    const auto available = reinterpret_cast<int (*)(void)>(CoreGetLibrarySymbol(l_CoreLibHandle, "RmgkLockAvailable"));
    return available != nullptr && available() != 0;
#endif
}

CORE_EXPORT void CoreSetUserFilesReadOnly(void)
{
    // The environment reaches what RMG-Core can't call into: the core's
    // config writer and the graphics plugin's caches read the same variable.
#ifdef _WIN32
    _putenv_s(CoreReadOnlyUserFilesVariable, "1");
#else
    setenv(CoreReadOnlyUserFilesVariable, "1", 1);
#endif
}

CORE_EXPORT bool CoreUserFilesReadOnly(void)
{
    const char* value = std::getenv(CoreReadOnlyUserFilesVariable);
    return value != nullptr && value[0] != '\0' && value[0] != '0';
}

CORE_EXPORT void CoreShutdown(void)
{
    rmgk::replay::FlushPendingWrites(std::chrono::seconds(4));
    rmgk_logwriter::flush();

    CorePluginsShutdown();

    // The ROM cache file belongs to the RMG-K that owns the user folders.
    if (!CoreUserFilesReadOnly())
    {
        CoreSaveRomHeaderAndSettingsCache();
    }

    m64p::Core.Shutdown();

    m64p::Core.Unhook();
    m64p::Config.Unhook();

    CoreCloseLibrary(l_CoreLibHandle);
}
