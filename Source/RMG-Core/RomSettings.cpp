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
#include "ConvertStringEncoding.hpp"
#include "RomSettings.hpp"
#include "Callback.hpp"
#include "Settings.hpp"
#include "Library.hpp"
#include "Error.hpp"
#include "Rom.hpp"

#include "m64p/Api.hpp"

#include <algorithm>
#include <cstring>

//
// Local Variables
//

static CoreRomSettings l_DefaultRomSettings;
static bool            l_HasDefaultRomSettings = false;

static bool                                  l_HasNetplayRomSettings = false;
static std::optional<CoreNetplayRomSettings> l_NetplayRomSettings;

static const char l_NetplayRomSettingsMagic[8] = {'R', 'M', 'G', 'K', 'R', 'O', 'M', '1'};

// What the core names a ROM that only matched one of the ROM database's
// [internal_name:] sections
static const char* const l_NameOnlyGoodNames[] =
{
    "SMASH REMIX EXTRA (unknown rom)",
    "REMIX EXTRA (unknown rom)",
};

//
// Local Functions
//

static CoreNetplayRomSettings to_netplay_settings(const CoreRomSettings& settings)
{
    CoreNetplayRomSettings netplaySettings;
    netplaySettings.SaveType = settings.SaveType;
    netplaySettings.DisableExtraMem = settings.DisableExtraMem;
    netplaySettings.TransferPak = settings.TransferPak;
    netplaySettings.CountPerOp = settings.CountPerOp;
    netplaySettings.SiDMADuration = settings.SiDMADuration;
    return netplaySettings;
}

// The ranges the settings dialog offers. A counter factor of 0 would have the
// core divide by it.
static bool is_valid_netplay_settings(const CoreNetplayRomSettings& settings)
{
    return settings.SaveType <= 5 &&
            settings.CountPerOp >= 1 && settings.CountPerOp <= 6 &&
            settings.SiDMADuration >= 1 && settings.SiDMADuration <= 9999999;
}

static void append_le(std::string& out, uint32_t value, int bytes)
{
    for (int i = 0; i < bytes; i++)
    {
        out.push_back(static_cast<char>((value >> (i * 8)) & 0xff));
    }
}

static uint32_t read_le(const std::string& in, size_t offset, int bytes)
{
    uint32_t value = 0;
    for (int i = 0; i < bytes; i++)
    {
        value |= static_cast<uint32_t>(static_cast<unsigned char>(in[offset + i])) << (i * 8);
    }
    return value;
}

//
// Exported Functions
//

CORE_EXPORT bool CoreGetCurrentRomSettings(CoreRomSettings& settings)
{
    std::string       error;
    m64p_error        ret;
    m64p_rom_settings m64p_settings;

    if (!m64p::Core.IsHooked())
    {
        return false;
    }

    ret = m64p::Core.DoCommand(M64CMD_ROM_GET_SETTINGS, sizeof(m64p_rom_settings), &m64p_settings);
    if (ret != M64ERR_SUCCESS)
    {
        error = "CoreGetCurrentRomSettings m64p::Core.DoCommand(M64CMD_ROM_GET_SETTINGS) Failed: ";
        error += m64p::Core.ErrorMessage(ret);
        CoreSetError(error);
        return false;
    }

    settings.GoodName = CoreConvertStringEncoding(m64p_settings.goodname, CoreStringEncoding::Shift_JIS);
    settings.MD5 = std::string(m64p_settings.MD5);
    settings.SaveType = m64p_settings.savetype;
    settings.DisableExtraMem = m64p_settings.disableextramem;
    settings.TransferPak = m64p_settings.transferpak;
    settings.CountPerOp = m64p_settings.countperop;
    settings.SiDMADuration = m64p_settings.sidmaduration;
    return true;
}

CORE_EXPORT bool CoreStoreCurrentDefaultRomSettings(void)
{
    CoreRomSettings settings;

    if (!CoreGetCurrentRomSettings(settings))
    {
        return false;
    }

    l_DefaultRomSettings = settings;
    l_HasDefaultRomSettings = true;
    return true;
}

CORE_EXPORT bool CoreClearCurrentDefaultRomSettings(void)
{
    l_HasDefaultRomSettings = false;
    return true;
}

CORE_EXPORT bool CoreGetCurrentDefaultRomSettings(CoreRomSettings& settings)
{
    std::string error;

    if (!l_HasDefaultRomSettings)
    {
        error = "CoreGetCurrentDefaultRomSettings Failed: ";
        error += "cannot retreive default ROM settings when no defaults have been stored!";
        CoreSetError(error);
        return false;
    }

    settings = l_DefaultRomSettings;
    return true;
}

CORE_EXPORT bool CoreApplyRomSettings(CoreRomSettings settings)
{
    std::string       error;
    m64p_error        ret;
    m64p_rom_settings m64p_settings;

    if (!m64p::Core.IsHooked())
    {
        return false;
    }

    if (!CoreHasRomOpen())
    {
        error = "CoreApplyRomSettings Failed: ";
        error += "cannot apply rom settings when no ROM has been opened!";
        CoreSetError(error);
        return false;
    }

    // retrieve ROM settings
    ret = m64p::Core.DoCommand(M64CMD_ROM_GET_SETTINGS, sizeof(m64p_rom_settings), &m64p_settings);
    if (ret != M64ERR_SUCCESS)
    {
        CoreCloseRom();
        error = "CoreApplyRomSettings m64p::Core.DoCommand(M64CMD_ROM_GET_SETTINGS) Failed: ";
        error += m64p::Core.ErrorMessage(ret);
        CoreSetError(error);
        return false;
    }

    // overide a few settings
    m64p_settings.savetype = settings.SaveType;
    m64p_settings.disableextramem = settings.DisableExtraMem;
    m64p_settings.transferpak = settings.TransferPak;
    m64p_settings.countperop = settings.CountPerOp;
    m64p_settings.sidmaduration = settings.SiDMADuration;

    // apply ROM settings
    ret = m64p::Core.DoCommand(M64CMD_ROM_SET_SETTINGS, sizeof(m64p_rom_settings), &m64p_settings);
    if (ret != M64ERR_SUCCESS)
    {
        CoreCloseRom();
        error = "CoreApplyRomSettings m64p::Core.DoCommand(M64CMD_ROM_SET_SETTINGS) Failed: ";
        error += m64p::Core.ErrorMessage(ret);
        CoreSetError(error);
    }

    return ret == M64ERR_SUCCESS;
}

CORE_EXPORT bool CoreApplyRomSettingsOverlay(void)
{
    CoreRomSettings settings;

    if (!CoreGetCurrentDefaultRomSettings(settings))
    {
        return false;
    }

    // don't do anything when section doesn't exist
    if (!CoreSettingsSectionExists(settings.MD5))
    {
        return false;
    }

    // or when we don't override the settings
    if (!CoreSettingsGetBoolValue(SettingsID::Game_OverrideSettings, settings.MD5))
    {
        return false;
    }

    settings.SaveType = CoreSettingsGetIntValue(SettingsID::Game_SaveType, settings.MD5);
    settings.DisableExtraMem = CoreSettingsGetBoolValue(SettingsID::Game_DisableExtraMem, settings.MD5);
    settings.TransferPak = CoreSettingsGetBoolValue(SettingsID::Game_TransferPak, settings.MD5);
    settings.CountPerOp = CoreSettingsGetIntValue(SettingsID::Game_CountPerOp, settings.MD5);
    settings.SiDMADuration = CoreSettingsGetIntValue(SettingsID::Game_SiDmaDuration, settings.MD5);

    return CoreApplyRomSettings(settings);
}

CORE_EXPORT bool CoreRomNeedsHostSettings(std::filesystem::path file)
{
    CoreRomSettings defaultSettings;

    if (!CoreGetCachedRomHeaderAndSettings(file, nullptr, nullptr, &defaultSettings, nullptr))
    {
        return false;
    }

    return std::ranges::any_of(l_NameOnlyGoodNames, [&](const char* name)
    {
        return defaultSettings.GoodName == name;
    });
}

CORE_EXPORT bool CoreGetHostNetplayRomSettings(std::filesystem::path file, std::optional<CoreNetplayRomSettings>& settings)
{
    CoreRomSettings defaultSettings;

    settings.reset();
    if (!CoreGetCachedRomHeaderAndSettings(file, nullptr, nullptr, &defaultSettings, nullptr))
    {
        return false;
    }

    // A ROM the database only knows by its internal name gets other settings on
    // builds without that lookup, so the host always sends them, and replays
    // record them. Builds that can't read them refuse the match.
    const bool nameOnly = CoreRomNeedsHostSettings(file);

    CoreNetplayRomSettings own = to_netplay_settings(defaultSettings);
    // the same test as CoreApplyRomSettingsOverlay
    if (CoreSettingsSectionExists(defaultSettings.MD5) &&
        CoreSettingsGetBoolValue(SettingsID::Game_OverrideSettings, defaultSettings.MD5))
    {
        own.SaveType = static_cast<uint16_t>(CoreSettingsGetIntValue(SettingsID::Game_SaveType, defaultSettings.MD5));
        own.DisableExtraMem = CoreSettingsGetBoolValue(SettingsID::Game_DisableExtraMem, defaultSettings.MD5);
        own.TransferPak = CoreSettingsGetBoolValue(SettingsID::Game_TransferPak, defaultSettings.MD5);
        own.CountPerOp = CoreSettingsGetIntValue(SettingsID::Game_CountPerOp, defaultSettings.MD5);
        own.SiDMADuration = CoreSettingsGetIntValue(SettingsID::Game_SiDmaDuration, defaultSettings.MD5);
    }
    if (!nameOnly && own == to_netplay_settings(defaultSettings))
    {
        return true;
    }
    if (!is_valid_netplay_settings(own))
    {
        CoreSetError("This game's settings are out of range for netplay. Check them in Settings, under this game.");
        return false;
    }

    settings = own;
    return true;
}

CORE_EXPORT void CoreSetNetplayRomSettings(const std::optional<CoreNetplayRomSettings>& settings)
{
    l_HasNetplayRomSettings = true;
    l_NetplayRomSettings = settings;
}

CORE_EXPORT void CoreClearNetplayRomSettings(void)
{
    l_HasNetplayRomSettings = false;
    l_NetplayRomSettings.reset();
}

CORE_EXPORT bool CoreGetNetplayRomSettings(CoreNetplayRomSettings& settings)
{
    if (!l_HasNetplayRomSettings || !l_NetplayRomSettings.has_value())
    {
        return false;
    }

    settings = *l_NetplayRomSettings;
    return true;
}

CORE_EXPORT bool CoreGetMatchRomSettings(std::filesystem::path file, CoreNetplayRomSettings& settings)
{
    CoreRomSettings defaultSettings;

    if (CoreGetNetplayRomSettings(settings))
    {
        return true;
    }
    if (!CoreGetCachedRomHeaderAndSettings(file, nullptr, nullptr, &defaultSettings, nullptr))
    {
        return false;
    }

    settings = to_netplay_settings(defaultSettings);
    return is_valid_netplay_settings(settings);
}

CORE_EXPORT std::string CoreSerializeNetplayRomSettings(const CoreNetplayRomSettings& settings)
{
    std::string out(l_NetplayRomSettingsMagic, sizeof(l_NetplayRomSettingsMagic));
    append_le(out, settings.SaveType, 2);
    append_le(out, settings.DisableExtraMem ? 1 : 0, 1);
    append_le(out, settings.TransferPak ? 1 : 0, 1);
    append_le(out, static_cast<uint32_t>(settings.CountPerOp), 4);
    append_le(out, static_cast<uint32_t>(settings.SiDMADuration), 4);
    return out;
}

CORE_EXPORT bool CoreDeserializeNetplayRomSettings(const std::string& in, CoreNetplayRomSettings& settings)
{
    const size_t offset = sizeof(l_NetplayRomSettingsMagic);
    CoreNetplayRomSettings parsed;

    if (in.size() != offset + 12 ||
        std::memcmp(in.data(), l_NetplayRomSettingsMagic, offset) != 0 ||
        read_le(in, offset + 2, 1) > 1 ||
        read_le(in, offset + 3, 1) > 1)
    {
        CoreSetError("CoreDeserializeNetplayRomSettings: invalid ROM settings");
        return false;
    }

    parsed.SaveType = static_cast<uint16_t>(read_le(in, offset, 2));
    parsed.DisableExtraMem = read_le(in, offset + 2, 1) != 0;
    parsed.TransferPak = read_le(in, offset + 3, 1) != 0;
    parsed.CountPerOp = static_cast<int32_t>(read_le(in, offset + 4, 4));
    parsed.SiDMADuration = static_cast<int32_t>(read_le(in, offset + 8, 4));
    if (!is_valid_netplay_settings(parsed))
    {
        CoreSetError("CoreDeserializeNetplayRomSettings: ROM settings out of range");
        return false;
    }

    settings = parsed;
    return true;
}

bool CoreApplyNetplayRomSettings(bool enabled)
{
    CoreRomSettings settings;

    if (!enabled || !l_HasNetplayRomSettings)
    {
        return true;
    }

    // from the ROM database's settings, not this PC's per-game ones
    if (!CoreGetCurrentDefaultRomSettings(settings))
    {
        return false;
    }

    if (l_NetplayRomSettings.has_value())
    {
        settings.SaveType = l_NetplayRomSettings->SaveType;
        settings.DisableExtraMem = l_NetplayRomSettings->DisableExtraMem;
        settings.TransferPak = l_NetplayRomSettings->TransferPak;
        settings.CountPerOp = l_NetplayRomSettings->CountPerOp;
        settings.SiDMADuration = l_NetplayRomSettings->SiDMADuration;
    }

    CoreAddCallbackMessage(CoreDebugMessageType::Info,
        std::string("Netplay ROM settings: ") + (l_NetplayRomSettings.has_value() ? "the host's" : "the ROM database's") +
        " (counter factor " + std::to_string(settings.CountPerOp) +
        ", SI DMA duration " + std::to_string(settings.SiDMADuration) +
        ", save type " + std::to_string(settings.SaveType) +
        ", memory " + (settings.DisableExtraMem ? "4" : "8") + " MB" +
        ", transfer pak " + (settings.TransferPak ? "on" : "off") + ")");
    return CoreApplyRomSettings(settings);
}
