#define CORE_INTERNAL
#include "NetplayControllers.hpp"
#include "Settings.hpp"
#include "Plugins.hpp"
#include "Library.hpp"
#include "Error.hpp"
#include "CachedRomHeaderAndSettings.hpp"
#include "RomHeader.hpp"
#include "RomSettings.hpp"

#include "m64p/Api.hpp"

#include <algorithm>
#include <mutex>
#include <vector>

//
// Local Variables
//

static std::mutex                            l_Mutex;
static std::optional<CoreNetplayControllers> l_Staged;
static std::optional<CoreNetplayControllers> l_Session;

static constexpr unsigned char l_SerializedVersion = 1;
static constexpr size_t        l_SerializedSize    = 8;
// One memory pak's bytes in a rollback state (session_controllers.c).
static constexpr uint32_t      l_MempakSize        = 0x8000;
// The ports the paks are in (SESSION_PAK_PORTS_SIZE there).
static constexpr uint32_t      l_PakPortsSize      = 8;

//
// Local Functions
//

static bool is_valid_pak(unsigned char pak)
{
    return pak == static_cast<unsigned char>(CoreNetplayPak::None) ||
        pak == static_cast<unsigned char>(CoreNetplayPak::Memory) ||
        pak == static_cast<unsigned char>(CoreNetplayPak::Rumble);
}

// The section RMG-Input reads controller's settings from (its load_settings):
// the player's profile, its user profile when it has one, and the game's own
// profile when there is one that's in use.
static std::string usb_profile_section(int controller, const std::string& romMd5)
{
    std::string section = "Rosalie's Mupen GUI - Input Plugin Profile " + std::to_string(controller);
    const std::string gameSection = section + " Game " + romMd5;

    const std::string userProfile = CoreSettingsGetStringValue(SettingsID::Input_UseProfile, section);
    if (!userProfile.empty())
    {
        const std::vector<std::string> profiles = CoreSettingsGetStringListValue(SettingsID::Input_Profiles);
        const std::string userSection = "Rosalie's Mupen GUI - Input Plugin User Profile \"" + userProfile + "\"";
        if (std::find(profiles.begin(), profiles.end(), userProfile) != profiles.end() &&
            CoreSettingsSectionExists(userSection))
        {
            section = userSection;
        }
    }

    if (!romMd5.empty() && CoreSettingsSectionExists(gameSection) &&
        (!CoreSettingsKeyExists(gameSection, "UseGameProfile") ||
         CoreSettingsGetBoolValue(SettingsID::Input_UseGameProfile, gameSection)))
    {
        section = gameSection;
    }

    return section;
}

template<typename T>
static T get_core_symbol(const char* symbol)
{
    const auto handle = m64p::Core.GetHandle();
    return handle != nullptr ? reinterpret_cast<T>(CoreGetLibrarySymbol(handle, symbol)) : nullptr;
}

// Leaves out of controllers what the ROM database rules out for the game
// with this MD5 and these header CRCs (rom.c's get_rom_database_paks).
static void apply_rom_database_paks(const std::string& md5, uint32_t crc1, uint32_t crc2,
    CoreNetplayControllers& controllers)
{
    using GetRomDatabasePaks = int (*)(const char*, unsigned int, unsigned int);
    const auto getPaks = get_core_symbol<GetRomDatabasePaks>("get_rom_database_paks");
    // a core without it can't run session controllers either
    const int allowed = getPaks != nullptr ? getPaks(md5.c_str(), crc1, crc2) : 3;
    for (CoreNetplayPak& pak : controllers.Paks)
    {
        if ((pak == CoreNetplayPak::Memory && (allowed & 1) == 0) ||
            (pak == CoreNetplayPak::Rumble && (allowed & 2) == 0))
        {
            pak = CoreNetplayPak::None;
        }
    }
}

//
// Exported Functions
//

CORE_EXPORT CoreNetplayPak CoreGetLocalNetplayPak(int controller, const std::string& romMd5)
{
    if (controller < 0 || controller > 3)
    {
        return CoreNetplayPak::None;
    }

    const int type = CoreGetInputPlayerTypes()[static_cast<size_t>(controller)];
    switch (type)
    {
    case 0: // USB controller or keyboard (RMG-Input)
    {
        const std::string section = usb_profile_section(controller, romMd5);
        if (!CoreSettingsSectionExists(section))
        {
            return CoreNetplayPak::None;
        }
        // RMG-Input's N64ControllerPak: 0 Memory Pak (also when unset), 1
        // Rumble Pak, 2 Transfer Pak (none online), 3 none.
        switch (CoreSettingsGetIntValue(SettingsID::Input_Pak, section))
        {
        case 0:
            return CoreNetplayPak::Memory;
        case 1:
            return CoreNetplayPak::Rumble;
        default:
            return CoreNetplayPak::None;
        }
    }
    case 1: // raphnet adapter: what the controller has plugged in, as the
            // plugin last found it while no game ran. A Controller Pak (any
            // other pak than a Rumble Pak) brings the match's blank memory
            // pak; the real one isn't touched. Else a Rumble Pak: also with
            // no pak or no answer, for pads with their own rumble (the plugin
            // runs the motor only when the controller's own pak is one).
        return CorePluginsInputGetPak(controller) == 1 ? CoreNetplayPak::Memory : CoreNetplayPak::Rumble;
    default: // GameCube adapter: a Rumble Pak if the player chose one
    {
        const std::vector<int> paks = CoreSettingsGetIntListValue(SettingsID::GCAInput_Paks);
        const size_t index = static_cast<size_t>(controller);
        return index < paks.size() && paks[index] == static_cast<int>(CoreNetplayPak::Rumble) ?
            CoreNetplayPak::Rumble : CoreNetplayPak::None;
    }
    }
}

CORE_EXPORT bool CoreApplyRomDatabaseToNetplayControllers(std::filesystem::path file, CoreNetplayControllers& controllers)
{
    CoreRomHeader header;
    CoreRomSettings defaultSettings;
    if (!CoreGetCachedRomHeaderAndSettings(file, nullptr, &header, &defaultSettings, nullptr))
    {
        return false;
    }
    apply_rom_database_paks(defaultSettings.MD5, header.CRC1, header.CRC2, controllers);
    return true;
}

bool CoreApplyRomDatabaseToOpenRomControllers(CoreNetplayControllers& controllers)
{
    CoreRomHeader header;
    CoreRomSettings settings;
    if (!CoreGetCurrentRomHeader(header) || !CoreGetCurrentRomSettings(settings))
    {
        return false;
    }
    apply_rom_database_paks(settings.MD5, header.CRC1, header.CRC2, controllers);
    return true;
}

CORE_EXPORT std::string CoreSerializeNetplayControllers(const CoreNetplayControllers& controllers)
{
    std::string out(l_SerializedSize, '\0');
    out[0] = static_cast<char>(l_SerializedVersion);
    out[1] = static_cast<char>(std::clamp(controllers.Ports, 0, 4));
    for (size_t i = 0; i < controllers.Paks.size(); i++)
    {
        out[2 + i] = static_cast<char>(controllers.Paks[i]);
    }
    out[6] = static_cast<char>(controllers.PluggedPorts);
    return out;
}

CORE_EXPORT bool CoreDeserializeNetplayControllers(const std::string& in, CoreNetplayControllers& controllers)
{
    if (in.size() != l_SerializedSize ||
        static_cast<unsigned char>(in[0]) != l_SerializedVersion ||
        static_cast<unsigned char>(in[1]) < 1 || static_cast<unsigned char>(in[1]) > 4 ||
        (static_cast<unsigned char>(in[6]) >> static_cast<unsigned char>(in[1])) != 0 || in[7] != '\0')
    {
        CoreSetError("CoreDeserializeNetplayControllers: invalid controllers");
        return false;
    }

    CoreNetplayControllers parsed;
    parsed.Ports = static_cast<unsigned char>(in[1]);
    for (size_t i = 0; i < parsed.Paks.size(); i++)
    {
        const unsigned char pak = static_cast<unsigned char>(in[2 + i]);
        if (!is_valid_pak(pak))
        {
            CoreSetError("CoreDeserializeNetplayControllers: invalid pak");
            return false;
        }
        parsed.Paks[i] = static_cast<CoreNetplayPak>(pak);
    }
    parsed.PluggedPorts = static_cast<unsigned char>(in[6]);

    controllers = parsed;
    return true;
}

CORE_EXPORT void CoreSetNetplayControllers(const CoreNetplayControllers& controllers)
{
    std::lock_guard<std::mutex> lock(l_Mutex);
    l_Staged = controllers;
}

CORE_EXPORT void CoreClearNetplayControllers(void)
{
    std::lock_guard<std::mutex> lock(l_Mutex);
    l_Staged.reset();
}

CORE_EXPORT bool CoreGetNetplayControllers(CoreNetplayControllers& controllers)
{
    std::lock_guard<std::mutex> lock(l_Mutex);
    if (!l_Staged.has_value())
    {
        return false;
    }
    controllers = *l_Staged;
    return true;
}

CORE_EXPORT bool CoreGetSessionControllers(CoreNetplayControllers& controllers)
{
    std::lock_guard<std::mutex> lock(l_Mutex);
    if (!l_Session.has_value())
    {
        return false;
    }
    controllers = *l_Session;
    return true;
}

bool CoreApplySessionControllers(const std::optional<CoreNetplayControllers>& controllers)
{
    using SetSessionControllers = void (*)(int, int, const unsigned char*);
    const auto setSessionControllers = get_core_symbol<SetSessionControllers>("set_session_controllers");

    std::lock_guard<std::mutex> lock(l_Mutex);
    l_Session.reset();
    if (setSessionControllers == nullptr)
    {
        if (controllers.has_value())
        {
            CoreSetError("CoreApplySessionControllers: this mupen64plus core can't emulate a session's controllers");
        }
        return !controllers.has_value();
    }

    unsigned char paks[4] = {};
    const int ports = controllers.has_value() ? std::clamp(controllers->Ports, 1, 4) : 0;
    for (size_t i = 0; controllers.has_value() && i < controllers->Paks.size(); i++)
    {
        paks[i] = static_cast<int>(i) < ports ? static_cast<unsigned char>(controllers->Paks[i]) : 0;
    }
    const int pluggedPorts = controllers.has_value() ? controllers->PluggedPorts : 0;
    using SetSessionPortsPlugged = void (*)(int);
    const auto setPortsPlugged = get_core_symbol<SetSessionPortsPlugged>("set_session_ports_plugged");
    if (pluggedPorts != 0 && setPortsPlugged == nullptr)
    {
        CoreSetError("CoreApplySessionControllers: this mupen64plus core can't unplug a session's controllers");
        return false;
    }
    setSessionControllers(controllers.has_value() ? 1 : 0, ports, paks);
    if (pluggedPorts != 0)
    {
        setPortsPlugged(pluggedPorts);
    }

    if (controllers.has_value())
    {
        CoreNetplayControllers session;
        session.Ports = ports;
        session.PluggedPorts = static_cast<uint8_t>(pluggedPorts);
        for (size_t i = 0; i < session.Paks.size(); i++)
        {
            session.Paks[i] = static_cast<CoreNetplayPak>(paks[i]);
        }
        l_Session = session;
    }
    return true;
}

uint32_t CoreGetSessionMempakStateBytes(void)
{
    std::lock_guard<std::mutex> lock(l_Mutex);
    if (!l_Session.has_value())
    {
        return 0;
    }
    const auto mempaks = std::count(l_Session->Paks.begin(), l_Session->Paks.end(), CoreNetplayPak::Memory);
    return l_PakPortsSize + (mempaks == 0 ? 0 : static_cast<uint32_t>(sizeof(uint32_t) + mempaks * l_MempakSize));
}

int CoreGetSessionPakMap(void)
{
    using GetSessionPakMap = int (*)(void);
    const auto getMap = get_core_symbol<GetSessionPakMap>("get_session_pak_map");
    return getMap != nullptr ? getMap() : -1;
}

bool CoreSetSessionPakMap(int map)
{
    using SetSessionPakMap = int (*)(int);
    const auto setMap = get_core_symbol<SetSessionPakMap>("set_session_pak_map");
    return setMap != nullptr && setMap(map) != 0;
}

int CoreSwapPakMapPorts(int map, int portA, int portB)
{
    if (map < 0 || portA < 1 || portA > 4 || portB < 1 || portB > 4 || portA == portB)
    {
        return map;
    }
    const int shiftA = (portA - 1) * 2;
    const int shiftB = (portB - 1) * 2;
    const int pakA = (map >> shiftA) & 3;
    const int pakB = (map >> shiftB) & 3;
    return (map & ~((3 << shiftA) | (3 << shiftB))) | (pakB << shiftA) | (pakA << shiftB);
}

void CoreSetSessionPluggedPorts(int ports)
{
    using SetSessionPortsPlugged = void (*)(int);
    static SetSessionPortsPlugged setPorts = nullptr;
    static m64p_dynlib_handle setPortsHandle = nullptr;

    // every frame, reruns included
    const auto handle = m64p::Core.GetHandle();
    if (handle != setPortsHandle)
    {
        setPortsHandle = handle;
        setPorts = get_core_symbol<SetSessionPortsPlugged>("set_session_ports_plugged");
    }
    if (setPorts != nullptr)
    {
        setPorts(ports);
    }
}

int CoreGetSessionRumbleMask(void)
{
    using GetSessionRumbleMask = int (*)(void);
    static GetSessionRumbleMask getMask = nullptr;
    static m64p_dynlib_handle getMaskHandle = nullptr;

    const auto handle = m64p::Core.GetHandle();
    if (handle != getMaskHandle)
    {
        getMaskHandle = handle;
        getMask = get_core_symbol<GetSessionRumbleMask>("get_session_rumble_mask");
    }
    return getMask != nullptr ? getMask() : 0;
}
