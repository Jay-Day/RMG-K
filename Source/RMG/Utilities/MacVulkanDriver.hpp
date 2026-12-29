/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2026 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef MACVULKANDRIVER_HPP
#define MACVULKANDRIVER_HPP

namespace Utilities
{
// values of SettingsID::GUI_VulkanDriver
enum class MacVulkanDriver
{
    Automatic   = 0,
    MoltenVK    = 1,
    KosmicKrisp = 2,
};

// whether KosmicKrisp can be used: Apple Silicon, macOS 26 or later,
// and the Vulkan loader plus KosmicKrisp manifest are available
bool MacVulkanKosmicKrispAvailable(void);

// chooses the Vulkan library for Qt and paraLLEl-RDP, has to be called
// before any Vulkan use, the RMG_VULKAN_DRIVER environment variable
// (automatic, moltenvk or kosmickrisp) overrides the setting
void MacVulkanConfigure(MacVulkanDriver driver);
} // namespace Utilities

#endif // MACVULKANDRIVER_HPP
