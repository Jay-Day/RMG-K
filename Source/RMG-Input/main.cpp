/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#define CORE_PLUGIN
#define M64P_PLUGIN_PROTOTYPES 1
#define INPUT_PLUGIN_API_VERSION 0x020100

#include "UserInterface/MainDialog.hpp"
#include "Thread/HotkeysThread.hpp"
#include "Thread/SDLThread.hpp"
#include "common.hpp"
#include "DeviceIdentity.hpp"
#include "UsbStickRange.hpp"
#include "main.hpp"

#define M64P_PLUGIN_PROTOTYPES 1
#include <RMG-Core/m64p/api/m64p_common.h>
#include <RMG-Core/m64p/api/m64p_plugin.h>
#include <RMG-Core/m64p/api/m64p_custom.h>
#include <RMG-Core/m64p/api/m64p_types.h>

#include <RMG-Core/SpeedLimiter.hpp>
#include <RMG-Core/PreciseWait.hpp>
#include <RMG-Core/ReportSchedule.hpp>
#include <RMG-Core/Directories.hpp>
#include <RMG-Core/SpeedFactor.hpp>
#include <RMG-Core/Screenshot.hpp>
#include <RMG-Core/Emulation.hpp>
#include <RMG-Core/SaveState.hpp>
#include <RMG-Core/Settings.hpp>
#include <RMG-Core/Netplay.hpp>
#include <RMG-Core/Plugins.hpp>
#include <RMG-Core/Kaillera.hpp>
#include <RMG-Core/Cheats.hpp>
#include <RMG-Core/Video.hpp>
#include <RMG-Core/Core.hpp>

#include <QGuiApplication>
#include <QApplication>
#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <system_error>
#include <thread>
#include <vector>

//
// Local Defines
//

#define NUM_CONTROLLERS    4

#define RD_GETSTATUS        0x00   // get status
#define RD_READKEYS         0x01   // read button values
#define RD_READPAK          0x02   // read from controllerpack
#define RD_WRITEPAK         0x03   // write to controllerpack
#define RD_RESETCONTROLLER  0xff   // reset controller
#define RD_READEEPROM       0x04   // read eeprom
#define RD_WRITEEPROM       0x05   // write eeprom

#define PAK_IO_RUMBLE       0xC000 // the address where rumble-commands are sent to

//
// Local Structures
//

struct InputMapping
{
    std::vector<std::string> Name;
    std::vector<int>         Type;
    std::vector<int>         Data;
    std::vector<int>         ExtraData;
    int                      Count = 0;
};

struct InputProfile
{
    std::string SettingsSection;
    bool PluggedIn    = false;
    double DeadzoneValue = 0.0;
    int StickAxisMax = USB_STICK_REAL_N64_RANGE;

    N64ControllerPak ControllerPak = N64ControllerPak::None;

    // input device information
    std::string DeviceName;
    std::string DevicePath;
    std::string DeviceSerial;
    std::string DeviceGUID;
    InputDeviceType DeviceType = InputDeviceType::Invalid;
    std::chrono::time_point<std::chrono::high_resolution_clock> LastDeviceCheckTime = std::chrono::high_resolution_clock::now();

    // Gameboy information
    std::string GameboyRom;
    std::string GameboySave;

    // input device
    SDL_Joystick* SDLJoystick = nullptr;
    SDL_Gamepad*  SDLGamepad  = nullptr;

    // buttons
    InputMapping Button_A;
    InputMapping Button_B;
    InputMapping Button_Start;
    InputMapping Button_DpadUp;
    InputMapping Button_DpadDown;
    InputMapping Button_DpadLeft;
    InputMapping Button_DpadRight;
    InputMapping Button_CButtonUp;
    InputMapping Button_CButtonDown;
    InputMapping Button_CButtonLeft;
    InputMapping Button_CButtonRight;
    InputMapping Button_LeftShoulder;
    InputMapping Button_RightShoulder;
    InputMapping Button_ZTrigger;
    InputMapping Button_ZTrigger2;

    // analog stick
    InputMapping AnalogStick_Up;
    InputMapping AnalogStick_Down;
    InputMapping AnalogStick_Left;
    InputMapping AnalogStick_Right;

    // hotkeys
    bool Hotkey_Shutdown_Pressed = false;
    InputMapping Hotkey_Shutdown;
    bool Hotkey_Exit_Pressed = false;
    InputMapping Hotkey_Exit;
    bool Hotkey_SoftReset_Pressed = false;
    InputMapping Hotkey_SoftReset;
    bool Hotkey_HardReset_Pressed = false;
    InputMapping Hotkey_HardReset;
    bool Hotkey_Resume_Pressed = false;
    InputMapping Hotkey_Resume;
    bool Hotkey_Screenshot_Pressed = false;
    InputMapping Hotkey_Screenshot;
    bool Hotkey_LimitFPS_Pressed = false;
    InputMapping Hotkey_LimitFPS;
    bool Hotkey_SpeedFactor_Pressed = false;
    InputMapping Hotkey_SpeedFactor25;
    InputMapping Hotkey_SpeedFactor50;
    InputMapping Hotkey_SpeedFactor75;
    InputMapping Hotkey_SpeedFactor100;
    InputMapping Hotkey_SpeedFactor125;
    InputMapping Hotkey_SpeedFactor150;
    InputMapping Hotkey_SpeedFactor175;
    InputMapping Hotkey_SpeedFactor200;
    InputMapping Hotkey_SpeedFactor225;
    InputMapping Hotkey_SpeedFactor250;
    InputMapping Hotkey_SpeedFactor275;
    InputMapping Hotkey_SpeedFactor300;
    bool Hotkey_SaveState_Pressed = false;
    InputMapping Hotkey_SaveState;
    bool Hotkey_LoadState_Pressed = false;
    InputMapping Hotkey_LoadState;
    bool Hotkey_GSButton_Pressed = false;
    InputMapping Hotkey_GSButton;
    bool Hotkey_SaveStateSlot_Pressed = false;
    InputMapping Hotkey_SaveStateSlot0;
    InputMapping Hotkey_SaveStateSlot1;
    InputMapping Hotkey_SaveStateSlot2;
    InputMapping Hotkey_SaveStateSlot3;
    InputMapping Hotkey_SaveStateSlot4;
    InputMapping Hotkey_SaveStateSlot5;
    InputMapping Hotkey_SaveStateSlot6;
    InputMapping Hotkey_SaveStateSlot7;
    InputMapping Hotkey_SaveStateSlot8;
    InputMapping Hotkey_SaveStateSlot9;
    bool Hotkey_IncreaseSaveStateSlot_Pressed = false;
    InputMapping Hotkey_IncreaseSaveStateSlot;
    bool Hotkey_DecreaseSaveStateSlot_Pressed = false;
    InputMapping Hotkey_DecreaseSaveStateSlot;
    bool Hotkey_MemoryPak_Pressed = false;
    InputMapping Hotkey_MemoryPak;
    bool Hotkey_RumblePak_Pressed = false;
    InputMapping Hotkey_RumblePak;
    bool Hotkey_NoPak_Pressed = false;
    InputMapping Hotkey_NoPak;
    bool Hotkey_Fullscreen_Pressed = false;
    InputMapping Hotkey_Fullscreen;
};

//
// Local variables
//

// SDL thread
static Thread::SDLThread *l_SDLThread = nullptr;

// Hotkeys thread (for when paused)
static Thread::HotkeysThread *l_HotkeysThread = nullptr;

// input profiles
static InputProfile l_InputProfiles[NUM_CONTROLLERS];

// whether we have mupen64plus' control info
static bool l_HasControlInfo = false;

// mupen64plus control info
static CONTROL_INFO l_ControlInfo;

// The controllers this plugin plays, bit 0 for controller 1: all of them, or
// with RMG-Input-Mixed only the players who use a USB controller or keyboard.
static int l_OwnedControllers = 0xf;

static bool owns_controller(int index)
{
    return (l_OwnedControllers & (1 << index)) != 0;
}

// The controller's place among this plugin's: Automatic takes the controller
// in that place, so a mixed setup's first USB player gets the first one.
static int owned_controller_rank(int index)
{
    int rank = 0;
    for (int i = 0; i < index; i++)
    {
        if (owns_controller(i)) rank++;
    }
    return rank;
}

#define RAPHNET_VENDOR_ID 0x289b

// Whether a player uses the raphnet type, while RMG-Input-Mixed runs this
// plugin: its types, also when a game chose it over the configured plugin.
static bool raphnet_player_in_use(void)
{
    const std::array<int, 4> types = CoreGetInputPlayerTypes(CORE_MIXED_INPUT_PLUGIN);
    return std::find(types.begin(), types.end(), 1) != types.end();
}

// mupen64plus debug callback
static void (*l_DebugCallback)(void *, int, const char *) = nullptr;
static void *l_DebugCallContext                           = nullptr;

// keyboard state
static bool l_KeyboardState[SDL_SCANCODE_COUNT];

// config GUI state
static bool l_IsConfigGuiOpen = false;
// Serializes device/profile handoff with game reads and the paused-game hotkey
// thread. Never held while a configuration dialog runs its event loop.
static std::recursive_mutex l_InputMutex;

// Button hints (rollback netplay). Each official input sample arms a ticket;
// until it expires, a thread refreshes the pads about every millisecond and
// publishes the controller's state when it changes, so the peer can predict
// it before the official input arrives. Never changes input values.
struct PadSampleRequest
{
    int Control = -1;
    std::uint64_t Ticket = 0;
    InputPadSample Publish = nullptr;
    std::chrono::steady_clock::time_point Expires;
};
static std::mutex l_PadSampleMutex;
static std::condition_variable l_PadSampleWake;
static PadSampleRequest l_PadSampleRequest; // guarded by l_PadSampleMutex
static bool l_PadSampleStop = false;        // guarded by l_PadSampleMutex
static std::thread l_PadSampleThread;       // guarded by l_PadSampleMutex

// Pad schedule (rollback netplay). While netplay keeps asking for it, the same
// thread times when the pad's new states arrive and fits the interval they
// arrive on, so netplay can wait for a state that's due just after its read.
struct PadScheduleRequest
{
    int Control = -1;
    std::chrono::steady_clock::time_point Expires;
};
static PadScheduleRequest l_PadScheduleRequest;   // guarded by l_PadSampleMutex
static std::mutex l_PadScheduleMutex;
static rmgk::input::ReportSchedule l_PadSchedule; // guarded by l_PadScheduleMutex
static int l_PadScheduleControl = -1;             // guarded by l_PadScheduleMutex

// Pad state age (rollback netplay's pad_wait log). The sample thread publishes
// which controller it times, when it last looked at that controller's joystick,
// and when its newest joystick state arrived (steady clock microseconds, 0 =
// not known): the middle of the look gap it changed in. The netplay read stamps
// a newer state it finds itself (GetKeys), between the thread's last look and
// the read, so the age is right straight after the read. Atomics, so
// InputGetPadStateAgeUs on the emulation thread never waits on the thread's SDL calls.
static std::atomic<int> l_PadSeenControl{-1};
static std::atomic<std::int64_t> l_PadSeenLookUs{0};
static std::atomic<std::int64_t> l_PadSeenChangeUs{0};
static std::atomic<std::uint64_t> l_PadSeenRaw{0}; // the joystick state l_PadSeenChangeUs is for

// The sample thread and the read can both find the same new state: only the first stamps it.
static void stamp_pad_state(std::uint64_t raw, std::int64_t arrivedUs)
{
    std::uint64_t seen = l_PadSeenRaw.load();
    if (seen != raw && l_PadSeenRaw.compare_exchange_strong(seen, raw))
    {
        l_PadSeenChangeUs.store(arrivedUs);
    }
}

//
// Local Functions
//

static void load_inputmapping_settings(InputMapping* mapping, std::string section,
    SettingsID inputNameSettingsId, SettingsID inputTypeSettingsId, 
    SettingsID dataSettingsId, SettingsID extraDataSettingsId)
{
    mapping->Name = CoreSettingsGetStringListValue(inputNameSettingsId, section);
    mapping->Type = CoreSettingsGetIntListValue(inputTypeSettingsId, section);
    mapping->Data = CoreSettingsGetIntListValue(dataSettingsId, section);
    mapping->ExtraData = CoreSettingsGetIntListValue(extraDataSettingsId, section);
    mapping->Count = std::min(mapping->Type.size(), std::min(mapping->Data.size(), mapping->ExtraData.size()));

    // check if mapping is old profile type,
    // it should be true when the minimum of the lengths
    // of all int lists is 0, and the name isn't empty or whitespace
    if (mapping->Count == 0 &&
        !mapping->Name.empty() && !mapping->Name[0].empty() &&
        mapping->Name[0].find_first_not_of(' ') != std::string::npos)
    {
        mapping->Type.push_back(CoreSettingsGetIntValue(inputTypeSettingsId, section));
        mapping->Data.push_back(CoreSettingsGetIntValue(dataSettingsId, section));
        mapping->ExtraData.push_back(CoreSettingsGetIntValue(extraDataSettingsId, section));
        mapping->Count = 1;
    }
}

static const char* input_device_type_to_string(const InputDeviceType type)
{
    switch (type)
    {
        case InputDeviceType::Invalid:
            return "Invalid";
        case InputDeviceType::None:
            return "None";
        case InputDeviceType::Automatic:
            return "Automatic";
        case InputDeviceType::Joystick:
            return "Joystick";
        case InputDeviceType::Keyboard:
            return "Keyboard";
        default:
            return "Unknown";
    }
}

static void log_profile_state(const int index, const std::string& context, const InputProfile& profile, const std::string& section)
{
    std::string debugMessage = context;
    debugMessage += " [Port " + std::to_string(index) + "]: ";
    debugMessage += "section=\"" + section + "\", ";
    debugMessage += "PluggedIn=";
    debugMessage += profile.PluggedIn ? "true" : "false";
    debugMessage += ", DeviceType=" + std::string(input_device_type_to_string(profile.DeviceType));
    debugMessage += ", DeviceName=\"" + profile.DeviceName + "\"";
    debugMessage += ", DevicePath=\"" + profile.DevicePath + "\"";
    debugMessage += ", DeviceSerial=\"" + profile.DeviceSerial + "\"";
    PluginDebugMessage(M64MSG_VERBOSE, debugMessage);
}

static void load_settings(void)
{
    std::string gameId;
    CoreRomSettings romSettings;

    std::string userProfileSectionBase = "Rosalie's Mupen GUI - Input Plugin User Profile";
    std::vector<std::string> userProfiles;
    std::vector<std::string>::iterator userProfilesIter;

    // try to retrieve current ROM settings
    if (CoreGetCurrentRomSettings(romSettings))
    {
        gameId = romSettings.MD5;
    }

    // retrieve all user profiles
    userProfiles = CoreSettingsGetStringListValue(SettingsID::Input_Profiles);

    for (int i = 0; i < NUM_CONTROLLERS; i++)
    {
        InputProfile* profile = &l_InputProfiles[i];
        std::string section     = "Rosalie's Mupen GUI - Input Plugin Profile " + std::to_string(i);
        std::string gameSection = section + " Game " + gameId;
        std::string userProfileSection;
        std::string userProfileName;

        // when a user profile has been specified,
        // ensure it exists in the profile list and
        // in the settings, if it does,
        // use that user profile
        userProfileName = CoreSettingsGetStringValue(SettingsID::Input_UseProfile, section);
        if (!userProfileName.empty())
        {
            userProfilesIter = std::find(userProfiles.begin(), userProfiles.end(), userProfileName);
            if (userProfilesIter != userProfiles.end())
            {
                userProfileSection = userProfileSectionBase;
                userProfileSection += " \"" + userProfileName + "\"";
                if (CoreSettingsSectionExists(userProfileSection))
                {
                    section = userProfileSection;
                }
            }
        }

        // if game ID was retrieved,
        // check if game section exists,
        // if it does, check if the 'UseGameProfile' key exists,
        // if it doesn't then use the profile, else
        // check if the value is true
        if (!gameId.empty())
        {
            if (CoreSettingsSectionExists(gameSection))
            {
                if (!CoreSettingsKeyExists(gameSection, "UseGameProfile") ||
                    CoreSettingsGetBoolValue(SettingsID::Input_UseGameProfile, gameSection))
                {
                    section = gameSection;
                }
            }
        }

        profile->SettingsSection = section;
        // when the settings section doesn't exist,
        // disable profile
        if (!CoreSettingsSectionExists(section))
        {
            profile->PluggedIn = false;
            log_profile_state(i, "load_settings()", *profile, section);
            continue;
        }

        profile->PluggedIn = owns_controller(i) && CoreSettingsGetBoolValue(SettingsID::Input_PluggedIn, section);
        profile->DeadzoneValue = static_cast<double>(CoreSettingsGetIntValue(SettingsID::Input_Deadzone, section)) / 100.0;
        profile->ControllerPak = static_cast<N64ControllerPak>(CoreSettingsGetIntValue(SettingsID::Input_Pak, section));
        profile->DeviceName = CoreSettingsGetStringValue(SettingsID::Input_DeviceName, section);
        profile->DevicePath = CoreSettingsGetStringValue(SettingsID::Input_DevicePath, section);
        profile->DeviceSerial = CoreSettingsGetStringValue(SettingsID::Input_DeviceSerial, section);
        profile->DeviceGUID = CoreSettingsGetStringValue(SettingsID::Input_DeviceGUID, section);
        profile->DeviceType = static_cast<InputDeviceType>(CoreSettingsGetIntValue(SettingsID::Input_DeviceType, section));
        profile->GameboyRom = CoreSettingsGetStringValue(SettingsID::Input_GameboyRom, section);
        profile->GameboySave = CoreSettingsGetStringValue(SettingsID::Input_GameboySave, section);
        profile->StickAxisMax = LoadUsbStickRange(section);

#define LOAD_INPUT_MAPPING(mapping, setting) \
        load_inputmapping_settings(&profile->mapping, section, SettingsID::setting##_Name, SettingsID::setting##_InputType, SettingsID::setting##_Data, SettingsID::setting##_ExtraData)

        // load inputmapping settings
        LOAD_INPUT_MAPPING(Button_A,            Input_A);
        LOAD_INPUT_MAPPING(Button_B,            Input_B);
        LOAD_INPUT_MAPPING(Button_Start,        Input_Start);
        LOAD_INPUT_MAPPING(Button_DpadUp,       Input_DpadUp);
        LOAD_INPUT_MAPPING(Button_DpadDown,     Input_DpadDown);
        LOAD_INPUT_MAPPING(Button_DpadLeft,     Input_DpadLeft);
        LOAD_INPUT_MAPPING(Button_DpadRight,    Input_DpadRight);
        LOAD_INPUT_MAPPING(Button_CButtonUp,    Input_CButtonUp);
        LOAD_INPUT_MAPPING(Button_CButtonDown,  Input_CButtonDown);
        LOAD_INPUT_MAPPING(Button_CButtonLeft,  Input_CButtonLeft);
        LOAD_INPUT_MAPPING(Button_CButtonRight, Input_CButtonRight);
        LOAD_INPUT_MAPPING(Button_LeftShoulder,  Input_LeftShoulder);
        LOAD_INPUT_MAPPING(Button_RightShoulder, Input_RightShoulder);
        LOAD_INPUT_MAPPING(Button_ZTrigger,     Input_ZTrigger);
        LOAD_INPUT_MAPPING(Button_ZTrigger2,    Input_ZTrigger2);
        LOAD_INPUT_MAPPING(AnalogStick_Up,      Input_AnalogStickUp);
        LOAD_INPUT_MAPPING(AnalogStick_Down,    Input_AnalogStickDown);
        LOAD_INPUT_MAPPING(AnalogStick_Left,    Input_AnalogStickLeft);
        LOAD_INPUT_MAPPING(AnalogStick_Right,   Input_AnalogStickRight);

        // load hotkeys settings
        LOAD_INPUT_MAPPING(Hotkey_Shutdown,       Input_Hotkey_Shutdown);
        LOAD_INPUT_MAPPING(Hotkey_Exit,           Input_Hotkey_Exit);
        LOAD_INPUT_MAPPING(Hotkey_SoftReset,      Input_Hotkey_SoftReset);
        LOAD_INPUT_MAPPING(Hotkey_HardReset,      Input_Hotkey_HardReset);
        LOAD_INPUT_MAPPING(Hotkey_Resume,         Input_Hotkey_Resume);
        LOAD_INPUT_MAPPING(Hotkey_Screenshot,     Input_Hotkey_Screenshot);
        LOAD_INPUT_MAPPING(Hotkey_LimitFPS,       Input_Hotkey_LimitFPS);
        LOAD_INPUT_MAPPING(Hotkey_SpeedFactor25,  Input_Hotkey_SpeedFactor25);
        LOAD_INPUT_MAPPING(Hotkey_SpeedFactor50,  Input_Hotkey_SpeedFactor50);
        LOAD_INPUT_MAPPING(Hotkey_SpeedFactor75,  Input_Hotkey_SpeedFactor75);
        LOAD_INPUT_MAPPING(Hotkey_SpeedFactor100, Input_Hotkey_SpeedFactor100);
        LOAD_INPUT_MAPPING(Hotkey_SpeedFactor125, Input_Hotkey_SpeedFactor125);
        LOAD_INPUT_MAPPING(Hotkey_SpeedFactor150, Input_Hotkey_SpeedFactor150);
        LOAD_INPUT_MAPPING(Hotkey_SpeedFactor175, Input_Hotkey_SpeedFactor175);
        LOAD_INPUT_MAPPING(Hotkey_SpeedFactor200, Input_Hotkey_SpeedFactor200);
        LOAD_INPUT_MAPPING(Hotkey_SpeedFactor225, Input_Hotkey_SpeedFactor225);
        LOAD_INPUT_MAPPING(Hotkey_SpeedFactor250, Input_Hotkey_SpeedFactor250);
        LOAD_INPUT_MAPPING(Hotkey_SpeedFactor275, Input_Hotkey_SpeedFactor275);
        LOAD_INPUT_MAPPING(Hotkey_SpeedFactor300, Input_Hotkey_SpeedFactor300);
        LOAD_INPUT_MAPPING(Hotkey_SaveState,      Input_Hotkey_SaveState);
        LOAD_INPUT_MAPPING(Hotkey_LoadState,      Input_Hotkey_LoadState);
        LOAD_INPUT_MAPPING(Hotkey_GSButton,       Input_Hotkey_GSButton);
        LOAD_INPUT_MAPPING(Hotkey_SaveStateSlot0, Input_Hotkey_SaveStateSlot0);
        LOAD_INPUT_MAPPING(Hotkey_SaveStateSlot1, Input_Hotkey_SaveStateSlot1);
        LOAD_INPUT_MAPPING(Hotkey_SaveStateSlot2, Input_Hotkey_SaveStateSlot2);
        LOAD_INPUT_MAPPING(Hotkey_SaveStateSlot3, Input_Hotkey_SaveStateSlot3);
        LOAD_INPUT_MAPPING(Hotkey_SaveStateSlot4, Input_Hotkey_SaveStateSlot4);
        LOAD_INPUT_MAPPING(Hotkey_SaveStateSlot5, Input_Hotkey_SaveStateSlot5);
        LOAD_INPUT_MAPPING(Hotkey_SaveStateSlot6, Input_Hotkey_SaveStateSlot6);
        LOAD_INPUT_MAPPING(Hotkey_SaveStateSlot7, Input_Hotkey_SaveStateSlot7);
        LOAD_INPUT_MAPPING(Hotkey_SaveStateSlot8, Input_Hotkey_SaveStateSlot8);
        LOAD_INPUT_MAPPING(Hotkey_SaveStateSlot9, Input_Hotkey_SaveStateSlot9);
        LOAD_INPUT_MAPPING(Hotkey_IncreaseSaveStateSlot, Input_Hotkey_IncreaseSaveStateSlot);
        LOAD_INPUT_MAPPING(Hotkey_DecreaseSaveStateSlot, Input_Hotkey_DecreaseSaveStateSlot);
        LOAD_INPUT_MAPPING(Hotkey_MemoryPak,  Input_Hotkey_MemoryPak);
        LOAD_INPUT_MAPPING(Hotkey_RumblePak,  Input_Hotkey_RumblePak);
        LOAD_INPUT_MAPPING(Hotkey_NoPak,      Input_Hotkey_NoPak);
        LOAD_INPUT_MAPPING(Hotkey_Fullscreen, Input_Hotkey_Fullscreen);

#undef LOAD_INPUT_MAPPING

        log_profile_state(i, "load_settings()", *profile, section);
    }
}

static void apply_controller_profiles(void)
{
    // only apply profile when 
    // we have the control info
    if (!l_HasControlInfo)
    {
        return;
    }

    for (int i = 0; i < NUM_CONTROLLERS; i++)
    {
        InputProfile* profile = &l_InputProfiles[i];
        int plugin = PLUGIN_NONE;

        switch (profile->ControllerPak)
        {
            case N64ControllerPak::MemoryPak:
                plugin = PLUGIN_MEMPAK;
                break;
            case N64ControllerPak::RumblePak:
                plugin = PLUGIN_RAW;
                break;
            case N64ControllerPak::TransferPak:
                plugin = PLUGIN_TRANSFER_PAK;
                break;
            default:
                plugin = PLUGIN_NONE;
                break;
        }

        std::string pluginDebugMessage = "apply_controller_profiles(): ";
        pluginDebugMessage += "Port " + std::to_string(i);
        pluginDebugMessage += " setting Present=";
        pluginDebugMessage += profile->PluggedIn ? "1" : "0";
        pluginDebugMessage += ", Plugin=" + std::to_string(plugin);
        PluginDebugMessage(M64MSG_VERBOSE, pluginDebugMessage);

        l_ControlInfo.Controls[i].Present = profile->PluggedIn ? 1 : 0;
        l_ControlInfo.Controls[i].Plugin  = plugin;
        l_ControlInfo.Controls[i].RawData = 0;
        l_ControlInfo.Controls[i].Type    = CONT_TYPE_STANDARD;
    }
}

static void controller_rumble_stop(InputProfile* profile); // forward declaration

static void switch_controller_pak(InputProfile* profile, const int Control, const int pak)
{
    const int currentPak = l_ControlInfo.Controls[Control].Plugin;

    // we don't need to do anything,
    // when the current pak matches
    if (currentPak == pak)
    {
        return;
    }

    l_ControlInfo.Controls[Control].Plugin = pak;

    // when switching from rumble pak to a different pak,
    // ensure that we stop the controller's rumble
    if (currentPak == PLUGIN_RAW)
    {
        controller_rumble_stop(profile);
    }
}

static void apply_gameboy_settings(void)
{
    SettingsID gameBoyRomSettings[] =
    {
        SettingsID::Core_Gameboy_P1_Rom,
        SettingsID::Core_Gameboy_P2_Rom,
        SettingsID::Core_Gameboy_P3_Rom,
        SettingsID::Core_Gameboy_P4_Rom,
    };

    SettingsID gameBoySaveSettings[] =
    {
        SettingsID::Core_Gameboy_P1_Save,
        SettingsID::Core_Gameboy_P2_Save,
        SettingsID::Core_Gameboy_P3_Save,
        SettingsID::Core_Gameboy_P4_Save,
    };

    for (int i = 0; i < NUM_CONTROLLERS; i++)
    {
        InputProfile* profile = &l_InputProfiles[i];

        CoreSettingsSetValue(gameBoyRomSettings[i], profile->GameboyRom);
        CoreSettingsSetValue(gameBoySaveSettings[i], profile->GameboySave);
    }

    CoreSettingsSave();
}

static std::string string_from_const_char(const char* str)
{
    std::string string;
    if (str != nullptr)
    {
        string = str;
    }
    return string;
}

static void open_controller_automatic(int index, InputProfile* profile, SDL_JoystickID* joysticks, int joysticksCount)
{
    bool foundJoystick = false;
    SDL_JoystickID joystickId;
    std::string debugMessage;

    std::string debugMessageBase;
    debugMessageBase = "open_controller_automatic(";
    debugMessageBase += std::to_string(index);
    debugMessageBase += "): ";

    // the index among this plugin's controllers, the same as index unless
    // other players use another controller type
    const int rank = owned_controller_rank(index);
    for (int i = rank; i < joysticksCount; i++)
    {
        joystickId = joysticks[i];

        if (SDL_IsGamepad(joystickId))
        {
            profile->SDLGamepad = SDL_OpenGamepad(joystickId);
            if (profile->SDLGamepad == nullptr)
            {
                debugMessage = debugMessageBase + "SDL_OpenGamepad Failed: ";
                debugMessage += SDL_GetError();
                PluginDebugMessage(M64MSG_ERROR, debugMessage);
                continue;
            }

            profile->SDLJoystick = SDL_GetGamepadJoystick(profile->SDLGamepad);
            if (profile->SDLJoystick == nullptr)
            {
                debugMessage = debugMessageBase + "SDL_GetGamepadJoystick Failed: ";
                debugMessage += SDL_GetError();
                PluginDebugMessage(M64MSG_WARNING, debugMessage);
            }

            debugMessage = debugMessageBase + "found gamepad: ";
            debugMessage += string_from_const_char(SDL_GetGamepadName(profile->SDLGamepad));
            PluginDebugMessage(M64MSG_VERBOSE, debugMessage);

            foundJoystick = true;
            break;
        }
        else
        {
            profile->SDLJoystick = SDL_OpenJoystick(joystickId);
            profile->SDLGamepad = nullptr;
            if (profile->SDLJoystick == nullptr)
            {
                debugMessage = debugMessageBase + "SDL_OpenJoystick Failed: ";
                debugMessage += SDL_GetError();
                PluginDebugMessage(M64MSG_ERROR, debugMessage);
                continue;
            }

            debugMessage = debugMessageBase + "found joystick: ";
            debugMessage += string_from_const_char(SDL_GetJoystickName(profile->SDLJoystick));
            PluginDebugMessage(M64MSG_VERBOSE, debugMessage);

            foundJoystick = true;
            break;
        }
    }

    if (!foundJoystick)
    { // fallback to keyboard
        if (rank == 0)
        {
            debugMessage = debugMessageBase + "falling back to keyboard";
            PluginDebugMessage(M64MSG_VERBOSE, debugMessage);

            profile->DeviceType = InputDeviceType::Keyboard;
        }
        else
        {
            debugMessage = debugMessageBase + "no device found";
            PluginDebugMessage(M64MSG_VERBOSE, debugMessage);

            profile->PluggedIn = false;

            // only override present in core
            // when we have the control info
            if (l_HasControlInfo)
            {
                l_ControlInfo.Controls[index].Present = 0;
            }
        }
    }
}

static void open_controller(int index, InputProfile* profile, SDL_JoystickID* joysticks, int joysticksCount)
{
    SDL_JoystickID joystickId;
    SDL_Joystick* joystick = nullptr;
    SDL_Gamepad* gamepad = nullptr;
    bool foundJoystick = false;
    std::string errorMessage;
    std::string debugMessage;

    std::string deviceName;

    std::vector<InputDeviceIdentity> identities;
    for (int i = 0; i < joysticksCount; ++i)
        identities.push_back(ReadInputDeviceIdentity(joysticks[i]));
    const int selected = FindInputDevice(
        {profile->DeviceName, profile->DevicePath, profile->DeviceSerial, profile->DeviceGUID}, identities);

    for (int i = 0; i < joysticksCount; i++)
    {
        if (i != selected) continue;
        joystickId = joysticks[i];

        if (SDL_IsGamepad(joystickId))
        {
            gamepad = SDL_OpenGamepad(joystickId);
            if (gamepad == nullptr)
            {
                errorMessage = "open_controller(): SDL_OpenGamepad Failed: ";
                errorMessage += SDL_GetError();
                PluginDebugMessage(M64MSG_ERROR, errorMessage);
                continue;
            }
            
            joystick = SDL_GetGamepadJoystick(gamepad);
            if (joystick == nullptr)
            {
                errorMessage = "open_controller(): SDL_GetGamepadJoystick Failed: ";
                errorMessage += SDL_GetError();
                PluginDebugMessage(M64MSG_WARNING, errorMessage);
            }

            deviceName = string_from_const_char(SDL_GetGamepadName(gamepad));
        }
        else
        {
            gamepad  = nullptr;
            joystick = SDL_OpenJoystick(joystickId);
            if (joystick == nullptr)
            {
                errorMessage = "open_controller(): SDL_OpenJoystick Failed: ";
                errorMessage += SDL_GetError();
                PluginDebugMessage(M64MSG_ERROR, errorMessage);
                continue;
            }

            deviceName = string_from_const_char(SDL_GetJoystickName(joystick));
        }

        if (joystick != nullptr)
        {
            profile->SDLJoystick = joystick;
            profile->SDLGamepad = gamepad;
            foundJoystick = true;
            // Remember resolved identity/paths without replacing an absent
            // preference. This also upgrades legacy name/slot-only profiles.
            const auto& identity = identities[i];
            if (profile->DeviceGUID != identity.guid || profile->DevicePath != identity.path ||
                profile->DeviceName != identity.name ||
                (!identity.serial.empty() && profile->DeviceSerial != identity.serial))
            {
                profile->DeviceGUID = identity.guid;
                profile->DeviceName = identity.name;
                profile->DevicePath = identity.path;
                if (!identity.serial.empty()) profile->DeviceSerial = identity.serial;
                CoreSettingsSetValue(SettingsID::Input_DeviceGUID, profile->SettingsSection, profile->DeviceGUID);
                CoreSettingsSetValue(SettingsID::Input_DeviceName, profile->SettingsSection, profile->DeviceName);
                CoreSettingsSetValue(SettingsID::Input_DevicePath, profile->SettingsSection, profile->DevicePath);
                CoreSettingsSetValue(SettingsID::Input_DeviceSerial, profile->SettingsSection, profile->DeviceSerial);
                CoreSettingsSave();
            }
            debugMessage = "open_controller(" + std::to_string(index) + "): matched configured device name=\"" + deviceName + "\"";
            PluginDebugMessage(M64MSG_VERBOSE, debugMessage);
            return;
        }

        if (gamepad != nullptr)
        {
            SDL_CloseGamepad(gamepad);
            gamepad = nullptr;
            joystick = nullptr; // owned by SDL3
        }
        else if (joystick != nullptr)
        {
            SDL_CloseJoystick(joystick);
            joystick = nullptr;
        }
    }

    if (!foundJoystick)
    {
        std::string debugMessageBase = "open_controller(): profile[" + std::to_string(index) + "] failed to find selected device: ";
        debugMessageBase += "selected name=\"" + profile->DeviceName + "\"";
        debugMessageBase += ", path=\"" + profile->DevicePath + "\"";
        debugMessageBase += ", serial=\"" + profile->DeviceSerial + "\"";
        PluginDebugMessage(M64MSG_WARNING, debugMessageBase);

        profile->PluggedIn = false;
        // A missing physical device supplies neutral input. Keep the emulated
        // port configured so selecting a powered-on device mid-game works even
        // when it was absent at game start, without changing session topology.

        profile->SDLGamepad = nullptr;
        profile->SDLJoystick = nullptr;
    }
}

static void close_controller(InputProfile* profile)
{
    if (profile->SDLGamepad != nullptr)
    {
        SDL_CloseGamepad(profile->SDLGamepad);
        profile->SDLGamepad = nullptr;
        profile->SDLJoystick = nullptr; // owned by SDL3
    }
    else if (profile->SDLJoystick != nullptr)
    {
        SDL_CloseJoystick(profile->SDLJoystick);
        profile->SDLJoystick = nullptr;
    }
}

static void controller_rumble_start(InputProfile* profile)
{
    if (profile->SDLGamepad != nullptr)
    {
        SDL_RumbleGamepad(profile->SDLGamepad, 0xFFFF, 0xFFFF, SDL_HAPTIC_INFINITY);
    }
    else if (profile->SDLJoystick != nullptr)
    {
        SDL_RumbleJoystick(profile->SDLJoystick, 0xFFFF, 0xFFFF, SDL_HAPTIC_INFINITY);
    }
}

static void controller_rumble_stop(InputProfile* profile)
{
    if (profile->SDLGamepad != nullptr)
    {
        SDL_RumbleGamepad(profile->SDLGamepad,  0, 0, 0);
    }
    else if (profile->SDLJoystick != nullptr)
    {
        SDL_RumbleJoystick(profile->SDLJoystick,  0, 0, 0);
    }
}

static void open_controllers(void)
{
    // force re-fresh joystick list
    SDL_UpdateJoysticks();

    int joysticksCount = 0;
    SDL_JoystickID* joysticks = SDL_GetJoysticks(&joysticksCount);

    // Leave out joysticks without inputs, such as a raphnet adapter's config
    // interface: listed before its pad, it took Automatic's first port, and
    // with it open every SDL_UpdateJoysticks() call is slow. Counting needs an
    // open joystick, so each stays open until the ports have opened theirs:
    // a port then gets the same joystick instead of opening the device again.
    std::vector<SDL_Joystick*> counted;
    if (std::any_of(std::begin(l_InputProfiles), std::end(l_InputProfiles), [](const InputProfile& profile)
        { return profile.DeviceType == InputDeviceType::Automatic || profile.DeviceType == InputDeviceType::Joystick; }))
    {
        int usableCount = 0;
        for (int i = 0; i < joysticksCount; i++)
        {
            SDL_Joystick* joystick = SDL_OpenJoystick(joysticks[i]);
            if (joystick != nullptr)
            {
                counted.push_back(joystick);
            }
            if (InputDeviceHasInputs(joystick))
            {
                joysticks[usableCount++] = joysticks[i];
            }
            else
            {
                PluginDebugMessage(M64MSG_VERBOSE, "open_controllers(): left out \"" +
                    string_from_const_char(SDL_GetJoystickName(joystick)) + "\": no axis, button or hat");
            }
        }
        joysticksCount = usableCount;
    }

    // With RMG-Input-Mixed and a player of the raphnet type, the raphnet
    // plugin plays the raphnet adapters: Automatic leaves them to it, so the
    // first USB/keyboard player doesn't read that player's controller too.
    std::vector<SDL_JoystickID> automaticJoysticks(joysticks, joysticks + joysticksCount);
    if (l_OwnedControllers != 0xf && raphnet_player_in_use())
    {
        // (erase/remove_if: this plugin may be built as C++17, without std::erase_if)
        automaticJoysticks.erase(std::remove_if(automaticJoysticks.begin(), automaticJoysticks.end(),
            [](SDL_JoystickID id) { return SDL_GetJoystickVendorForID(id) == RAPHNET_VENDOR_ID; }), automaticJoysticks.end());
    }

    for (int i = 0; i < NUM_CONTROLLERS; i++)
    {
        InputProfile* profile = &l_InputProfiles[i];

        close_controller(profile);
        if (!owns_controller(i))
        { // another controller type's player
            continue;
        }
        std::string debugMessage = "open_controllers(): preparing port " + std::to_string(i) +
            " (" + std::string(input_device_type_to_string(profile->DeviceType)) + ")";
        PluginDebugMessage(M64MSG_VERBOSE, debugMessage);

        if (profile->DeviceType == InputDeviceType::Automatic)
        {
            open_controller_automatic(i, profile, automaticJoysticks.data(), static_cast<int>(automaticJoysticks.size()));
        }
        else if (profile->DeviceType == InputDeviceType::Joystick)
        {
            open_controller(i, profile, joysticks, joysticksCount);
        }
    }

    for (SDL_Joystick* joystick : counted)
    {
        SDL_CloseJoystick(joystick);
    }

    if (joysticks != nullptr)
    {
        SDL_free(joysticks);
    }
}

static void close_controllers(void)
{
    for (int i = 0; i < NUM_CONTROLLERS; i++)
    {
        InputProfile* profile = &l_InputProfiles[i];

        close_controller(profile);
    }
}

static int get_button_state(InputProfile* profile, const InputMapping* inputMapping, const bool allPressed = false)
{
    int state = 0;
    int full_state = 0;

    for (int i = 0; i < inputMapping->Count; i++)
    {
        const int data = inputMapping->Data[i];
        const int extraData = inputMapping->ExtraData[i];

        switch (static_cast<InputType>(inputMapping->Type[i]))
        {
            case InputType::GamepadButton:
            {
                state = SDL_GetGamepadButton(profile->SDLGamepad, static_cast<SDL_GamepadButton>(data));
            } break;
            case InputType::GamepadAxis:
            {
                int axis_value = SDL_GetGamepadAxis(profile->SDLGamepad, static_cast<SDL_GamepadAxis>(data));
                state = (abs(axis_value) >= (SDL_AXIS_PEAK / 2) && (extraData ? axis_value > 0 : axis_value < 0)) ? 1 : 0;
            } break;
            case InputType::JoystickButton:
            {
                state = SDL_GetJoystickButton(profile->SDLJoystick, data);
            } break;
            case InputType::JoystickHat:
            {
                state = (SDL_GetJoystickHat(profile->SDLJoystick, data) & extraData) ? 1 : 0;
            } break;
            case InputType::JoystickAxis:
            {
                int axis_value = SDL_GetJoystickAxis(profile->SDLJoystick, data);
                state = (abs(axis_value) >= (SDL_AXIS_PEAK / 2) && (extraData ? axis_value > 0 : axis_value < 0)) ? 1 : 0;
            } break;
            case InputType::Keyboard:
            {
                state = l_KeyboardState[data] ? 1 : 0;
            } break;
            default:
                break;
        }

        if (allPressed && i > 0)
        {
            full_state &= state;
        }
        else
        {
            full_state |= state;
        }

        // early return when needed
        if (allPressed && !full_state)
        {
            return full_state;
        }
    }

    return full_state;
}

// returns axis input scaled to the range [-1, 1]
static double get_axis_state(InputProfile* profile, const InputMapping* inputMapping, const int direction, const double value, bool& useButtonMapping, bool& buttonPressed)
{
    double axis_state   = value;
    bool   button_state = false;

    for (int i = 0; i < inputMapping->Count; i++)
    {
        const int data = inputMapping->Data[i];
        const int extraData = inputMapping->ExtraData[i];

        switch (static_cast<InputType>(inputMapping->Type[i]))
        {
            case InputType::GamepadButton:
            {
                button_state |= SDL_GetGamepadButton(profile->SDLGamepad, static_cast<SDL_GamepadButton>(data));
            } break;
            case InputType::GamepadAxis:
            {
                double axis_value = SDL_GetGamepadAxis(profile->SDLGamepad, static_cast<SDL_GamepadAxis>(data));
                if (axis_value < -32767.0) axis_value = -32767.0;
                if (extraData ? axis_value > 0 : axis_value < 0)
                {
                    axis_value = (axis_value / SDL_AXIS_PEAK);
                    axis_value = abs(axis_value) * direction;
                    axis_state = axis_value;
                }
            } break;
            case InputType::JoystickButton:
            {
                button_state |= SDL_GetJoystickButton(profile->SDLJoystick, data);
            } break;
            case InputType::JoystickHat:
            {
                button_state |= (SDL_GetJoystickHat(profile->SDLJoystick, data) & extraData) ? 1 : 0;
            } break;
            case InputType::JoystickAxis:
            {
                double axis_value = SDL_GetJoystickAxis(profile->SDLJoystick, data);
                if (axis_value < -32767.0) axis_value = -32767.0;
                if (extraData ? axis_value > 0 : axis_value < 0)
                {
                    axis_value = (axis_value / SDL_AXIS_PEAK);
                    axis_value = abs(axis_value) * direction;
                    axis_state = axis_value;
                }
            } break;
            case InputType::Keyboard:
            {
                button_state |= l_KeyboardState[data];
            } break;
            default:
                break;
        }
    }

    buttonPressed = button_state;

    // when a button has been mapped
    // to an axis, we should prioritize
    // the button when it's been pressed
    if (button_state)
    {
        useButtonMapping = true;
        return direction;
    }
    else if (!useButtonMapping)
    {
        return axis_state;
    } 
    else
    {
        return value;
    }
}

static unsigned char data_crc(unsigned char *data, int length)
{
    unsigned char remainder = data[0];

    int byte = 1;
    unsigned char bit = 0;

    while (byte <= length)
    {
        int highBit = ((remainder & 0x80) != 0);
        remainder = remainder << 1;

        remainder += (byte < length && data[byte] & (0x80 >> bit )) ? 1 : 0;

        remainder ^= (highBit) ? 0x85 : 0;

        bit++;
        byte += bit/8;
        bit %= 8;
    }

    return remainder;
}

// Without fire, only reports whether a hotkey is held: no action runs and the
// pressed state stays as it is (the button hint thread reads this way).
static bool check_hotkeys(int Control, bool fire = true)
{
    std::lock_guard<std::recursive_mutex> lock(l_InputMutex);
    if (l_IsConfigGuiOpen) return false;
    // A live replay viewer window (the one kind of process that doesn't write
    // the user's files) leaves controller hotkeys to the main window: every
    // open window sees the same button press, and one would save a state or
    // quit in each.
    static const bool viewerWindow = CoreUserFilesReadOnly();
    if (viewerWindow) return false;
    InputProfile* profile = &l_InputProfiles[Control];

    int state = 0;

    // we only have to check for hotkeys
    // when there's a controller opened
    if (profile->SDLJoystick == nullptr)
    {
        return false;
    }

#define DEFINE_HOTKEY(mapping, pressed, function, function2) \
    state = get_button_state(profile, &profile->mapping, true); \
    if (state) \
    { \
        if (fire && !profile->pressed) \
        { \
            profile->pressed = true; \
            function; \
        } \
        return true; \
    } \
    else if (fire && !state && profile->pressed) \
    { \
        function2; \
        profile->pressed = false; \
    }

    DEFINE_HOTKEY(Hotkey_Shutdown,              Hotkey_Shutdown_Pressed,      CoreStopEmulation(), );
    DEFINE_HOTKEY(Hotkey_Exit,                  Hotkey_Exit_Pressed,          QGuiApplication::quit(), );
    DEFINE_HOTKEY(Hotkey_SoftReset,             Hotkey_SoftReset_Pressed,     CoreResetEmulation(false), );
    DEFINE_HOTKEY(Hotkey_Resume,                Hotkey_Resume_Pressed,        CoreIsEmulationPaused() ? CoreResumeEmulation() : CorePauseEmulation(), );
    DEFINE_HOTKEY(Hotkey_Screenshot,            Hotkey_Screenshot_Pressed,    CoreTakeScreenshot(), );
    DEFINE_HOTKEY(Hotkey_LimitFPS,              Hotkey_LimitFPS_Pressed,      CoreSetSpeedLimiterState(!CoreIsSpeedLimiterEnabled()), );
    DEFINE_HOTKEY(Hotkey_SpeedFactor25,         Hotkey_SpeedFactor_Pressed,   CoreSetSpeedFactor(25), );
    DEFINE_HOTKEY(Hotkey_SpeedFactor50,         Hotkey_SpeedFactor_Pressed,   CoreSetSpeedFactor(50), );
    DEFINE_HOTKEY(Hotkey_SpeedFactor75,         Hotkey_SpeedFactor_Pressed,   CoreSetSpeedFactor(75), );
    DEFINE_HOTKEY(Hotkey_SpeedFactor100,        Hotkey_SpeedFactor_Pressed,   CoreSetSpeedFactor(100), );
    DEFINE_HOTKEY(Hotkey_SpeedFactor125,        Hotkey_SpeedFactor_Pressed,   CoreSetSpeedFactor(125), );
    DEFINE_HOTKEY(Hotkey_SpeedFactor150,        Hotkey_SpeedFactor_Pressed,   CoreSetSpeedFactor(150), );
    DEFINE_HOTKEY(Hotkey_SpeedFactor175,        Hotkey_SpeedFactor_Pressed,   CoreSetSpeedFactor(175), );
    DEFINE_HOTKEY(Hotkey_SpeedFactor200,        Hotkey_SpeedFactor_Pressed,   CoreSetSpeedFactor(200), );
    DEFINE_HOTKEY(Hotkey_SpeedFactor225,        Hotkey_SpeedFactor_Pressed,   CoreSetSpeedFactor(225), );
    DEFINE_HOTKEY(Hotkey_SpeedFactor250,        Hotkey_SpeedFactor_Pressed,   CoreSetSpeedFactor(250), );
    DEFINE_HOTKEY(Hotkey_SpeedFactor275,        Hotkey_SpeedFactor_Pressed,   CoreSetSpeedFactor(275), );
    DEFINE_HOTKEY(Hotkey_SpeedFactor300,        Hotkey_SpeedFactor_Pressed,   CoreSetSpeedFactor(300), );
    DEFINE_HOTKEY(Hotkey_SaveState,             Hotkey_SaveState_Pressed,     CoreSaveState(), );
    DEFINE_HOTKEY(Hotkey_LoadState,             Hotkey_LoadState_Pressed,     CoreLoadSaveState(), );
    DEFINE_HOTKEY(Hotkey_GSButton,              Hotkey_GSButton_Pressed,      CorePressGamesharkButton(true), CorePressGamesharkButton(false));
    DEFINE_HOTKEY(Hotkey_SaveStateSlot0,        Hotkey_SaveStateSlot_Pressed, CoreSetSaveStateSlot(0), );
    DEFINE_HOTKEY(Hotkey_SaveStateSlot1,        Hotkey_SaveStateSlot_Pressed, CoreSetSaveStateSlot(1), );
    DEFINE_HOTKEY(Hotkey_SaveStateSlot2,        Hotkey_SaveStateSlot_Pressed, CoreSetSaveStateSlot(2), );
    DEFINE_HOTKEY(Hotkey_SaveStateSlot3,        Hotkey_SaveStateSlot_Pressed, CoreSetSaveStateSlot(3), );
    DEFINE_HOTKEY(Hotkey_SaveStateSlot4,        Hotkey_SaveStateSlot_Pressed, CoreSetSaveStateSlot(4), );
    DEFINE_HOTKEY(Hotkey_SaveStateSlot5,        Hotkey_SaveStateSlot_Pressed, CoreSetSaveStateSlot(5), );
    DEFINE_HOTKEY(Hotkey_SaveStateSlot6,        Hotkey_SaveStateSlot_Pressed, CoreSetSaveStateSlot(6), );
    DEFINE_HOTKEY(Hotkey_SaveStateSlot7,        Hotkey_SaveStateSlot_Pressed, CoreSetSaveStateSlot(7), );
    DEFINE_HOTKEY(Hotkey_SaveStateSlot8,        Hotkey_SaveStateSlot_Pressed, CoreSetSaveStateSlot(8), );
    DEFINE_HOTKEY(Hotkey_SaveStateSlot9,        Hotkey_SaveStateSlot_Pressed, CoreSetSaveStateSlot(9), );
    DEFINE_HOTKEY(Hotkey_IncreaseSaveStateSlot, Hotkey_IncreaseSaveStateSlot_Pressed, CoreIncreaseSaveStateSlot(), );
    DEFINE_HOTKEY(Hotkey_DecreaseSaveStateSlot, Hotkey_DecreaseSaveStateSlot_Pressed, CoreDecreaseSaveStateSlot(), );
    DEFINE_HOTKEY(Hotkey_MemoryPak,             Hotkey_MemoryPak_Pressed,     switch_controller_pak(profile, Control, PLUGIN_MEMPAK), );
    DEFINE_HOTKEY(Hotkey_RumblePak,             Hotkey_RumblePak_Pressed,     switch_controller_pak(profile, Control, PLUGIN_RAW), );
    DEFINE_HOTKEY(Hotkey_NoPak,                 Hotkey_NoPak_Pressed,         switch_controller_pak(profile, Control, PLUGIN_NONE), );
    DEFINE_HOTKEY(Hotkey_Fullscreen,            Hotkey_Fullscreen_Pressed,    CoreToggleFullscreen(), );

#undef DEFINE_HOTKEY
    return false;
}

static void sdl_init()
{
    std::filesystem::path gameControllerDbPath;
    std::string debugMessage;
    int ret = -1;

    for (const int subsystem : {SDL_INIT_GAMEPAD, SDL_INIT_HAPTIC})
    {
        if (!SDL_WasInit(subsystem))
        {
            SDL_InitSubSystem(subsystem);
        }
    }

    gameControllerDbPath = CoreGetSharedDataDirectory();
    gameControllerDbPath += "/gamecontrollerdb.txt";

    // try to load SDL_GameControllerDB when the file exists
    if (std::filesystem::is_regular_file(gameControllerDbPath))
    {
        ret = SDL_AddGamepadMappingsFromFile(gameControllerDbPath.string().c_str());
        if (ret == -1)
        {
            debugMessage = "sdl_init(): SDL_AddGamepadMappingsFromFile Failed: ";
            debugMessage += SDL_GetError();
            PluginDebugMessage(M64MSG_WARNING, debugMessage);
        }
    }
    else
    {
        debugMessage = "sdl_init(): Cannot find SDL_GameControllerDB at \"";
        debugMessage += gameControllerDbPath.string().c_str();
        debugMessage += "\"!";
        PluginDebugMessage(M64MSG_WARNING, debugMessage);
    }
}

static void sdl_quit()
{
    for (const int subsystem : {SDL_INIT_GAMEPAD, SDL_INIT_HAPTIC})
    {
        if (SDL_WasInit(subsystem))
        {
            SDL_QuitSubSystem(subsystem);
        }
    }
}

static void stop_pad_sample_thread(void); // forward declaration

//
// Basic Plugin Functions
//

EXPORT m64p_error CALL PluginStartup(m64p_dynlib_handle CoreLibHandle, void *Context, void (*DebugCallback)(void *, int, const char *))
{
    if (l_SDLThread != nullptr)
    {
        return M64ERR_ALREADY_INIT;
    }

    // setup debug callback
    l_DebugCallback    = DebugCallback;
    l_DebugCallContext = Context;
    l_OwnedControllers = 0xf;

    sdl_init();

    l_SDLThread = new Thread::SDLThread(nullptr);
    l_SDLThread->start();

    l_HotkeysThread = new Thread::HotkeysThread([](int Control) { check_hotkeys(Control); }, nullptr);
    l_HotkeysThread->start();

    load_settings();

    return M64ERR_SUCCESS;
}

EXPORT m64p_error CALL PluginShutdown(void)
{
    if (l_SDLThread == nullptr)
    {
        return M64ERR_NOT_INIT;
    }

    stop_pad_sample_thread();

    {
        std::lock_guard<std::recursive_mutex> lock(l_InputMutex);
        l_IsConfigGuiOpen = true;
        close_controllers();
    }

    l_SDLThread->StopLoop();
    l_SDLThread->deleteLater();
    l_SDLThread = nullptr;

    l_HotkeysThread->StopLoop();
    l_HotkeysThread->deleteLater();
    l_HotkeysThread = nullptr;

    std::lock_guard<std::recursive_mutex> lock(l_InputMutex);
    sdl_quit();
    l_IsConfigGuiOpen = false;

    // clear debug callback
    l_DebugCallback    = nullptr;
    l_DebugCallContext = nullptr;

    return M64ERR_SUCCESS;
}

EXPORT m64p_error CALL PluginGetVersion(m64p_plugin_type *pluginType, int *pluginVersion, 
    int *apiVersion, const char **pluginNamePtr, int *capabilities)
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
        *pluginNamePtr = "Rosalie's Mupen GUI - Input Plugin";
    }

    if (capabilities != nullptr)
    {
        *capabilities = 0;
    }

    return M64ERR_SUCCESS;
}

//
// Custom Internal Plugin Functions
//

void PluginDebugMessage(int level, std::string message)
{
    if (l_DebugCallback == nullptr)
    {
        return;
    }

    l_DebugCallback(l_DebugCallContext, level, message.c_str());
}

//
// Custom Plugin Functions
//

static m64p_error configure_input(void (*showDialog)(void*), void* context, bool live)
{
    {
        std::lock_guard<std::recursive_mutex> lock(l_InputMutex);
        if (l_SDLThread == nullptr) return M64ERR_NOT_INIT;
        if (l_IsConfigGuiOpen) return M64ERR_INVALID_STATE;
        l_IsConfigGuiOpen = true;
        close_controllers();
    }

    // The unified dialog updates SDL itself. The legacy editor uses SDLThread.
    if (!live) l_SDLThread->SetAction(SDLThreadAction::SDLPumpEvents);
    showDialog(context);

    std::lock_guard<std::recursive_mutex> lock(l_InputMutex);
    // The game/application may have closed while the modal event loop ran.
    if (l_SDLThread == nullptr)
    {
        l_IsConfigGuiOpen = false;
        return M64ERR_SUCCESS;
    }

    if (!live)
    {
        l_SDLThread->SetAction(SDLThreadAction::None);
        while (l_SDLThread->GetCurrentAction() == SDLThreadAction::SDLPumpEvents)
            QThread::msleep(5);
    }

    // Live edits change local mappings/devices only. Preserve the emulated
    // controller count and Pak capabilities negotiated when the game started.
    const bool hadControlInfo = l_HasControlInfo;
    if (live) l_HasControlInfo = false;
    load_settings();
    if (!live)
    {
        if (!CoreHasInitNetplay()) apply_controller_profiles();
        apply_gameboy_settings();
    }
    open_controllers();
    if (live) l_HasControlInfo = hadControlInfo;
    std::fill(std::begin(l_KeyboardState), std::end(l_KeyboardState), false);
    l_IsConfigGuiOpen = false;
    return M64ERR_SUCCESS;
}

EXPORT m64p_error CALL PluginConfigWithRomConfig(void* parent, int romConfig, CoreRomHeader* romHeader, CoreRomSettings* romSettings)
{
    struct ConfigContext {
        void* parent;
        int romConfig;
        CoreRomHeader* header;
        CoreRomSettings* settings;
    } context{parent, romConfig, romHeader, romSettings};
    return configure_input([](void* data)
    {
        const auto& config = *static_cast<ConfigContext*>(data);
        UserInterface::MainDialog dialog(static_cast<QWidget*>(config.parent), l_SDLThread,
            config.romConfig, *config.header, *config.settings);
        dialog.exec();
    }, &context, false);
}

extern "C" EXPORT m64p_error CALL RMGInputConfigureLive(void (*showDialog)(void*), void* context)
{
    if (!showDialog) return M64ERR_INPUT_ASSERT;
    return configure_input(showDialog, context, true);
}

//
// Input Plugin Functions
//

EXPORT void CALL ControllerCommand(int Control, unsigned char* Command)
{
    std::lock_guard<std::recursive_mutex> lock(l_InputMutex);
    if (l_IsConfigGuiOpen) return;
    unsigned char* data = &Command[5];

    if (Control == -1)
    {
        return;
    }

    InputProfile* profile = &l_InputProfiles[Control];

    switch (Command[2])
    {
        case RD_GETSTATUS:
        case RD_READKEYS:
            break;
        case RD_READPAK:
            if (l_ControlInfo.Controls[Control].Plugin == PLUGIN_RAW)
            {
                unsigned int dwAddress = (Command[3] << 8) + (Command[4] & 0xE0);

                if ((dwAddress >= 0x8000 ) && (dwAddress < 0x9000 ))
                {
                    memset(data, 0x80, 32);
                }
                else
                {
                    memset(data, 0x00, 32);
                }

                data[32] = data_crc(data, 32);
            }
            break;
        case RD_WRITEPAK:
            if (l_ControlInfo.Controls[Control].Plugin == PLUGIN_RAW)
            {
                unsigned int dwAddress = (Command[3] << 8) + (Command[4] & 0xE0);
                if (dwAddress == PAK_IO_RUMBLE) 
                {
                    if (*data) 
                    {
                        controller_rumble_start(profile);
                    }
                    else
                    {
                        controller_rumble_stop(profile);
                    }
                }
                data[32] = data_crc( data, 32 );
            }
            break;
        case RD_RESETCONTROLLER:
        case RD_READEEPROM:
        case RD_WRITEEPROM:
            break;
    }
}

// Caller holds l_InputMutex. Without fireHotkeys, a held hotkey still
// reads as no input, but no hotkey action runs.
static void read_keys(int Control, BUTTONS* Keys, bool fireHotkeys)
{
    Keys->Value = 0;
    if (l_IsConfigGuiOpen) return;
    InputProfile* profile = &l_InputProfiles[Control];

    if (!profile->PluggedIn)
    {
        return;
    }

    // when we've matched a hotkey,
    // we don't need to check anything
    // else
    if (check_hotkeys(Control, fireHotkeys))
    {
        return;
    }

    Keys->A_BUTTON     = get_button_state(profile, &profile->Button_A);
    Keys->B_BUTTON     = get_button_state(profile, &profile->Button_B);
    Keys->START_BUTTON = get_button_state(profile, &profile->Button_Start);
    Keys->U_DPAD       = get_button_state(profile, &profile->Button_DpadUp);
    Keys->D_DPAD       = get_button_state(profile, &profile->Button_DpadDown);
    Keys->L_DPAD       = get_button_state(profile, &profile->Button_DpadLeft);
    Keys->R_DPAD       = get_button_state(profile, &profile->Button_DpadRight);
    Keys->U_CBUTTON    = get_button_state(profile, &profile->Button_CButtonUp);
    Keys->D_CBUTTON    = get_button_state(profile, &profile->Button_CButtonDown);
    Keys->L_CBUTTON    = get_button_state(profile, &profile->Button_CButtonLeft);
    Keys->R_CBUTTON    = get_button_state(profile, &profile->Button_CButtonRight);
    Keys->L_TRIG       = get_button_state(profile, &profile->Button_LeftShoulder);
    Keys->R_TRIG       = get_button_state(profile, &profile->Button_RightShoulder);
    Keys->Z_TRIG       = get_button_state(profile, &profile->Button_ZTrigger) ||
                         get_button_state(profile, &profile->Button_ZTrigger2);

    double inputX = 0, inputY = 0;
    bool useButtonMapping = false;
    bool upPressed = false, downPressed = false, leftPressed = false, rightPressed = false;

    inputY = get_axis_state(profile, &profile->AnalogStick_Up,    1, inputY, useButtonMapping, upPressed);
    inputY = get_axis_state(profile, &profile->AnalogStick_Down, -1, inputY, useButtonMapping, downPressed);
    if (upPressed && downPressed) inputY = 0;

    inputX = get_axis_state(profile, &profile->AnalogStick_Left, -1, inputX, useButtonMapping, leftPressed);
    inputX = get_axis_state(profile, &profile->AnalogStick_Right, 1, inputX, useButtonMapping, rightPressed);
    if (leftPressed && rightPressed) inputX = 0;

    // Scale each axis independently (like USBtoN64v2)
    // Range determines the maximum output: 100% = 127 (linear scale)
    const double deadzone = profile->DeadzoneValue;
    const int n64Max = profile->StickAxisMax;

    Keys->X_AXIS = ScaleUsbStickAxis(inputX, deadzone, n64Max);
    Keys->Y_AXIS = ScaleUsbStickAxis(inputY, deadzone, n64Max);

    // NOTE: Kaillera netplay synchronization moved to PIF RAM level
    // (See kaillera_update_input() in mupen64plus-core/src/main/kaillera.c)
    // This ensures sync works with ALL input plugins including raphnet
}

static void stamp_read_state(int control);

EXPORT void CALL GetKeys(int Control, BUTTONS* Keys)
{
    std::lock_guard<std::recursive_mutex> lock(l_InputMutex);
    read_keys(Control, Keys, true);
    stamp_read_state(Control);
}

// Every axis, button and hat, so each device report that changes anything
// counts, including stick noise finer than the N64 mapping.
static std::uint64_t raw_pad_state(SDL_Joystick* joystick)
{
    std::uint64_t state = 0;
    const int axes = SDL_GetNumJoystickAxes(joystick);
    const int buttons = SDL_GetNumJoystickButtons(joystick);
    const int hats = SDL_GetNumJoystickHats(joystick);
    for (int i = 0; i < axes; i++) state = state * 31 + static_cast<std::uint16_t>(SDL_GetJoystickAxis(joystick, i));
    for (int i = 0; i < buttons; i++) state = state * 31 + SDL_GetJoystickButton(joystick, i);
    for (int i = 0; i < hats; i++) state = state * 31 + SDL_GetJoystickHat(joystick, i);
    return state;
}

// Caller holds l_InputMutex. A read of the controller the sample thread times
// (rollback netplay's, after its own SDL refresh) may find a state the thread
// hasn't looked at yet: it arrived after the thread's last look.
static void stamp_read_state(int control)
{
    using namespace std::chrono;
    if (l_PadSeenControl.load() != control)
    {
        return;
    }
    SDL_Joystick* joystick = l_InputProfiles[control].SDLJoystick;
    const std::int64_t lookUs = l_PadSeenLookUs.load();
    if (joystick == nullptr || lookUs == 0)
    {
        return;
    }
    const std::int64_t nowUs = duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
    stamp_pad_state(raw_pad_state(joystick), (lookUs + nowUs) / 2);
}

// Gaps between observed pad state changes in 1 ms buckets, the last one for
// 20 ms and more: shows in testers' logs whether a pad reports on a fixed grid.
// Then what the schedule fit made of them.
static void log_pad_samples(std::array<unsigned int, 21>& gaps, unsigned int& polls, unsigned int& changes,
                            const rmgk::input::ReportScheduleFit& fit)
{
    if (polls == 0)
    {
        return;
    }

    std::string message = "pad samples: polls=" + std::to_string(polls) + " changes=" + std::to_string(changes) + " gaps_ms";
    for (std::size_t i = 0; i < gaps.size(); i++)
    {
        message += " " + std::to_string(i) + (i + 1 < gaps.size() ? ":" : "+:") + std::to_string(gaps[i]);
    }
    const rmgk::input::ReportSchedule& schedule = fit.Schedule();
    const rmgk::input::ReportScheduleStats& stats = fit.Stats();
    char fitText[600];
    std::snprintf(fitText, sizeof(fitText),
        " | schedule: locked=%d steady=%d interval_us=%.1f fast_interval_us=%.0f points=%d residual_us=%.0f"
        " margin_us=%.0f arrival_us_q05/q50/q95=%.0f/%.0f/%.0f observed=%u vague=%u on_grid=%u off_grid=%u"
        " late=%u locks=%u unlocks=%u fraction_fixes=%u unsteady_arrivals_offgrid/late/spread=%u/%u/%u",
        schedule.locked ? 1 : 0, schedule.steady ? 1 : 0, schedule.periodUs, schedule.fastIntervalUs,
        schedule.points, schedule.residualUs, schedule.marginUs, stats.q05Us, stats.q50Us, stats.q95Us,
        stats.observed, stats.vague, stats.onGrid, stats.offGrid, stats.late, stats.locks, stats.unlocks,
        stats.fractionFixes, stats.unsteadyOffGrid, stats.unsteadyLate, stats.unsteadySpread);
    message += fitText;
    PluginDebugMessage(M64MSG_INFO, message);
    gaps = {};
    polls = changes = 0;
}

static void publish_pad_schedule(const rmgk::input::ReportScheduleFit& fit, int control)
{
    std::lock_guard<std::mutex> lock(l_PadScheduleMutex);
    l_PadSchedule = fit.Schedule();
    l_PadScheduleControl = control;
}

static void pad_sample_thread(void)
{
    using namespace std::chrono;
    std::array<unsigned int, 21> gaps{};
    unsigned int polls = 0, changes = 0;
    steady_clock::time_point lastChange;
    std::uint64_t lastRaw = 0, ticket = 0;
    std::uint32_t lastPad = 0, published = 0;
    bool pollJoysticks = true;
    rmgk::input::ReportScheduleFit fit;
    int fitControl = -1;
    // The last look at the measured control, 0 when there's none to compare with.
    std::int64_t lastLookUs = 0;
    std::uint64_t dither = 0x9E3779B97F4A7C15ull;
    auto next = steady_clock::now();
    const auto armed = [] { return l_PadSampleStop || l_PadSampleRequest.Publish != nullptr || l_PadScheduleRequest.Control >= 0; };

    std::unique_lock<std::mutex> lock(l_PadSampleMutex);
    while (!l_PadSampleStop)
    {
        const auto now = steady_clock::now();
        if (l_PadSampleRequest.Publish != nullptr && now >= l_PadSampleRequest.Expires)
        {
            l_PadSampleRequest = {};
        }
        if (l_PadScheduleRequest.Control >= 0 && now >= l_PadScheduleRequest.Expires)
        {
            l_PadScheduleRequest = {};
        }
        if (l_PadSampleRequest.Publish == nullptr && l_PadScheduleRequest.Control < 0)
        {
            // A second without a request ends the armed session (the match).
            if (!l_PadSampleWake.wait_for(lock, seconds(1), armed))
            {
                lock.unlock();
                log_pad_samples(gaps, polls, changes, fit);
                lock.lock();
                l_PadSampleWake.wait(lock, armed);
            }
            next = steady_clock::now();
            lastLookUs = 0;
            continue;
        }
        const PadSampleRequest request = l_PadSampleRequest;
        // Hints and the schedule both follow the local player's controller.
        const int measured = l_PadScheduleRequest.Control >= 0 ? l_PadScheduleRequest.Control : request.Control;
        lock.unlock();

        if (measured != fitControl)
        {
            fit.Reset();
            fitControl = measured;
            lastLookUs = 0;
            publish_pad_schedule(fit, measured);
            // Nothing about the new controller yet; a reader that saw the old
            // one re-checks the controller and gets -1.
            l_PadSeenControl.store(-1);
            l_PadSeenLookUs.store(0);
            l_PadSeenChangeUs.store(0);
            l_PadSeenControl.store(measured);
        }

        // Keyboard state needs no refresh: the key exports update it at once.
        const auto look = steady_clock::now();
        if (pollJoysticks)
        {
            SDL_UpdateJoysticks();
        }

        BUTTONS keys, hintKeys;
        std::uint64_t raw = 0;
        bool sampled = false, measuredJoystick = false;
        {
            // Skip a sample rather than make the game's GetKeys wait.
            std::unique_lock<std::recursive_mutex> input(l_InputMutex, std::try_to_lock);
            if (input)
            {
                SDL_Joystick* joystick = l_InputProfiles[measured].SDLJoystick;
                const bool hintJoystick = request.Publish != nullptr && l_InputProfiles[request.Control].SDLJoystick != nullptr;
                pollJoysticks = !l_IsConfigGuiOpen && (joystick != nullptr || hintJoystick);
                if (!l_IsConfigGuiOpen)
                {
                    read_keys(measured, &keys, false);
                    raw = joystick != nullptr ? raw_pad_state(joystick) : 0;
                    measuredJoystick = joystick != nullptr;
                    hintKeys = keys;
                    if (request.Publish != nullptr && request.Control != measured)
                    {
                        read_keys(request.Control, &hintKeys, false);
                    }
                    sampled = true;
                }
            }
        }

        if (sampled)
        {
            // Same byte order as rollback_sample_input_value, including signed axes.
            const auto bytes_of = [](const BUTTONS& buttons) {
                const auto* bytes = reinterpret_cast<const unsigned char*>(&buttons.Value);
                return (std::uint32_t(bytes[0]) << 24) | (std::uint32_t(bytes[1]) << 16)
                    | (std::uint32_t(bytes[2]) << 8) | bytes[3];
            };
            const std::uint32_t pad = bytes_of(keys);
            // Each ticket compares against its own official sample: publish
            // its first sample, then only changes.
            if (request.Publish != nullptr)
            {
                const std::uint32_t hintPad = bytes_of(hintKeys);
                if (request.Ticket != ticket || hintPad != published)
                {
                    ticket = request.Ticket;
                    published = hintPad;
                    request.Publish(request.Ticket, hintPad);
                }
            }

            // The new state arrived after the previous look and by this one.
            const std::int64_t lookUs = duration_cast<microseconds>(look.time_since_epoch()).count();
            const auto now = steady_clock::now();
            if (polls++ > 0 && (raw != lastRaw || pad != lastPad))
            {
                if (changes++ > 0)
                {
                    ++gaps[std::min<std::size_t>(duration_cast<milliseconds>(now - lastChange).count(), gaps.size() - 1)];
                }
                lastChange = now;
                if (lastLookUs != 0)
                {
                    fit.Observe(lastLookUs, lookUs);
                    publish_pad_schedule(fit, measured);
                }
            }
            if (measuredJoystick)
            {
                // Without a look before this one, when a new state arrived is unknown.
                if (lastLookUs != 0)
                {
                    stamp_pad_state(raw, (lastLookUs + lookUs) / 2);
                }
                else if (l_PadSeenRaw.exchange(raw) != raw)
                {
                    l_PadSeenChangeUs.store(0);
                }
                l_PadSeenLookUs.store(lookUs);
            }
            lastRaw = raw;
            lastPad = pad;
            lastLookUs = lookUs;
        }

        // A deadline keeps the average period at 1 ms. Windows' sleep_for can
        // take a whole timer tick; this waits on a high-resolution timer. The
        // dither moves each look within its millisecond, so the looks don't
        // stay in one phase with the pad's reports and the fit can see where
        // between two looks a state really arrived.
        next += milliseconds(1);
        dither = dither * 6364136223846793005ull + 1442695040888963407ull;
        const auto target = next + microseconds(static_cast<int>((dither >> 33) % 601) - 300);
        const auto before = steady_clock::now();
        if (next < before)
        {
            next = before;
        }
        if (target > before)
        {
            rmgk::timing::PreciseWaitFor(duration_cast<microseconds>(target - before), microseconds(0));
        }
        lock.lock();
    }
    lock.unlock();
    log_pad_samples(gaps, polls, changes, fit);
}

static void stop_pad_sample_thread(void)
{
    std::thread thread;
    {
        std::lock_guard<std::mutex> lock(l_PadSampleMutex);
        l_PadSampleStop = true;
        l_PadSampleRequest = {};
        l_PadScheduleRequest = {};
        thread = std::move(l_PadSampleThread);
    }
    l_PadSampleWake.notify_one();
    if (thread.joinable())
    {
        thread.join();
    }

    {
        std::lock_guard<std::mutex> lock(l_PadScheduleMutex);
        l_PadSchedule = {};
        l_PadScheduleControl = -1;
    }
    l_PadSeenControl.store(-1);
    l_PadSeenLookUs.store(0);
    l_PadSeenChangeUs.store(0);
    std::lock_guard<std::mutex> lock(l_PadSampleMutex);
    l_PadSampleStop = false;
}

// Starts the thread if needed. Caller holds l_PadSampleMutex.
static bool start_pad_sample_thread(void)
{
    if (l_PadSampleThread.joinable())
    {
        return true;
    }
    try
    {
        l_PadSampleThread = std::thread(pad_sample_thread);
        return true;
    }
    catch (const std::system_error&)
    {
        return false; // hints and the schedule are optional
    }
}

// Rollback netplay arms this with each official input sample, from the
// emulation thread. Same contract as the GameCube adapter plugin: samples of
// the controller go to publish with the ticket for the next 16 ms.
extern "C" EXPORT void CALL InputArmPadSamples(int control, std::uint64_t ticket, InputPadSample publish)
{
    std::lock_guard<std::mutex> lock(l_PadSampleMutex);
    l_PadSampleRequest = {};
    if (l_PadSampleStop || control < 0 || control >= NUM_CONTROLLERS || publish == nullptr ||
        !start_pad_sample_thread())
    {
        return;
    }

    l_PadSampleRequest = {control, ticket, publish, std::chrono::steady_clock::now() + std::chrono::milliseconds(16)};
    l_PadSampleWake.notify_one();
}

// Rollback netplay asks this once per real frame, from the emulation thread,
// just before its controller read: the pad's measured report interval, how
// long until its next state is due (negative when it's due but may still be
// on its way), and how long after that it has usually arrived. Returns 1 when
// the schedule is steady enough to wait for that state, otherwise 0, and
// netplay then reads at once. Asking keeps the thread timing the pad.
extern "C" EXPORT int CALL InputGetPadSchedule(int control, int* intervalUs, int* dueInUs, int* marginUs)
{
    using namespace std::chrono;
    if (intervalUs == nullptr || dueInUs == nullptr || marginUs == nullptr)
    {
        return 0;
    }
    *intervalUs = *dueInUs = *marginUs = 0;
    if (control < 0 || control >= NUM_CONTROLLERS)
    {
        return 0;
    }
    {
        // A keyboard has no schedule: the key exports update it at once.
        std::lock_guard<std::recursive_mutex> input(l_InputMutex);
        const InputProfile& profile = l_InputProfiles[control];
        if (l_IsConfigGuiOpen || !profile.PluggedIn || profile.SDLJoystick == nullptr)
        {
            return 0;
        }
    }

    const auto now = steady_clock::now();
    rmgk::input::ReportSchedule schedule;
    {
        std::lock_guard<std::mutex> lock(l_PadScheduleMutex);
        if (l_PadScheduleControl == control)
        {
            schedule = l_PadSchedule;
        }
    }
    // A pad that reports about as often as it's looked at gains nothing from
    // a wait. Once it's known to, stop timing it (button hints may still keep
    // the thread running).
    if (schedule.fastIntervalUs == 0)
    {
        std::lock_guard<std::mutex> lock(l_PadSampleMutex);
        if (l_PadSampleStop || !start_pad_sample_thread())
        {
            return 0;
        }
        l_PadScheduleRequest = {control, now + seconds(1)};
        l_PadSampleWake.notify_one();
    }

    const std::int64_t nowUs = duration_cast<microseconds>(now.time_since_epoch()).count();
    const auto next = schedule.Predict(nowUs);
    *intervalUs = next.intervalUs;
    if (!schedule.locked)
    {
        return 0;
    }
    *dueInUs = static_cast<int>(std::clamp<std::int64_t>(next.dueUs - nowUs, -1'000'000, 1'000'000));
    *marginUs = next.marginUs;
    return next.trusted ? 1 : 0;
}

// For rollback netplay's pad_wait log, from the emulation thread: how long ago,
// in microseconds, the sample thread saw the controller's state change (from
// the middle of the look gap it changed in). -1 when it can't tell: the thread
// isn't timing this controller's joystick right now (keyboard, no joystick,
// another controller, thread idle) or hasn't seen a change yet. Reads atomics
// only, so it never waits on the thread.
extern "C" EXPORT int CALL InputGetPadStateAgeUs(int control)
{
    using namespace std::chrono;
    if (control < 0 || l_PadSeenControl.load() != control)
    {
        return -1;
    }
    const std::int64_t lookUs = l_PadSeenLookUs.load();
    const std::int64_t changeUs = l_PadSeenChangeUs.load();
    // The thread switched controllers meanwhile: the times may be the other one's.
    if (l_PadSeenControl.load() != control || lookUs == 0 || changeUs == 0)
    {
        return -1;
    }
    const std::int64_t nowUs = duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
    // While it times this controller, the thread looks about every millisecond.
    if (nowUs - lookUs > 50'000)
    {
        return -1;
    }
    return static_cast<int>(std::clamp<std::int64_t>(nowUs - changeUs, 0, 1'000'000'000));
}

// RMG-Input-Mixed: the controllers this plugin plays, called before
// InitiateControllers. Bit 0 is controller 1.
extern "C" EXPORT void CALL RMGKInputSetOwnedControllers(int mask)
{
    std::lock_guard<std::recursive_mutex> lock(l_InputMutex);
    l_OwnedControllers = mask & 0xf;
}

EXPORT void CALL InitiateControllers(CONTROL_INFO ControlInfo)
{
    std::lock_guard<std::recursive_mutex> lock(l_InputMutex);
    for (int i = 0; i < SDL_SCANCODE_COUNT; i++)
    {
        l_KeyboardState[i] = 0;
    }

    l_ControlInfo    = ControlInfo;
    l_HasControlInfo = true;

    // load settings
    load_settings();
    // apply profiles
    apply_controller_profiles();
    // apply gameboy settings
    apply_gameboy_settings();
    // open controllers
    open_controllers();
}

EXPORT void CALL ReadController(int Control, unsigned char *Command)
{
}

// RMG-K: the rumble pak of an online match, which the core emulates on every
// PC alike (RMG-Core's NetplayControllers.hpp), turns this controller's
// motor on or off, if its profile's pak is a Rumble Pak: a seat a player
// takes late keeps its last player's pak. Off always goes.
extern "C" EXPORT int CALL RMGKInputSetRumble(int Control, int on)
{
    std::lock_guard<std::recursive_mutex> lock(l_InputMutex);
    if (Control < 0 || Control >= NUM_CONTROLLERS || l_IsConfigGuiOpen)
    {
        return 0;
    }

    InputProfile* profile = &l_InputProfiles[Control];
    if (on != 0 && profile->ControllerPak == N64ControllerPak::RumblePak)
    {
        controller_rumble_start(profile);
    }
    else
    {
        controller_rumble_stop(profile);
    }
    return 1;
}

EXPORT int CALL RomOpen(void)
{
    l_HotkeysThread->SetState(HotkeysThreadState::RomOpened);
    return 1;
}

EXPORT void CALL RomClosed(void)
{
    stop_pad_sample_thread();

    std::lock_guard<std::recursive_mutex> lock(l_InputMutex);
    l_HotkeysThread->SetState(HotkeysThreadState::RomClosed);
    l_HasControlInfo = false;
    close_controllers();
}

EXPORT void CALL SDL_KeyDown(int keymod, int keysym)
{
    std::lock_guard<std::recursive_mutex> lock(l_InputMutex);
    if (l_IsConfigGuiOpen) return;
    l_KeyboardState[keysym] = true;
}

EXPORT void CALL SDL_KeyUp(int keymod, int keysym)
{
    std::lock_guard<std::recursive_mutex> lock(l_InputMutex);
    l_KeyboardState[keysym] = false;
}
