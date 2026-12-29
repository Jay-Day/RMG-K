/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2026 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "MacVulkanDriver.hpp"

#ifdef __APPLE__
#include <mach-o/dyld.h>
#include <sys/sysctl.h>
#include <strings.h>
#include <filesystem>
#include <climits>
#include <cstdlib>
#include <string>

// Vulkan on macOS is provided by MoltenVK or, on Apple Silicon with
// macOS 26 or later, by KosmicKrisp (LunarG's conformant driver, part of
// Mesa, needs Metal 4). Qt (for the window surface) and the paraLLEl-RDP
// plugin share one VkInstance, so both are pointed at the same library:
// MoltenVK directly, or the Vulkan loader limited to the KosmicKrisp
// driver manifest. Copies in RMG.app are preferred over Homebrew's.

static std::filesystem::path get_exe_directory(void)
{
    char exePathBuffer[PATH_MAX] = {0};
    uint32_t exePathBufferSize = sizeof(exePathBuffer);
    std::error_code errorCode;
    if (_NSGetExecutablePath(exePathBuffer, &exePathBufferSize) != 0)
    {
        return {};
    }
    return std::filesystem::canonical(exePathBuffer, errorCode).parent_path();
}

static bool find_kosmickrisp(std::string& loader, std::string& manifest)
{
#if defined(__aarch64__)
    char osVersion[32] = {0};
    size_t osVersionSize = sizeof(osVersion) - 1;
    if (sysctlbyname("kern.osproductversion", osVersion, &osVersionSize, nullptr, 0) != 0 ||
        std::atoi(osVersion) < 26)
    {
        return false;
    }

    const std::filesystem::path exeDirectory = get_exe_directory();
    std::error_code errorCode;
    const std::filesystem::path paths[][2] =
    {
        { exeDirectory / "../Frameworks/libvulkan.1.dylib",
          exeDirectory / "../Resources/vulkan/icd.d/kosmickrisp_icd.json" },
        { "/opt/homebrew/opt/vulkan-loader/lib/libvulkan.1.dylib",
          "/opt/homebrew/opt/mesa/share/vulkan/icd.d/kosmickrisp_mesa_icd.aarch64.json" },
    };

    for (const auto& path : paths)
    {
        if ((path[0].is_absolute() || !exeDirectory.empty()) &&
            std::filesystem::is_regular_file(path[0], errorCode) &&
            std::filesystem::is_regular_file(path[1], errorCode))
        {
            loader   = std::filesystem::canonical(path[0], errorCode).string();
            manifest = std::filesystem::canonical(path[1], errorCode).string();
            return true;
        }
    }
#endif // __aarch64__
    return false;
}

static bool find_moltenvk(std::string& library)
{
    const std::filesystem::path exeDirectory = get_exe_directory();
    std::error_code errorCode;
    const std::filesystem::path paths[] =
    {
        exeDirectory / "../Frameworks/libMoltenVK.dylib",
        "/opt/homebrew/lib/libMoltenVK.dylib",
        "/usr/local/lib/libMoltenVK.dylib",
    };

    for (const std::filesystem::path& path : paths)
    {
        if (!exeDirectory.empty() && std::filesystem::is_regular_file(path, errorCode))
        {
            library = std::filesystem::canonical(path, errorCode).string();
            return true;
        }
    }
    return false;
}
#endif // __APPLE__

bool Utilities::MacVulkanKosmicKrispAvailable(void)
{
#ifdef __APPLE__
    std::string loader, manifest;
    return find_kosmickrisp(loader, manifest);
#else
    return false;
#endif
}

void Utilities::MacVulkanConfigure(MacVulkanDriver driver)
{
#ifdef __APPLE__
    // a library or driver manifest chosen by the user always wins
    if (std::getenv("QT_VULKAN_LIB") || std::getenv("GRANITE_VULKAN_LIBRARY") ||
        std::getenv("VK_DRIVER_FILES") || std::getenv("VK_ICD_FILENAMES"))
    {
        return;
    }

    const char* forcedDriver = std::getenv("RMG_VULKAN_DRIVER");
    if (forcedDriver != nullptr)
    {
        if (strcasecmp(forcedDriver, "moltenvk") == 0)
        {
            driver = MacVulkanDriver::MoltenVK;
        }
        else if (strcasecmp(forcedDriver, "kosmickrisp") == 0)
        {
            driver = MacVulkanDriver::KosmicKrisp;
        }
        else if (strcasecmp(forcedDriver, "automatic") == 0)
        {
            driver = MacVulkanDriver::Automatic;
        }
    }

    std::string loader, manifest;
    if (driver != MacVulkanDriver::MoltenVK && find_kosmickrisp(loader, manifest))
    {
        setenv("QT_VULKAN_LIB", loader.c_str(), 1);
        setenv("GRANITE_VULKAN_LIBRARY", loader.c_str(), 1);
        setenv("VK_DRIVER_FILES", manifest.c_str(), 1);
        return;
    }

    // MoltenVK, also when KosmicKrisp was chosen but isn't available
    std::string library;
    if (find_moltenvk(library))
    {
        setenv("QT_VULKAN_LIB", library.c_str(), 1);
        setenv("GRANITE_VULKAN_LIBRARY", library.c_str(), 1);
    }
#else
    (void)driver;
#endif // __APPLE__
}
