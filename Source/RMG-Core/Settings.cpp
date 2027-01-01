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
#include "Settings.hpp"

#include "Directories.hpp"
#include "Library.hpp"
#include "Version.hpp"
#include "String.hpp"
#include "Error.hpp"
#include "Core.hpp"

#include "m64p/Api.hpp"
#include "m64p/api/m64p_types.h"

#include <algorithm>
#include <cctype>
#include <mutex>
#include <sstream>
#include <variant>

//
// Local Defines
//

#define STR_SIZE 4096

//
// Local Structures
//

struct l_Setting
{
    std::string Section;
    std::string Key;
    std::variant<std::monostate, int, bool, float, std::string> DefaultValue = std::monostate();
    std::string Description = "";
    bool ForceUseSetOnce    = false;
    bool ForceUseSetAlways  = false;
};

//
// Local Variables
//

// The UI and emulation threads both use the settings. A setting is read or
// changed in several calls to the core, and another thread must not delete or
// revert its section between them. Recursive, as these functions use each other.
static std::recursive_mutex l_configMutex;

//
// Local Functions
//

#define SETTING_SECTION_GUI             "Rosalie's Mupen GUI"
#define SETTING_SECTION_NETPLAY         SETTING_SECTION_GUI  " Netplay"
#define SETTING_SECTION_CORE            SETTING_SECTION_GUI  " Core"
#define SETTING_SECTION_OVERLAY         SETTING_SECTION_CORE " Overlay"
#define SETTING_SECTION_KEYBIND         SETTING_SECTION_GUI  " KeyBindings"
#define SETTING_SECTION_ROMBROWSER      SETTING_SECTION_GUI  " RomBrowser"
#define SETTING_SECTION_SETTINGS        SETTING_SECTION_CORE " Settings"
#define SETTING_SECTION_64DD            SETTING_SECTION_CORE " 64DD"
#define SETTING_SECTION_PIF             SETTING_SECTION_CORE " PIF"
#define SETTING_SECTION_GB              SETTING_SECTION_CORE " Gameboy"
#define SETTING_SECTION_M64P            "Core"
#define SETTING_SECTION_AUDIO           SETTING_SECTION_GUI  " - Audio Plugin"
#define SETTING_SECTION_INPUT           SETTING_SECTION_GUI  " - Input Plugin"
#define SETTING_SECTION_GCA             SETTING_SECTION_GUI  " - GameCube Adapter Input Plugin"
#define SETTING_SECTION_KAILLERA        SETTING_SECTION_GUI  " Kaillera"
#define SETTING_SECTION_ROLLBACK        SETTING_SECTION_GUI  " Rollback"
#define SETTING_SECTION_REPLAY          SETTING_SECTION_GUI  " Replay"
#define SETTING_SECTION_RAPHNET_INPUT   "Input-RaphnetRaw"
#define SETTING_SECTION_RSP             "Rsp-HLE"

// retrieves l_Setting from settingId
static l_Setting get_setting(SettingsID settingId)
{
    l_Setting setting;

    switch (settingId)
    {
    default:
        setting = {"", "", "", "", false};
        break;

    case SettingsID::GUI_HideCursorInEmulation:
        setting = {SETTING_SECTION_GUI, "HideCursorInEmulation", false};
        break;
    case SettingsID::GUI_HideCursorInFullscreenEmulation:
        setting = {SETTING_SECTION_GUI, "HideCursorInFullscreenEmulation", true};
        break;
    case SettingsID::GUI_StatusbarMessageDuration:
        setting = {SETTING_SECTION_GUI, "StatusbarMessageDuration", 3};
        break;
    case SettingsID::GUI_PauseEmulationOnFocusLoss:
        setting = {SETTING_SECTION_GUI, "PauseEmulationOnFocusLoss", true};
        break;
    case SettingsID::GUI_ResumeEmulationOnFocus:
        setting = {SETTING_SECTION_GUI, "ResumeEmulationOnFocus", true};
        break;
    case SettingsID::GUI_AutomaticFullscreen:
        setting = {SETTING_SECTION_GUI, "AutomaticFullscreen", false};
        break;
    case SettingsID::GUI_ExclusiveFullscreen:
        setting = {SETTING_SECTION_GUI, "ExclusiveFullscreen", false};
        break;
    case SettingsID::GUI_ExclusiveFullscreenMonitor:
        setting = {SETTING_SECTION_GUI, "ExclusiveFullscreenMonitor", std::string("")};
        break;
    case SettingsID::GUI_ExclusiveFullscreenResolution:
        setting = {SETTING_SECTION_GUI, "ExclusiveFullscreenResolution", std::string("")};
        break;
    case SettingsID::GUI_ExclusiveFullscreenRefreshRate:
        setting = {SETTING_SECTION_GUI, "ExclusiveFullscreenRefreshRate", 0};
        break;
    case SettingsID::GUI_LowLatencyDisplay:
        setting = {SETTING_SECTION_GUI, "LowLatencyDisplay", true};
        break;
    case SettingsID::GUI_BypassCompositor:
        setting = {SETTING_SECTION_GUI, "BypassCompositor", false};
        break;
    case SettingsID::GUI_ConfirmDragDrop:
        setting = {SETTING_SECTION_GUI, "ConfirmDragDrop", true};
        break;
    case SettingsID::GUI_OpenGLES:
        setting = {SETTING_SECTION_GUI, "OpenGLES", 
#if defined(__arm__) || defined(__aarch64__)
                    true
#else
                    false
#endif
                  };
        break;
    case SettingsID::GUI_ShowVerboseLogMessages:
        setting = {SETTING_SECTION_GUI, "ShowVerboseLogMessages", false};
        break;
    case SettingsID::GUI_OnScreenDisplayEnabled:
        setting = {SETTING_SECTION_GUI, "OnScreenDisplayEnabled", true};
        break;
    case SettingsID::GUI_OnScreenDisplayLocation:
        setting = {SETTING_SECTION_GUI, "OnScreenDisplayLocation", 0};
        break;
    case SettingsID::GUI_OnScreenDisplayPaddingX:
        setting = {SETTING_SECTION_GUI, "OnScreenDisplayPaddingX", 20};
        break;
    case SettingsID::GUI_OnScreenDisplayPaddingY:
        setting = {SETTING_SECTION_GUI, "OnScreenDisplayPaddingY", 20};
        break;
    case SettingsID::GUI_OnScreenDisplayBackgroundColor:
        setting = {SETTING_SECTION_GUI, "OnScreenDisplayBackgroundColor", std::string("0;0;0;180")};
        break;
    case SettingsID::GUI_OnScreenDisplayTextColor:
        setting = {SETTING_SECTION_GUI, "OnScreenDisplayTextColor", std::string("255;255;255;255")};
        break;
    case SettingsID::GUI_OnScreenDisplayDuration:
        setting = {SETTING_SECTION_GUI, "OnScreenDisplayDuration", 7};
        break;
    case SettingsID::GUI_OnScreenDisplayScale:
        setting = {SETTING_SECTION_GUI, "OnScreenDisplayScale", 1.25f};
        break;
    case SettingsID::GUI_OnScreenDisplayMaxMessages:
        setting = {SETTING_SECTION_GUI, "OnScreenDisplayMaxMessages", 5};
        break;
    case SettingsID::GUI_OnScreenDisplayChatEnabled:
        setting = {SETTING_SECTION_GUI, "OnScreenDisplayChatEnabled", true};
        break;
    case SettingsID::GUI_OnScreenDisplayKailleraPortLabels:
        setting = {SETTING_SECTION_GUI, "OnScreenDisplayKailleraPortLabels", false};
        break;
    case SettingsID::GUI_OnScreenDisplayLiveReplayStatus:
        setting = {SETTING_SECTION_GUI, "OnScreenDisplayLiveReplayStatus", false};
        break;
    case SettingsID::GUI_OnScreenDisplayAlignToPicture:
        // off: aligned, the default bottom-left chat would sit on the game's
        // own HUD (Smash's damage readouts) rather than in the black bar
        setting = {SETTING_SECTION_GUI, "OnScreenDisplayAlignToPicture", false};
        break;
    case SettingsID::GUI_OnScreenDisplayFont:
        // the font for the overlay's messages and chat; empty is the bundled font.ttf
        setting = {SETTING_SECTION_GUI, "OnScreenDisplayFont", std::string("")};
        break;
    case SettingsID::GUI_OnScreenDisplayLabelFont:
        // the font for the overlay's labels; empty is the UI's heading font
        setting = {SETTING_SECTION_GUI, "OnScreenDisplayLabelFont", std::string("")};
        break;
    case SettingsID::GUI_AutoStartNetplayOnStartup:
        setting = {SETTING_SECTION_GUI, "AutoStartNetplayOnStartup", false};
        break;
    case SettingsID::GUI_Toolbar:
        setting = {SETTING_SECTION_GUI, "Toolbar", true};
        break;
    case SettingsID::GUI_ToolbarArea:
        setting = {SETTING_SECTION_GUI, "ToolbarArea", 0};
        break;
    case SettingsID::GUI_StatusBar:
        setting = {SETTING_SECTION_GUI, "StatusBar", true};
        break;
    case SettingsID::GUI_Theme:
        // the appearance: System, Dark or Light (older names are migrated
        // by the application's theme code, which can read the lobby's choice)
        setting = {SETTING_SECTION_GUI, "Theme", std::string("System")};
        break;
    case SettingsID::GUI_IconTheme:
        setting = {SETTING_SECTION_GUI, "IconTheme", std::string("Automatic")};
        break;
    case SettingsID::GUI_Language:
        setting = {SETTING_SECTION_GUI, "Language", std::string("system")};
        break;
    case SettingsID::GUI_CheckForUpdates:
        setting = {SETTING_SECTION_GUI, "CheckForUpdates", true};
        break;
    case SettingsID::GUI_LastUpdateCheck:
        setting = {SETTING_SECTION_GUI, "LastUpdateCheck", std::string("")};
        break;
    case SettingsID::GUI_ConfirmExitWhileInGame:
        setting = {SETTING_SECTION_GUI, "ConfirmExitWhileInGame", true};
        break;
    case SettingsID::GUI_PreferredInputPlugin:
        setting = {SETTING_SECTION_GUI, "PreferredInputPlugin", -1, "Last manual controller choice: -1 unset, 0 USB/keyboard, 1 raphnet, 2 GameCube"};
        break;
    case SettingsID::GUI_Version:
        setting = {SETTING_SECTION_GUI, "Version", CoreGetVersion()};
        break;

    case SettingsID::Netplay_Nickname:
        setting = {SETTING_SECTION_NETPLAY, "Nickname", std::string("NetplayUser")};
        break;
    case SettingsID::Netplay_ServerJsonUrl:
        setting = {SETTING_SECTION_NETPLAY, "ServerJsonUrl", std::string("")};
        break;
    case SettingsID::Netplay_DispatcherUrl:
        setting = {SETTING_SECTION_NETPLAY, "DispatcherUrl", std::string("https://dispatch.gopher64.com")};
        break;
    case SettingsID::Netplay_SelectedServer:
        setting = {SETTING_SECTION_NETPLAY, "SelectedServer", std::string("")};
        break;
    case SettingsID::Netplay_SmashCameraSmoothing:
        // This PC's drawing only: never sent to other players, never part of
        // a match, its replay or its states (CoreApplyCameraSmoothSetting).
        setting = {SETTING_SECTION_NETPLAY, "SmashCameraSmoothing", true};
        break;
    case SettingsID::Netplay_UseInputSuggestions:
        // Received button hints (LobbyButtonHints) feed this PC's predictions;
        // its own hints are always sent. Read when a match starts.
        setting = {SETTING_SECTION_NETPLAY, "UseInputSuggestions", true};
        break;

    case SettingsID::Kaillera_ActiveMode:
        setting = {SETTING_SECTION_KAILLERA, "ActiveMode", 0}; // 0=P2P, 1=Server, 2=Playback
        break;
    case SettingsID::Kaillera_Username:
        setting = {SETTING_SECTION_KAILLERA, "Username", std::string("Player")};
        break;
    case SettingsID::Kaillera_Port:
        setting = {SETTING_SECTION_KAILLERA, "Port", 27886};
        break;
    case SettingsID::Kaillera_FrameDelay:
        setting = {SETTING_SECTION_KAILLERA, "FrameDelay", 0}; // 0=server decides
        break;
    case SettingsID::Kaillera_ConnectionSetting:
        setting = {SETTING_SECTION_KAILLERA, "ConnectionSetting", 1}; // 1=LAN, 2=Good, 3=Average, 4=Low, 6=Bad
        break;
    case SettingsID::Kaillera_RecordingEnabled:
        setting = {SETTING_SECTION_KAILLERA, "RecordingEnabled", true};
        break;
    case SettingsID::Kaillera_RecordsDirectory:
        setting = {SETTING_SECTION_KAILLERA, "RecordsDirectory", std::string("records")};
        break;
    case SettingsID::Kaillera_RecordingCapEnabled:
        setting = {SETTING_SECTION_KAILLERA, "RecordingCapEnabled", true};
        break;
    case SettingsID::Kaillera_RecordingCapMB:
        setting = {SETTING_SECTION_KAILLERA, "RecordingCapMB", 512};
        break;
    case SettingsID::Kaillera_SpoofPing:
        setting = {SETTING_SECTION_KAILLERA, "SpoofPing", 0}; // 0=disabled, >0=spoof ping in ms
        break;
    case SettingsID::Kaillera_30fpsMode:
        setting = {SETTING_SECTION_KAILLERA, "30fpsMode", false};
        break;
    case SettingsID::Kaillera_MaxPlayers:
        setting = {SETTING_SECTION_KAILLERA, "MaxPlayers", 4};
        break;
    case SettingsID::Kaillera_MaxPing:
        setting = {SETTING_SECTION_KAILLERA, "MaxPing", 999};
        break;
    case SettingsID::Kaillera_FlashOnJoin:
        setting = {SETTING_SECTION_KAILLERA, "FlashOnJoin", true};
        break;
    case SettingsID::Kaillera_BeepOnJoin:
        setting = {SETTING_SECTION_KAILLERA, "BeepOnJoin", true};
        break;
    case SettingsID::Kaillera_JoinMessageHost:
        setting = {SETTING_SECTION_KAILLERA, "JoinMessageHost", std::string("")};
        break;
    case SettingsID::Kaillera_JoinMessageJoin:
        setting = {SETTING_SECTION_KAILLERA, "JoinMessageJoin", std::string("")};
        break;
    case SettingsID::Kaillera_P2PStaticCode:
        setting = {SETTING_SECTION_KAILLERA, "P2PStaticCode", std::string("")};
        break;
    case SettingsID::Kaillera_P2PStaticCodeOwnerToken:
        setting = {SETTING_SECTION_KAILLERA, "P2PStaticCodeOwnerToken", std::string("")};
        break;
    case SettingsID::Kaillera_ServerListNames:
        setting = {SETTING_SECTION_KAILLERA, "ServerListNames", std::string("")};
        break;
    case SettingsID::Kaillera_ServerListHosts:
        setting = {SETTING_SECTION_KAILLERA, "ServerListHosts", std::string("")};
        break;
    case SettingsID::Kaillera_ServerListCountries:
        setting = {SETTING_SECTION_KAILLERA, "ServerListCountries", std::string("")};
        break;
    case SettingsID::Kaillera_ServerListPings:
        setting = {SETTING_SECTION_KAILLERA, "ServerListPings", std::string("")};
        break;
    case SettingsID::Kaillera_ServerListPingValues:
        setting = {SETTING_SECTION_KAILLERA, "ServerListPingValues", std::string("")};
        break;
    case SettingsID::Kaillera_LiveServerCacheNames:
        setting = {SETTING_SECTION_KAILLERA, "LiveServerCacheNames", std::string("")};
        break;
    case SettingsID::Kaillera_LiveServerCacheHosts:
        setting = {SETTING_SECTION_KAILLERA, "LiveServerCacheHosts", std::string("")};
        break;
    case SettingsID::Kaillera_LiveServerCacheCountries:
        setting = {SETTING_SECTION_KAILLERA, "LiveServerCacheCountries", std::string("")};
        break;
    case SettingsID::Kaillera_LiveServerCachePings:
        setting = {SETTING_SECTION_KAILLERA, "LiveServerCachePings", std::string("")};
        break;
    case SettingsID::Kaillera_LiveServerCachePingValues:
        setting = {SETTING_SECTION_KAILLERA, "LiveServerCachePingValues", std::string("")};
        break;
    case SettingsID::Kaillera_BrowserGeometry:
        setting = {SETTING_SECTION_KAILLERA, "BrowserGeometry", std::string("")};
        break;
    case SettingsID::Kaillera_BrowserTopSplitter:
        setting = {SETTING_SECTION_KAILLERA, "BrowserTopSplitter", std::string("")};
        break;
    case SettingsID::Kaillera_BrowserBottomSplitter:
        setting = {SETTING_SECTION_KAILLERA, "BrowserBottomSplitter", std::string("")};
        break;
    case SettingsID::Kaillera_NetplayGeometry:
        setting = {SETTING_SECTION_KAILLERA, "NetplayGeometry", std::string("")};
        break;
    case SettingsID::Kaillera_ServerColumnWidths:
        setting = {SETTING_SECTION_KAILLERA, "ServerColumnWidths", std::string("")};
        break;
    case SettingsID::Kaillera_UserColumnWidths:
        setting = {SETTING_SECTION_KAILLERA, "UserColumnWidths", std::string("")};
        break;
    case SettingsID::Kaillera_GameColumnWidths:
        setting = {SETTING_SECTION_KAILLERA, "GameColumnWidths", std::string("")};
        break;
    case SettingsID::Kaillera_PlayerColumnWidths:
        setting = {SETTING_SECTION_KAILLERA, "PlayerColumnWidths", std::string("")};
        break;
    case SettingsID::Kaillera_P2PLastGame:
        setting = {SETTING_SECTION_KAILLERA, "P2PLastGame", std::string("")};
        break;
    case SettingsID::Kaillera_P2PShowOnPublicList:
        setting = {SETTING_SECTION_KAILLERA, "P2PShowOnPublicList", true};
        break;
    case SettingsID::Kaillera_FfmpegPath:
        setting = {SETTING_SECTION_KAILLERA, "FfmpegPath", std::string("")};
        break;
    case SettingsID::Kaillera_ExportLabelPorts:
        setting = {SETTING_SECTION_KAILLERA, "ExportLabelPorts", true};
        break;
    case SettingsID::Kaillera_ExportShowChat:
        setting = {SETTING_SECTION_KAILLERA, "ExportShowChat", false};
        break;

    case SettingsID::Rollback_VerboseStats:
        setting = {SETTING_SECTION_ROLLBACK, "VerboseStats", false};
        break;
    case SettingsID::Rollback_EnableLocalTesting:
        setting = {SETTING_SECTION_ROLLBACK, "EnableLocalTesting", false};
        break;
    case SettingsID::Rollback_VerbosePifInputLogging:
        setting = {SETTING_SECTION_ROLLBACK, "VerbosePifInputLogging", false};
        break;
    case SettingsID::Rollback_VerboseGlideInputLogging:
        setting = {SETTING_SECTION_ROLLBACK, "VerboseGlideInputLogging", false};
        break;
    case SettingsID::Rollback_StallDiagnostics:
        setting = {SETTING_SECTION_ROLLBACK, "StallDiagnostics", false};
        break;
    case SettingsID::Rollback_MatchReports:
        setting = {SETTING_SECTION_ROLLBACK, "MatchReports", false};
        break;
    case SettingsID::Rollback_EmulationDiagnostics:
        setting = {SETTING_SECTION_ROLLBACK, "EmulationDiagnostics", false};
        break;
    case SettingsID::Rollback_PingDiagnostics:
        setting = {SETTING_SECTION_ROLLBACK, "PingDiagnostics", false};
        break;
    case SettingsID::Rollback_HideLocation:
        setting = {SETTING_SECTION_ROLLBACK, "HideLocation", false};
        break;
    case SettingsID::Rollback_RememberInputDelay:
        setting = {SETTING_SECTION_ROLLBACK, "RememberInputDelay", false};
        break;
    case SettingsID::Rollback_PacingTrace:
        setting = {SETTING_SECTION_ROLLBACK, "PacingTrace", false};
        break;
    case SettingsID::Rollback_PacingMode:
        // 0 = symmetric/aggressive, 1 = asymmetric/Slippi-style ("Smooth").
        // The engine hardwires Smooth and ignores this setting; it only feeds
        // the lobby's host-authoritative room-settings plumbing.
        setting = {SETTING_SECTION_ROLLBACK, "PacingMode", 1};
        break;

    case SettingsID::Core_GFX_Plugin:
        setting = {SETTING_SECTION_CORE, "GFX_Plugin", 
#ifdef _WIN32
                    std::string("mupen64plus-video-GLideN64.dll"),
#else
                    std::string("mupen64plus-video-GLideN64.so"),
#endif // _WIN32
                  };
        break;
    case SettingsID::Core_AUDIO_Plugin:
        setting = {SETTING_SECTION_CORE, "AUDIO_Plugin", 
#ifdef _WIN32
                    std::string("RMG-Audio.dll"),
#else
                    std::string("RMG-Audio.so"),
#endif // _WIN32
                  };
        break;
    case SettingsID::Core_INPUT_Plugin:
        setting = {SETTING_SECTION_CORE, "INPUT_Plugin", 
#ifdef _WIN32
                    std::string("RMG-Input.dll"),
#else
                    std::string("RMG-Input.so"),
#endif // _WIN32
                  };
        break;
    case SettingsID::Core_RSP_Plugin:
        setting = {SETTING_SECTION_CORE, "RSP_Plugin", 
#ifdef _WIN32
                    std::string("mupen64plus-rsp-hle.dll"),
#else
                    std::string("mupen64plus-rsp-hle.so"),
#endif // _WIN32
                  };
        break;

    case SettingsID::RaphnetInput_LastUsbWarning:
        setting = {SETTING_SECTION_RAPHNET_INPUT, "LastUsbWarning", std::string("0"), "USB latency warning time; nonzero means the one-time popup has been shown"};
        break;
    case SettingsID::RaphnetInput_StartupNoticeShown:
        setting = {SETTING_SECTION_RAPHNET_INPUT, "StartupNoticeShown", false, "Whether the one-time slow USB status-bar notice has been shown"};
        break;
    case SettingsID::RaphnetInput_PollingMode:
        setting = {SETTING_SECTION_RAPHNET_INPUT, "PollingMode", 0, "0 = Automatic; 1 = Cached / No Pak; 2 = Direct / Pak support"};
        break;
    case SettingsID::Core_OverrideGameSpecificSettings:
        setting = {SETTING_SECTION_CORE, "OverrideGameSpecificSettings", false};
        break;
    case SettingsID::Core_GameFixes:
        // Game fixes (GameFixes.hpp) offline and in the lobby matches this PC
        // hosts. Matches and replays play with their own match's, whatever this is.
        setting = {SETTING_SECTION_CORE, "GameFixes", true};
        break;
    case SettingsID::Core_EnhancedFrameBuffer:
        // This PC's choice, read once at program start (CoreInit).
        setting = {SETTING_SECTION_CORE, "EnhancedFrameBuffer", true};
        break;

    case SettingsID::Core_RandomizeInterrupt:
        setting = {SETTING_SECTION_M64P, "RandomizeInterrupt", true};
        break;
    case SettingsID::Core_CPU_Emulator:
        setting = {SETTING_SECTION_M64P, "R4300Emulator", 2};
        break;
    case SettingsID::Core_DisableExtraMem:
        setting = {SETTING_SECTION_M64P, "DisableExtraMem", false};
        break;
    case SettingsID::Core_EnableDebugger:
        setting = {SETTING_SECTION_M64P, "EnableDebugger", false};
        break;
    case SettingsID::Core_CountPerOp:
        setting = {SETTING_SECTION_M64P, "CountPerOp", 0};
        break;
    case SettingsID::Core_CountPerOpDenomPot:
        setting = {SETTING_SECTION_M64P, "CountPerOpDenomPot", 0};
        break;
    case SettingsID::Core_SiDmaDuration:
        setting = {SETTING_SECTION_M64P, "SiDmaDuration", -1};
        break;
    case SettingsID::Core_SaveFileNameFormat:
        setting = {SETTING_SECTION_M64P, "SaveFilenameFormat", 1};
        break;
    case SettingsID::Core_GbCameraVideoCaptureBackend1:
        setting = {SETTING_SECTION_M64P, "GbCameraVideoCaptureBackend1", std::string("sdl3")};
        break;
    case SettingsID::Core_DisableSaveFileLoading:
        setting = {SETTING_SECTION_M64P, "DisableSaveFileLoading", false};
        break;

    case SettingsID::CoreOverlay_RandomizeInterrupt:
        setting = {SETTING_SECTION_OVERLAY, "RandomizeInterrupt", true};
        break;
    case SettingsID::CoreOverlay_CPU_Emulator:
        setting = {SETTING_SECTION_OVERLAY, "CPU_Emulator", 2};
        break;
    case SettingsID::CoreOverlay_DisableExtraMem:
        setting = {SETTING_SECTION_OVERLAY, "DisableExtraMem", false};
        break;
    case SettingsID::CoreOverlay_EnableDebugger:
        setting = {SETTING_SECTION_OVERLAY, "EnableDebugger", false};
        break;
    case SettingsID::CoreOverlay_CountPerOp:
        setting = {SETTING_SECTION_OVERLAY, "CountPerOp", 0};
        break;
    case SettingsID::CoreOverlay_CountPerOpDenomPot:
        setting = {SETTING_SECTION_OVERLAY, "CountPerOpDenomPot", 0};
        break;
    case SettingsID::CoreOverlay_SiDmaDuration:
        setting = {SETTING_SECTION_OVERLAY, "SiDmaDuration", -1};
        break;
    case SettingsID::CoreOverLay_SaveFileNameFormat:
        setting = {SETTING_SECTION_OVERLAY, "SaveFilenameFormat", 1};
        break;
    case SettingsID::CoreOverlay_GbCameraVideoCaptureBackend1:
        setting = {SETTING_SECTION_OVERLAY, "GbCameraVideoCaptureBackend1", std::string("sdl3")};
        break;

    case SettingsID::Core_ScreenshotPath:
        setting = {SETTING_SECTION_M64P, "ScreenshotPath", CoreGetDefaultScreenshotDirectory().string(), "", true};
        break;
    case SettingsID::Core_SaveStatePath:
        setting = {SETTING_SECTION_M64P, "SaveStatePath", CoreGetDefaultSaveStateDirectory().string(), "", true};
        break;
    case SettingsID::Core_SaveSRAMPath:
        setting = {SETTING_SECTION_M64P, "SaveSRAMPath", CoreGetDefaultSaveDirectory().string(), "", true};
        break;

    case SettingsID::Core_64DD_JapaneseIPL:
        setting = {SETTING_SECTION_64DD, "64DD_JapaneseIPL", std::string("")};
        break;
    case SettingsID::Core_64DD_AmericanIPL:
        setting = {SETTING_SECTION_64DD, "64DD_AmericanIPL", std::string("")};
        break;
    case SettingsID::Core_64DD_DevelopmentIPL:
        setting = {SETTING_SECTION_64DD, "64DD_DevelopmentIPL", std::string("")};
        break;
    case SettingsID::Core_64DD_SaveDiskFormat:
        setting = {SETTING_SECTION_M64P, "SaveDiskFormat", 1};
        break;

    case SettingsID::Core_PIF_Use:
        setting = {SETTING_SECTION_PIF, "PIF_Use", false};
        break;
    case SettingsID::Core_PIF_NTSC:
        setting = {SETTING_SECTION_PIF, "PIF_NTSC", std::string("")};
        break;
    case SettingsID::Core_PIF_PAL:
        setting = {SETTING_SECTION_PIF, "PIF_PAL", std::string("")};
        break;

    case SettingsID::Core_Gameboy_P1_Rom:
        setting = {SETTING_SECTION_GB, "Gameboy_P1_Rom", std::string("")};
        break;
    case SettingsID::Core_Gameboy_P1_Save:
        setting = {SETTING_SECTION_GB, "Gameboy_P1_Save", std::string("")};
        break;
    case SettingsID::Core_Gameboy_P2_Rom:
        setting = {SETTING_SECTION_GB, "Gameboy_P2_Rom", std::string("")};
        break;
    case SettingsID::Core_Gameboy_P2_Save:
        setting = {SETTING_SECTION_GB, "Gameboy_P2_Save", std::string("")};
        break;
    case SettingsID::Core_Gameboy_P3_Rom:
        setting = {SETTING_SECTION_GB, "Gameboy_P3_Rom", std::string("")};
        break;
    case SettingsID::Core_Gameboy_P3_Save:
        setting = {SETTING_SECTION_GB, "Gameboy_P3_Save", std::string("")};
        break;
    case SettingsID::Core_Gameboy_P4_Rom:
        setting = {SETTING_SECTION_GB, "Gameboy_P4_Rom", std::string("")};
        break;
    case SettingsID::Core_Gameboy_P4_Save:
        setting = {SETTING_SECTION_GB, "Gameboy_P4_Save", std::string("")};
        break;

    case SettingsID::Game_OverrideSettings:
        setting = {"", "OverrideSettings", false};
        break;
    case SettingsID::Game_DisableExtraMem:
        setting = {"", "DisableExtraMem", false};
        break;
    case SettingsID::Game_TransferPak:
        setting = {"", "TransferPak", false};
        break;
    case SettingsID::Game_SaveType:
        setting = {"", "SaveType", 0};
        break;
    case SettingsID::Game_CountPerOp:
        setting = {"", "CountPerOp", 2};
        break;
    case SettingsID::Game_SiDmaDuration:
        setting = {"", "SiDmaDuration", 2304};
        break;

    case SettingsID::Game_OverrideCoreSettings:
        setting = {"", "OverrideCoreSettings", false};
        break;
    case SettingsID::Game_CPU_Emulator:
        setting = {"", "CPU_Emulator", 2};
        break;
    case SettingsID::Game_CountPerOpDenomPot:
        setting = {"", "CountPerOpDenomPot", 0};
        break;
    case SettingsID::Game_RandomizeInterrupt:
        setting = {"", "RandomizeInterrupt", true};
        break;

    case SettingsID::Game_GFX_Plugin:
        setting = {"", "GFX_Plugin", std::string("")};
        break;
    case SettingsID::Game_AUDIO_Plugin:
        setting = {"", "AUDIO_Plugin", std::string("")};
        break;
    case SettingsID::Game_INPUT_Plugin:
        setting = {"", "INPUT_Plugin", std::string("")};
        break;
    case SettingsID::Game_RSP_Plugin:
        setting = {"", "RSP_Plugin", std::string("")};
        break;

    case SettingsID::KeyBinding_RemoveDuplicates:
        setting = {SETTING_SECTION_KEYBIND, "RemoveDuplicates", true};
        break;
    case SettingsID::KeyBinding_StartROM:
        setting = {SETTING_SECTION_KEYBIND, "StartROM", std::string("Ctrl+O")};
        break;
    case SettingsID::KeyBinding_StartCombo:
        setting = {SETTING_SECTION_KEYBIND, "StartCombo", std::string("Ctrl+Shift+O")};
        break;
    case SettingsID::KeyBinding_Shutdown:
        setting = {SETTING_SECTION_KEYBIND, "Shutdown", std::string("F12")};
        break;
    case SettingsID::KeyBinding_RefreshROMList:
        setting = {SETTING_SECTION_KEYBIND, "RefreshROMList", std::string("F5")};
        break;
    case SettingsID::KeyBinding_Exit:
        setting = {SETTING_SECTION_KEYBIND, "Exit", std::string("Alt+F4")};
        break;
    case SettingsID::KeyBinding_SoftReset:
        setting = {SETTING_SECTION_KEYBIND, "SoftReset", std::string("F1")};
        break;
    case SettingsID::KeyBinding_HardReset:
        setting = {SETTING_SECTION_KEYBIND, "HardReset", std::string("Shift+F1")};
        break;
    case SettingsID::KeyBinding_Resume:
        setting = {SETTING_SECTION_KEYBIND, "Resume", std::string("F2")};
        break;
    case SettingsID::KeyBinding_Screenshot:
        setting = {SETTING_SECTION_KEYBIND, "Screenshot", std::string("F3")};
        break;
    case SettingsID::KeyBinding_LimitFPS:
        setting = {SETTING_SECTION_KEYBIND, "LimitFPS", std::string("F4")};
        break;
    case SettingsID::KeyBinding_SpeedFactor25:
        setting = {SETTING_SECTION_KEYBIND, "SpeedFactor25", std::string("Alt+0")};
        break;
    case SettingsID::KeyBinding_SpeedFactor50:
        setting = {SETTING_SECTION_KEYBIND, "SpeedFactor50", std::string("Alt+1")};
        break;
    case SettingsID::KeyBinding_SpeedFactor75:
        setting = {SETTING_SECTION_KEYBIND, "SpeedFactor75", std::string("Alt+2")};
        break;
    case SettingsID::KeyBinding_SpeedFactor100:
        setting = {SETTING_SECTION_KEYBIND, "SpeedFactor100", std::string("Alt+3")};
        break;
    case SettingsID::KeyBinding_SpeedFactor125:
        setting = {SETTING_SECTION_KEYBIND, "SpeedFactor125", std::string("Alt+4")};
        break;
    case SettingsID::KeyBinding_SpeedFactor150:
        setting = {SETTING_SECTION_KEYBIND, "SpeedFactor150", std::string("Alt+5")};
        break;
    case SettingsID::KeyBinding_SpeedFactor175:
        setting = {SETTING_SECTION_KEYBIND, "SpeedFactor175", std::string("Alt+6")};
        break;
    case SettingsID::KeyBinding_SpeedFactor200:
        setting = {SETTING_SECTION_KEYBIND, "SpeedFactor200", std::string("Alt+7")};
        break;
    case SettingsID::KeyBinding_SpeedFactor225:
        setting = {SETTING_SECTION_KEYBIND, "SpeedFactor225", std::string("Alt+8")};
        break;
    case SettingsID::KeyBinding_SpeedFactor250:
        setting = {SETTING_SECTION_KEYBIND, "SpeedFactor250", std::string("Alt+9")};
        break;
    case SettingsID::KeyBinding_SpeedFactor275:
        setting = {SETTING_SECTION_KEYBIND, "SpeedFactor275", std::string("Alt+[")};
        break;
    case SettingsID::KeyBinding_SpeedFactor300:
        setting = {SETTING_SECTION_KEYBIND, "SpeedFactor300", std::string("Alt+]")};
        break;
    case SettingsID::KeyBinding_SaveState:
        setting = {SETTING_SECTION_KEYBIND, "SaveState", std::string("F5")};
        break;
    case SettingsID::KeyBinding_SaveAs:
        setting = {SETTING_SECTION_KEYBIND, "SaveAs", std::string("Ctrl+S")};
        break;
    case SettingsID::KeyBinding_LoadState:
        setting = {SETTING_SECTION_KEYBIND, "LoadState", std::string("F7")};
        break;
    case SettingsID::KeyBinding_Load:
        setting = {SETTING_SECTION_KEYBIND, "Load", std::string("Ctrl+L")};
        break;
    case SettingsID::KeyBinding_Cheats:
        setting = {SETTING_SECTION_KEYBIND, "Cheats", std::string("Ctrl+C")};
        break;
    case SettingsID::KeyBinding_GSButton:
        setting = {SETTING_SECTION_KEYBIND, "GSButton", std::string("F9")};
        break;
    case SettingsID::KeyBinding_NetplayChat:
        setting = {SETTING_SECTION_KEYBIND, "NetplayChat", std::string("Return")};
        break;
    case SettingsID::KeyBinding_SaveStateSlot0:
        setting = {SETTING_SECTION_KEYBIND, "SaveStateSlot0", std::string("Ctrl+0")};
        break;
    case SettingsID::KeyBinding_SaveStateSlot1:
        setting = {SETTING_SECTION_KEYBIND, "SaveStateSlot1", std::string("Ctrl+1")};
        break;
    case SettingsID::KeyBinding_SaveStateSlot2:
        setting = {SETTING_SECTION_KEYBIND, "SaveStateSlot2", std::string("Ctrl+2")};
        break;
    case SettingsID::KeyBinding_SaveStateSlot3:
        setting = {SETTING_SECTION_KEYBIND, "SaveStateSlot3", std::string("Ctrl+3")};
        break;
    case SettingsID::KeyBinding_SaveStateSlot4:
        setting = {SETTING_SECTION_KEYBIND, "SaveStateSlot4", std::string("Ctrl+4")};
        break;
    case SettingsID::KeyBinding_SaveStateSlot5:
        setting = {SETTING_SECTION_KEYBIND, "SaveStateSlot5", std::string("Ctrl+5")};
        break;
    case SettingsID::KeyBinding_SaveStateSlot6:
        setting = {SETTING_SECTION_KEYBIND, "SaveStateSlot6", std::string("Ctrl+6")};
        break;
    case SettingsID::KeyBinding_SaveStateSlot7:
        setting = {SETTING_SECTION_KEYBIND, "SaveStateSlot7", std::string("Ctrl+7")};
        break;
    case SettingsID::KeyBinding_SaveStateSlot8:
        setting = {SETTING_SECTION_KEYBIND, "SaveStateSlot8", std::string("Ctrl+8")};
        break;
    case SettingsID::KeyBinding_SaveStateSlot9:
        setting = {SETTING_SECTION_KEYBIND, "SaveStateSlot9", std::string("Ctrl+9")};
        break;
    case SettingsID::KeyBinding_Fullscreen:
        setting = {SETTING_SECTION_KEYBIND, "Fullscreen", std::string("Alt+Return")};
        break;
    case SettingsID::KeyBinding_ViewLog:
        setting = {SETTING_SECTION_KEYBIND, "ViewLog", std::string("Ctrl+Alt+L")};
        break;
    case SettingsID::KeyBinding_ViewSearch:
        setting = {SETTING_SECTION_KEYBIND, "ViewSearch", std::string("Ctrl+F")};
        break;
    case SettingsID::KeyBinding_GraphicsSettings:
        setting = {SETTING_SECTION_KEYBIND, "GraphicsSettings", std::string("Ctrl+G")};
        break;
    case SettingsID::KeyBinding_AudioSettings:
        setting = {SETTING_SECTION_KEYBIND, "AudioSettings", std::string("Ctrl+A")};
        break;
    case SettingsID::KeyBinding_RspSettings:
        setting = {SETTING_SECTION_KEYBIND, "RspSettings", std::string("Ctrl+R")};
        break;
    case SettingsID::KeyBinding_InputSettings:
        setting = {SETTING_SECTION_KEYBIND, "InputSettings", std::string("Ctrl+I")};
        break;
    case SettingsID::KeyBinding_Settings:
        setting = {SETTING_SECTION_KEYBIND, "Settings", std::string("Ctrl+T")};
        break;
    case SettingsID::KeyBinding_IncreaseVolume:
        setting = {SETTING_SECTION_KEYBIND, "IncreaseVolume", std::string("PgUp")};
        break;
    case SettingsID::KeyBinding_DecreaseVolume:
        setting = {SETTING_SECTION_KEYBIND, "DecreaseVolume", std::string("PgDown")};
        break;
    case SettingsID::KeyBinding_IncreaseVolumeFine:
        setting = {SETTING_SECTION_KEYBIND, "IncreaseVolumeFine", std::string("Ctrl+PgUp")};
        break;
    case SettingsID::KeyBinding_DecreaseVolumeFine:
        setting = {SETTING_SECTION_KEYBIND, "DecreaseVolumeFine", std::string("Ctrl+PgDown")};
        break;
    case SettingsID::KeyBinding_ToggleMuteVolume:
        setting = {SETTING_SECTION_KEYBIND, "ToggleMuteVolume", std::string("Pause")};
        break;

    case SettingsID::RomBrowser_Directory:
        setting = {SETTING_SECTION_ROMBROWSER, "Directory", std::string("")};
        break;
    case SettingsID::RomBrowser_Geometry:
        setting = {SETTING_SECTION_ROMBROWSER, "Geometry", std::string("")};
        break;
    case SettingsID::RomBrowser_Maximized:
        setting = {SETTING_SECTION_ROMBROWSER, "Maximized", false};
        break;
    case SettingsID::RomBrowser_Recursive:
        setting = {SETTING_SECTION_ROMBROWSER, "Recursive", true};
        break;
    case SettingsID::RomBrowser_MaxItems:
        setting = {SETTING_SECTION_ROMBROWSER, "MaxItems", 2048};
        break;
    // favorite, the original nine (name first), last played; shown: the
    // star, the name, the region and last played
    case SettingsID::RomBrowser_ColumnVisibility:
        setting = {SETTING_SECTION_ROMBROWSER, "ColumnVisibility", std::string("1;1;0;0;0;0;0;0;0;1;1;")};
        break;
    case SettingsID::RomBrowser_ColumnOrder:
        setting = {SETTING_SECTION_ROMBROWSER, "ColumnOrder", std::string("0;1;2;3;4;5;6;7;8;9;10;")};
        break;
    case SettingsID::RomBrowser_ColumnSizes:
        setting = {SETTING_SECTION_ROMBROWSER, "ColumnSizes", std::string("30;-1;-1;-1;-1;-1;-1;-1;-1;-1;-1;")};
        break;
    case SettingsID::RomBrowser_ViewMode:
        setting = {SETTING_SECTION_ROMBROWSER, "ViewMode", 0};
        break;
    case SettingsID::RomBrowser_ListViewSortSection:
        // the name column
        setting = {SETTING_SECTION_ROMBROWSER, "ListViewSortSection", 1};
        break;
    case SettingsID::RomBrowser_ListViewSortOrder:
        setting = {SETTING_SECTION_ROMBROWSER, "ListViewSortOrder", 0};
        break;
    case SettingsID::RomBrowser_GridViewIconWidth:
        setting = {SETTING_SECTION_ROMBROWSER, "GridViewIconWidth", 180};
        break;
    case SettingsID::RomBrowser_GridViewIconHeight:
        setting = {SETTING_SECTION_ROMBROWSER, "GridViewIconHeight", 126};
        break;
    case SettingsID::RomBrowser_GridViewUniformItemSizes:
        setting = {SETTING_SECTION_ROMBROWSER, "GridViewUniformItemSizes", true};
        break;
    // which change of the default columns a list has been moved to (see
    // RomBrowserWidget::applyColumnDefaults)
    case SettingsID::RomBrowser_ColumnDefaultsVersion:
        setting = {SETTING_SECTION_ROMBROWSER, "ColumnDefaultsVersion", 0};
        break;
    // the list's row height in pixels (Ctrl+scroll over the list, or the
    // header's menu; see RomListDelegate)
    case SettingsID::RomBrowser_ListRowHeight:
        setting = {SETTING_SECTION_ROMBROWSER, "ListRowHeight", 44};
        break;

    case SettingsID::Settings_HasForceUsedSetOnce:
        setting = {SETTING_SECTION_SETTINGS, "HasForceUsedSetOnce", false};
        break;

    case SettingsID::Audio_DefaultFrequency:
        setting = {SETTING_SECTION_AUDIO, "DefaultFrequency", 33600};
        break;
    case SettingsID::Audio_SwapChannels:
        setting = {SETTING_SECTION_AUDIO, "SwapChannels", false};
        break;
    case SettingsID::Audio_PrimaryBufferSize:
        setting = {SETTING_SECTION_AUDIO, "PrimaryBufferSize", 16384};
        break;
    case SettingsID::Audio_PrimaryBufferTarget:
        setting = {SETTING_SECTION_AUDIO, "PrimaryBufferTarget", 2048};
        break;
    case SettingsID::Audio_SecondaryBufferSize:
        setting = {SETTING_SECTION_AUDIO, "SecondaryBufferSize", 1024};
        break;
    case SettingsID::Audio_Resampler:
        setting = {SETTING_SECTION_AUDIO, "Resampler", std::string("trivial")};
        break;
    case SettingsID::Audio_Volume:
        setting = {SETTING_SECTION_AUDIO, "Volume", 100};
        break;
    case SettingsID::Audio_Muted:
        setting = {SETTING_SECTION_AUDIO, "Muted", false};
        break;
    case SettingsID::Audio_Synchronize:
        setting = {SETTING_SECTION_AUDIO, "Synchronize", false};
        break;
    case SettingsID::Audio_SimpleBackend:
        setting = {SETTING_SECTION_AUDIO, "SimpleBackend", false};
        break;
    case SettingsID::Audio_SmashMusicVolume:
        // What this PC plays only: never sent to other players, never part of
        // a match or its states (CoreApplySmashVolumeSettings).
        setting = {SETTING_SECTION_AUDIO, "SmashMusicVolume", 100};
        break;
    case SettingsID::Audio_SmashReverb:
        // CoreSmashReverb, also for this PC only
        setting = {SETTING_SECTION_AUDIO, "SmashReverb", 0};
        break;

    case SettingsID::RSP_Version:
        setting = {SETTING_SECTION_RSP, "Version", 1.0f, "Mupen64Plus RSP HLE Plugin config parameter version number"};
        break;
    case SettingsID::RSP_Fallback:
        setting = {SETTING_SECTION_RSP, "RspFallback", CoreGetPluginDirectory().string() +
#ifdef _WIN32
                    "\\RSP\\mupen64plus-rsp-parallel.dll",
#else
                    "/RSP/mupen64plus-rsp-parallel.so",
#endif // _WIN32
                    "", false, true
                  };
        break;
    case SettingsID::RSP_GraphicsHLE:
        setting = {SETTING_SECTION_RSP, "DisplayListToGraphicsPlugin", true, "Send display lists to the graphics plugin"};
        break;
    case SettingsID::RSP_AudioHLE:
        setting = {SETTING_SECTION_RSP, "AudioListToAudioPlugin", false, "Send audio lists to the audio plugin"};
        break;


    case SettingsID::Input_Profiles:
        setting = {SETTING_SECTION_INPUT, "Profiles", std::string("")};
        break;
    case SettingsID::Input_ControllerMode:
        setting = {SETTING_SECTION_INPUT, "ControllerMode", 0};
        break;
    case SettingsID::Input_UseProfile:
        setting = {"", "UseProfile"};
        break;
    case SettingsID::Input_UseGameProfile:
        setting = {"", "UseGameProfile"};
        break;
    case SettingsID::Input_PluggedIn:
        setting = {"", "PluggedIn"};
        break;
    case SettingsID::Input_DeviceType:
        setting = {"", "DeviceType"};
        break;
    case SettingsID::Input_DeviceName:
        setting = {"", "DeviceName"};
        break;
    case SettingsID::Input_DeviceNum:
        setting = {"", "DeviceNum"};
        break;
    case SettingsID::Input_DevicePath:
        setting = {"", "DevicePath"};
        break;
    case SettingsID::Input_DeviceSerial:
        setting = {"", "DeviceSerial"};
        break;
    case SettingsID::Input_DeviceGUID:
        setting = {"", "DeviceGUID"};
        break;
    case SettingsID::Input_Deadzone:
        setting = {"", "Deadzone", 5};
        break;
    case SettingsID::Input_Range:
        setting = {"", "Range"};
        break;
    case SettingsID::Input_AxisRange:
        setting = {"", "AxisRange"};
        break;
    case SettingsID::Input_RealN64Range:
        setting = {"", "RealN64Range"};
        break;
    case SettingsID::Input_Pak:
        setting = {"", "Pak"};
        break;
    case SettingsID::Input_GameboyRom:
        setting = {"", "GameboyRom"};
        break;
    case SettingsID::Input_GameboySave:
        setting = {"", "GameboySave"};
        break;
    case SettingsID::Input_RemoveDuplicateMappings:
        setting = {"", "RemoveDuplicateMappings"};
        break;
    case SettingsID::Input_FilterEventsForButtons:
        setting = {"", "FilterEventsForButtons"};
        break;
    case SettingsID::Input_FilterEventsForAxis:
        setting = {"", "FilterEventsForAxis"};
        break;
    case SettingsID::Input_A_InputType:
        setting = {"", "A_InputType"};
        break;
    case SettingsID::Input_A_Name:
        setting = {"", "A_Name"};
        break;
    case SettingsID::Input_A_Data:
        setting = {"", "A_Data"};
        break;
    case SettingsID::Input_A_ExtraData:
        setting = {"", "A_ExtraData"};
        break;
    case SettingsID::Input_B_InputType:
        setting = {"", "B_InputType"};
        break;
    case SettingsID::Input_B_Name:
        setting = {"", "B_Name"};
        break;
    case SettingsID::Input_B_Data:
        setting = {"", "B_Data"};
        break;
    case SettingsID::Input_B_ExtraData:
        setting = {"", "B_ExtraData"};
        break;
    case SettingsID::Input_Start_InputType:
        setting = {"", "Start_InputType"};
        break;
    case SettingsID::Input_Start_Name:
        setting = {"", "Start_Name"};
        break;
    case SettingsID::Input_Start_Data:
        setting = {"", "Start_Data"};
        break;
    case SettingsID::Input_Start_ExtraData:
        setting = {"", "Start_ExtraData"};
        break;
    case SettingsID::Input_DpadUp_InputType:
        setting = {"", "DpadUp_InputType"};
        break;
    case SettingsID::Input_DpadUp_Name:
        setting = {"", "DpadUp_Name"};
        break;
    case SettingsID::Input_DpadUp_Data:
        setting = {"", "DpadUp_Data"};
        break;
    case SettingsID::Input_DpadUp_ExtraData:
        setting = {"", "DpadUp_ExtraData"};
        break;
    case SettingsID::Input_DpadDown_InputType:
        setting = {"", "DpadDown_InputType"};
        break;
    case SettingsID::Input_DpadDown_Name:
        setting = {"", "DpadDown_Name"};
        break;
    case SettingsID::Input_DpadDown_Data:
        setting = {"", "DpadDown_Data"};
        break;
    case SettingsID::Input_DpadDown_ExtraData:
        setting = {"", "DpadDown_ExtraData"};
        break;
    case SettingsID::Input_DpadLeft_InputType:
        setting = {"", "DpadLeft_InputType"};
        break;
    case SettingsID::Input_DpadLeft_Name:
        setting = {"", "DpadLeft_Name"};
        break;
    case SettingsID::Input_DpadLeft_Data:
        setting = {"", "DpadLeft_Data"};
        break;
    case SettingsID::Input_DpadLeft_ExtraData:
        setting = {"", "DpadLeft_ExtraData"};
        break;
    case SettingsID::Input_DpadRight_InputType:
        setting = {"", "DpadRight_InputType"};
        break;
    case SettingsID::Input_DpadRight_Name:
        setting = {"", "DpadRight_Name"};
        break;
    case SettingsID::Input_DpadRight_Data:
        setting = {"", "DpadRight_Data"};
        break;
    case SettingsID::Input_DpadRight_ExtraData:
        setting = {"", "DpadRight_ExtraData"};
        break;
    case SettingsID::Input_CButtonUp_InputType:
        setting = {"", "CButtonUp_InputType"};
        break;
    case SettingsID::Input_CButtonUp_Name:
        setting = {"", "CButtonUp_Name"};
        break;
    case SettingsID::Input_CButtonUp_Data:
        setting = {"", "CButtonUp_Data"};
        break;
    case SettingsID::Input_CButtonUp_ExtraData:
        setting = {"", "CButtonUp_ExtraData"};
        break;
    case SettingsID::Input_CButtonDown_InputType:
        setting = {"", "CButtonDown_InputType"};
        break;
    case SettingsID::Input_CButtonDown_Name:
        setting = {"", "CButtonDown_Name"};
        break;
    case SettingsID::Input_CButtonDown_Data:
        setting = {"", "CButtonDown_Data"};
        break;
    case SettingsID::Input_CButtonDown_ExtraData:
        setting = {"", "CButtonDown_ExtraData"};
        break;
    case SettingsID::Input_CButtonLeft_InputType:
        setting = {"", "CButtonLeft_InputType"};
        break;
    case SettingsID::Input_CButtonLeft_Name:
        setting = {"", "CButtonLeft_Name"};
        break;
    case SettingsID::Input_CButtonLeft_Data:
        setting = {"", "CButtonLeft_Data"};
        break;
    case SettingsID::Input_CButtonLeft_ExtraData:
        setting = {"", "CButtonLeft_ExtraData"};
        break;
    case SettingsID::Input_CButtonRight_InputType:
        setting = {"", "CButtonRight_InputType"};
        break;
    case SettingsID::Input_CButtonRight_Name:
        setting = {"", "CButtonRight_Name"};
        break;
    case SettingsID::Input_CButtonRight_Data:
        setting = {"", "CButtonRight_Data"};
        break;
    case SettingsID::Input_CButtonRight_ExtraData:
        setting = {"", "CButtonRight_ExtraData"};
        break;
    case SettingsID::Input_LeftShoulder_InputType:
        setting = {"", "LeftTrigger_InputType"};
        break;
    case SettingsID::Input_LeftShoulder_Name:
        setting = {"", "LeftTrigger_Name"};
        break;
    case SettingsID::Input_LeftShoulder_Data:
        setting = {"", "LeftTrigger_Data"};
        break;
    case SettingsID::Input_LeftShoulder_ExtraData:
        setting = {"", "LeftTrigger_ExtraData"};
        break;
    case SettingsID::Input_RightShoulder_InputType:
        setting = {"", "RightTrigger_InputType"};
        break;
    case SettingsID::Input_RightShoulder_Name:
        setting = {"", "RightTrigger_Name"};
        break;
    case SettingsID::Input_RightShoulder_Data:
        setting = {"", "RightTrigger_Data"};
        break;
    case SettingsID::Input_RightShoulder_ExtraData:
        setting = {"", "RightTrigger_ExtraData"};
        break;
    case SettingsID::Input_ZTrigger_InputType:
        setting = {"", "ZTrigger_InputType"};
        break;
    case SettingsID::Input_ZTrigger_Name:
        setting = {"", "ZTrigger_Name"};
        break;
    case SettingsID::Input_ZTrigger_Data:
        setting = {"", "ZTrigger_Data"};
        break;
    case SettingsID::Input_ZTrigger_ExtraData:
        setting = {"", "ZTrigger_ExtraData"};
        break;
    case SettingsID::Input_ZTrigger2_InputType:
        setting = {"", "ZTrigger2_InputType"};
        break;
    case SettingsID::Input_ZTrigger2_Name:
        setting = {"", "ZTrigger2_Name"};
        break;
    case SettingsID::Input_ZTrigger2_Data:
        setting = {"", "ZTrigger2_Data"};
        break;
    case SettingsID::Input_ZTrigger2_ExtraData:
        setting = {"", "ZTrigger2_ExtraData"};
        break;
    case SettingsID::Input_AnalogStickUp_InputType:
        setting = {"", "AnalogStickUp_InputType"};
        break;
    case SettingsID::Input_AnalogStickUp_Name:
        setting = {"", "AnalogStickUp_Name"};
        break;
    case SettingsID::Input_AnalogStickUp_Data:
        setting = {"", "AnalogStickUp_Data"};
        break;
    case SettingsID::Input_AnalogStickUp_ExtraData:
        setting = {"", "AnalogStickUp_ExtraData"};
        break;
    case SettingsID::Input_AnalogStickDown_InputType:
        setting = {"", "AnalogStickDown_InputType"};
        break;
    case SettingsID::Input_AnalogStickDown_Name:
        setting = {"", "AnalogStickDown_Name"};
        break;
    case SettingsID::Input_AnalogStickDown_Data:
        setting = {"", "AnalogStickDown_Data"};
        break;
    case SettingsID::Input_AnalogStickDown_ExtraData:
        setting = {"", "AnalogStickDown_ExtraData"};
        break;
    case SettingsID::Input_AnalogStickLeft_InputType:
        setting = {"", "AnalogStickLeft_InputType"};
        break;
    case SettingsID::Input_AnalogStickLeft_Name:
        setting = {"", "AnalogStickLeft_Name"};
        break;
    case SettingsID::Input_AnalogStickLeft_Data:
        setting = {"", "AnalogStickLeft_Data"};
        break;
    case SettingsID::Input_AnalogStickLeft_ExtraData:
        setting = {"", "AnalogStickLeft_ExtraData"};
        break;
    case SettingsID::Input_AnalogStickRight_InputType:
        setting = {"", "AnalogStickRight_InputType"};
        break;
    case SettingsID::Input_AnalogStickRight_Name:
        setting = {"", "AnalogStickRight_Name"};
        break;
    case SettingsID::Input_AnalogStickRight_Data:
        setting = {"", "AnalogStickRight_Data"};
        break;
    case SettingsID::Input_AnalogStickRight_ExtraData:
        setting = {"", "AnalogStickRight_ExtraData"};
        break;
    case SettingsID::Input_Hotkey_Shutdown_InputType:
        setting = {"", "Hotkey_Shutdown_InputType" };
        break;
    case SettingsID::Input_Hotkey_Shutdown_Name:
        setting = {"", "Hotkey_Shutdown_Name" };
        break;
    case SettingsID::Input_Hotkey_Shutdown_Data:
        setting = {"", "Hotkey_Shutdown_Data" };
        break;
    case SettingsID::Input_Hotkey_Shutdown_ExtraData:
        setting = {"", "Hotkey_Shutdown_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_Exit_InputType:
        setting = {"", "Hotkey_Exit_InputType" };
        break;
    case SettingsID::Input_Hotkey_Exit_Name:
        setting = {"", "Hotkey_Exit_Name" };
        break;
    case SettingsID::Input_Hotkey_Exit_Data:
        setting = {"", "Hotkey_Exit_Data" };
        break;
    case SettingsID::Input_Hotkey_Exit_ExtraData:
        setting = {"", "Hotkey_Exit_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_SoftReset_InputType:
        setting = {"", "Hotkey_SoftReset_InputType" };
        break;
    case SettingsID::Input_Hotkey_SoftReset_Name:
        setting = {"", "Hotkey_SoftReset_Name" };
        break;
    case SettingsID::Input_Hotkey_SoftReset_Data:
        setting = {"", "Hotkey_SoftReset_Data" };
        break;
    case SettingsID::Input_Hotkey_SoftReset_ExtraData:
        setting = {"", "Hotkey_SoftReset_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_HardReset_InputType:
        setting = {"", "Hotkey_HardReset_InputType" };
        break;
    case SettingsID::Input_Hotkey_HardReset_Name:
        setting = {"", "Hotkey_HardReset_Name" };
        break;
    case SettingsID::Input_Hotkey_HardReset_Data:
        setting = {"", "Hotkey_HardReset_Data" };
        break;
    case SettingsID::Input_Hotkey_HardReset_ExtraData:
        setting = {"", "Hotkey_HardReset_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_Resume_InputType:
        setting = {"", "Hotkey_Resume_InputType" };
        break;
    case SettingsID::Input_Hotkey_Resume_Name:
        setting = {"", "Hotkey_Resume_Name" };
        break;
    case SettingsID::Input_Hotkey_Resume_Data:
        setting = {"", "Hotkey_Resume_Data" };
        break;
    case SettingsID::Input_Hotkey_Resume_ExtraData:
        setting = {"", "Hotkey_Resume_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_Screenshot_InputType:
        setting = {"", "Hotkey_Screenshot_InputType" };
        break;
    case SettingsID::Input_Hotkey_Screenshot_Name:
        setting = {"", "Hotkey_Screenshot_Name" };
        break;
    case SettingsID::Input_Hotkey_Screenshot_Data:
        setting = {"", "Hotkey_Screenshot_Data" };
        break;
    case SettingsID::Input_Hotkey_Screenshot_ExtraData:
        setting = {"", "Hotkey_Screenshot_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_LimitFPS_InputType:
        setting = {"", "Hotkey_LimitFPS_InputType" };
        break;
    case SettingsID::Input_Hotkey_LimitFPS_Name:
        setting = {"", "Hotkey_LimitFPS_Name" };
        break;
    case SettingsID::Input_Hotkey_LimitFPS_Data:
        setting = {"", "Hotkey_LimitFPS_Data" };
        break;
    case SettingsID::Input_Hotkey_LimitFPS_ExtraData:
        setting = {"", "Hotkey_LimitFPS_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor25_InputType:
        setting = {"", "Hotkey_SpeedFactor25_InputType" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor25_Name:
        setting = {"", "Hotkey_SpeedFactor25_Name" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor25_Data:
        setting = {"", "Hotkey_SpeedFactor25_Data" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor25_ExtraData:
        setting = {"", "Hotkey_SpeedFactor25_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor50_InputType:
        setting = {"", "Hotkey_SpeedFactor50_InputType" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor50_Name:
        setting = {"", "Hotkey_SpeedFactor50_Name" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor50_Data:
        setting = {"", "Hotkey_SpeedFactor50_Data" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor50_ExtraData:
        setting = {"", "Hotkey_SpeedFactor50_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor75_InputType:
        setting = {"", "Hotkey_SpeedFactor75_InputType" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor75_Name:
        setting = {"", "Hotkey_SpeedFactor75_Name" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor75_Data:
        setting = {"", "Hotkey_SpeedFactor75_Data" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor75_ExtraData:
        setting = {"", "Hotkey_SpeedFactor75_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor100_InputType:
        setting = {"", "Hotkey_SpeedFactor100_InputType" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor100_Name:
        setting = {"", "Hotkey_SpeedFactor100_Name" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor100_Data:
        setting = {"", "Hotkey_SpeedFactor100_Data" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor100_ExtraData:
        setting = {"", "Hotkey_SpeedFactor100_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor125_InputType:
        setting = {"", "Hotkey_SpeedFactor125_InputType" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor125_Name:
        setting = {"", "Hotkey_SpeedFactor125_Name" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor125_Data:
        setting = {"", "Hotkey_SpeedFactor125_Data" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor125_ExtraData:
        setting = {"", "Hotkey_SpeedFactor125_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor150_InputType:
        setting = {"", "Hotkey_SpeedFactor150_InputType" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor150_Name:
        setting = {"", "Hotkey_SpeedFactor150_Name" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor150_Data:
        setting = {"", "Hotkey_SpeedFactor150_Data" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor150_ExtraData:
        setting = {"", "Hotkey_SpeedFactor150_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor175_InputType:
        setting = {"", "Hotkey_SpeedFactor175_InputType" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor175_Name:
        setting = {"", "Hotkey_SpeedFactor175_Name" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor175_Data:
        setting = {"", "Hotkey_SpeedFactor175_Data" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor175_ExtraData:
        setting = {"", "Hotkey_SpeedFactor175_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor200_InputType:
        setting = {"", "Hotkey_SpeedFactor200_InputType" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor200_Name:
        setting = {"", "Hotkey_SpeedFactor200_Name" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor200_Data:
        setting = {"", "Hotkey_SpeedFactor200_Data" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor200_ExtraData:
        setting = {"", "Hotkey_SpeedFactor200_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor225_InputType:
        setting = {"", "Hotkey_SpeedFactor225_InputType" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor225_Name:
        setting = {"", "Hotkey_SpeedFactor225_Name" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor225_Data:
        setting = {"", "Hotkey_SpeedFactor225_Data" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor225_ExtraData:
        setting = {"", "Hotkey_SpeedFactor225_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor250_InputType:
        setting = {"", "Hotkey_SpeedFactor250_InputType" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor250_Name:
        setting = {"", "Hotkey_SpeedFactor250_Name" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor250_Data:
        setting = {"", "Hotkey_SpeedFactor250_Data" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor250_ExtraData:
        setting = {"", "Hotkey_SpeedFactor250_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor275_InputType:
        setting = {"", "Hotkey_SpeedFactor275_InputType" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor275_Name:
        setting = {"", "Hotkey_SpeedFactor275_Name" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor275_Data:
        setting = {"", "Hotkey_SpeedFactor275_Data" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor275_ExtraData:
        setting = {"", "Hotkey_SpeedFactor275_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor300_InputType:
        setting = {"", "Hotkey_SpeedFactor300_InputType" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor300_Name:
        setting = {"", "Hotkey_SpeedFactor300_Name" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor300_Data:
        setting = {"", "Hotkey_SpeedFactor300_Data" };
        break;
    case SettingsID::Input_Hotkey_SpeedFactor300_ExtraData:
        setting = {"", "Hotkey_SpeedFactor300_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_SaveState_InputType:
        setting = {"", "Hotkey_SaveState_InputType" };
        break;
    case SettingsID::Input_Hotkey_SaveState_Name:
        setting = {"", "Hotkey_SaveState_Name" };
        break;
    case SettingsID::Input_Hotkey_SaveState_Data:
        setting = {"", "Hotkey_SaveState_Data" };
        break;
    case SettingsID::Input_Hotkey_SaveState_ExtraData:
        setting = {"", "Hotkey_SaveState_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_LoadState_InputType:
        setting = {"", "Hotkey_LoadState_InputType" };
        break;
    case SettingsID::Input_Hotkey_LoadState_Name:
        setting = {"", "Hotkey_LoadState_Name" };
        break;
    case SettingsID::Input_Hotkey_LoadState_Data:
        setting = {"", "Hotkey_LoadState_Data" };
        break;
    case SettingsID::Input_Hotkey_LoadState_ExtraData:
        setting = {"", "Hotkey_LoadState_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_GSButton_InputType:
        setting = {"", "Hotkey_GSButton_InputType" };
        break;
    case SettingsID::Input_Hotkey_GSButton_Name:
        setting = {"", "Hotkey_GSButton_Name" };
        break;
    case SettingsID::Input_Hotkey_GSButton_Data:
        setting = {"", "Hotkey_GSButton_Data" };
        break;
    case SettingsID::Input_Hotkey_GSButton_ExtraData:
        setting = {"", "Hotkey_GSButton_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot0_InputType:
        setting = {"", "Hotkey_SaveStateSlot0_InputType" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot0_Name:
        setting = {"", "Hotkey_SaveStateSlot0_Name" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot0_Data:
        setting = {"", "Hotkey_SaveStateSlot0_Data" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot0_ExtraData:
        setting = {"", "Hotkey_SaveStateSlot0_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot1_InputType:
        setting = {"", "Hotkey_SaveStateSlot1_InputType" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot1_Name:
        setting = {"", "Hotkey_SaveStateSlot1_Name" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot1_Data:
        setting = {"", "Hotkey_SaveStateSlot1_Data" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot1_ExtraData:
        setting = {"", "Hotkey_SaveStateSlot1_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot2_InputType:
        setting = {"", "Hotkey_SaveStateSlot2_InputType" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot2_Name:
        setting = {"", "Hotkey_SaveStateSlot2_Name" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot2_Data:
        setting = {"", "Hotkey_SaveStateSlot2_Data" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot2_ExtraData:
        setting = {"", "Hotkey_SaveStateSlot2_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot3_InputType:
        setting = {"", "Hotkey_SaveStateSlot3_InputType" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot3_Name:
        setting = {"", "Hotkey_SaveStateSlot3_Name" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot3_Data:
        setting = {"", "Hotkey_SaveStateSlot3_Data" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot3_ExtraData:
        setting = {"", "Hotkey_SaveStateSlot3_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot4_InputType:
        setting = {"", "Hotkey_SaveStateSlot4_InputType" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot4_Name:
        setting = {"", "Hotkey_SaveStateSlot4_Name" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot4_Data:
        setting = {"", "Hotkey_SaveStateSlot4_Data" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot4_ExtraData:
        setting = {"", "Hotkey_SaveStateSlot4_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot5_InputType:
        setting = {"", "Hotkey_SaveStateSlot5_InputType" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot5_Name:
        setting = {"", "Hotkey_SaveStateSlot5_Name" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot5_Data:
        setting = {"", "Hotkey_SaveStateSlot5_Data" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot5_ExtraData:
        setting = {"", "Hotkey_SaveStateSlot5_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot6_InputType:
        setting = {"", "Hotkey_SaveStateSlot6_InputType" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot6_Name:
        setting = {"", "Hotkey_SaveStateSlot6_Name" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot6_Data:
        setting = {"", "Hotkey_SaveStateSlot6_Data" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot6_ExtraData:
        setting = {"", "Hotkey_SaveStateSlot6_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot7_InputType:
        setting = {"", "Hotkey_SaveStateSlot7_InputType" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot7_Name:
        setting = {"", "Hotkey_SaveStateSlot7_Name" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot7_Data:
        setting = {"", "Hotkey_SaveStateSlot7_Data" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot7_ExtraData:
        setting = {"", "Hotkey_SaveStateSlot7_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot8_InputType:
        setting = {"", "Hotkey_SaveStateSlot8_InputType" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot8_Name:
        setting = {"", "Hotkey_SaveStateSlot8_Name" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot8_Data:
        setting = {"", "Hotkey_SaveStateSlot8_Data" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot8_ExtraData:
        setting = {"", "Hotkey_SaveStateSlot8_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot9_InputType:
        setting = {"", "Hotkey_SaveStateSlot9_InputType" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot9_Name:
        setting = {"", "Hotkey_SaveStateSlot9_Name" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot9_Data:
        setting = {"", "Hotkey_SaveStateSlot9_Data" };
        break;
    case SettingsID::Input_Hotkey_SaveStateSlot9_ExtraData:
        setting = {"", "Hotkey_SaveStateSlot9_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_IncreaseSaveStateSlot_InputType:
        setting = {"", "Hotkey_IncreaseSaveStateSlot_InputType"};
        break;
    case SettingsID::Input_Hotkey_IncreaseSaveStateSlot_Name:
        setting = {"", "Hotkey_IncreaseSaveStateSlot_Name" };
        break;
    case SettingsID::Input_Hotkey_IncreaseSaveStateSlot_Data:
        setting = {"", "Hotkey_IncreaseSaveStateSlot_Data" };
        break;
    case SettingsID::Input_Hotkey_IncreaseSaveStateSlot_ExtraData:
        setting = {"", "Hotkey_IncreaseSaveStateSlot_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_DecreaseSaveStateSlot_InputType:
        setting = {"", "Hotkey_DecreaseSaveStateSlot_InputType"};
        break;
    case SettingsID::Input_Hotkey_DecreaseSaveStateSlot_Name:
        setting = {"", "Hotkey_DecreaseSaveStateSlot_Name" };
        break;
    case SettingsID::Input_Hotkey_DecreaseSaveStateSlot_Data:
        setting = {"", "Hotkey_DecreaseSaveStateSlot_Data" };
        break;
    case SettingsID::Input_Hotkey_DecreaseSaveStateSlot_ExtraData:
        setting = {"", "Hotkey_DecreaseSaveStateSlot_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_MemoryPak_InputType:
        setting = {"", "Hotkey_MemoryPak_InputType" };
        break;
    case SettingsID::Input_Hotkey_MemoryPak_Name:
        setting = {"", "Hotkey_MemoryPak_Name" };
        break;
    case SettingsID::Input_Hotkey_MemoryPak_Data:
        setting = {"", "Hotkey_MemoryPak_Data" };
        break;
    case SettingsID::Input_Hotkey_MemoryPak_ExtraData:
        setting = {"", "Hotkey_MemoryPak_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_RumblePak_InputType:
        setting = {"", "Hotkey_RumblePak_InputType" };
        break;
    case SettingsID::Input_Hotkey_RumblePak_Name:
        setting = {"", "Hotkey_RumblePak_Name" };
        break;
    case SettingsID::Input_Hotkey_RumblePak_Data:
        setting = {"", "Hotkey_RumblePak_Data" };
        break;
    case SettingsID::Input_Hotkey_RumblePak_ExtraData:
        setting = {"", "Hotkey_RumblePak_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_NoPak_InputType:
        setting = {"", "Hotkey_NoPak_InputType" };
        break;
    case SettingsID::Input_Hotkey_NoPak_Name:
        setting = {"", "Hotkey_NoPak_Name" };
        break;
    case SettingsID::Input_Hotkey_NoPak_Data:
        setting = {"", "Hotkey_NoPak_Data" };
        break;
    case SettingsID::Input_Hotkey_NoPak_ExtraData:
        setting = {"", "Hotkey_NoPak_ExtraData" };
        break;
    case SettingsID::Input_Hotkey_Fullscreen_InputType:
        setting = {"", "Hotkey_Fullscreen_InputType" };
        break;
    case SettingsID::Input_Hotkey_Fullscreen_Name:
        setting = {"", "Hotkey_Fullscreen_Name" };
        break;
    case SettingsID::Input_Hotkey_Fullscreen_Data:
        setting = {"", "Hotkey_Fullscreen_Data" };
        break;
    case SettingsID::Input_Hotkey_Fullscreen_ExtraData:
        setting = {"", "Hotkey_Fullscreen_ExtraData" };
        break;

    case SettingsID::GCAInput_Profiles:
        setting = {SETTING_SECTION_GCA, "Profiles", std::string("")};
        break;
    case SettingsID::GCAInput_UseProfile:
        setting = {"", "UseProfile"};
        break;
    case SettingsID::GCAInput_Deadzone:
        setting = {SETTING_SECTION_GCA, "Deadzone", 5};
        break;
    case SettingsID::GCAInput_Sensitivity:
        setting = {SETTING_SECTION_GCA, "Sensitivity", 100};
        break;
    case SettingsID::GCAInput_CButtonTreshold:
        setting = {SETTING_SECTION_GCA, "CButtonTreshold", 40};
        break;
    case SettingsID::GCAInput_TriggerTreshold:
        setting = {SETTING_SECTION_GCA, "TriggerTreshold", 50};
        break;
    case SettingsID::GCAInput_LeftTriggerAnalog:
        setting = {SETTING_SECTION_GCA, "LeftTriggerAnalog", true};
        break;
    case SettingsID::GCAInput_RightTriggerAnalog:
        setting = {SETTING_SECTION_GCA, "RightTriggerAnalog", true};
        break;
    case SettingsID::GCAInput_TriggerModePromptShown:
        setting = {SETTING_SECTION_GCA, "TriggerModePromptShown", false};
        break;
    case SettingsID::GCAInput_SwapZL:
        setting = {SETTING_SECTION_GCA, "GCAInput_SwapZL", true};
        break;
    case SettingsID::GCAInput_Port1Enabled:
        setting = {SETTING_SECTION_GCA, "Port1Enabled", true};
        break;
    case SettingsID::GCAInput_Port2Enabled:
        setting = {SETTING_SECTION_GCA, "Port2Enabled", false};
        break;
    case SettingsID::GCAInput_Port3Enabled:
        setting = {SETTING_SECTION_GCA, "Port3Enabled", false};
        break;
    case SettingsID::GCAInput_Port4Enabled:
        setting = {SETTING_SECTION_GCA, "Port4Enabled", false};
        break;
    case SettingsID::GCAInput_ControllerPorts:
        setting = {SETTING_SECTION_GCA, "ControllerPorts", "",
            "Physical adapter port for each emulated player (0-3, -1 disabled); empty uses legacy enabled-port order"};
        break;

    case SettingsID::GCAInput_Map_A:
        setting = {SETTING_SECTION_GCA, "Map_A", 0};
        break;
    case SettingsID::GCAInput_Map_B:
        setting = {SETTING_SECTION_GCA, "Map_B", 1};
        break;
    case SettingsID::GCAInput_Map_Start:
        setting = {SETTING_SECTION_GCA, "Map_Start", 5};
        break;
    case SettingsID::GCAInput_Map_Z:
        setting = {SETTING_SECTION_GCA, "Map_Z", 12};
        break;
    case SettingsID::GCAInput_Map_Z2:
        setting = {SETTING_SECTION_GCA, "Map_Z2", 13};
        break;
    case SettingsID::GCAInput_Map_L:
        setting = {SETTING_SECTION_GCA, "Map_L", 8};
        break;
    case SettingsID::GCAInput_Map_R:
        setting = {SETTING_SECTION_GCA, "Map_R", 4};
        break;
    case SettingsID::GCAInput_Map_DpadUp:
        setting = {SETTING_SECTION_GCA, "Map_DpadUp", 14};
        break;
    case SettingsID::GCAInput_Map_DpadDown:
        setting = {SETTING_SECTION_GCA, "Map_DpadDown", 9};
        break;
    case SettingsID::GCAInput_Map_DpadLeft:
        setting = {SETTING_SECTION_GCA, "Map_DpadLeft", 10};
        break;
    case SettingsID::GCAInput_Map_DpadRight:
        setting = {SETTING_SECTION_GCA, "Map_DpadRight", 11};
        break;
    case SettingsID::GCAInput_Map_CUp:
        setting = {SETTING_SECTION_GCA, "Map_CUp", 16};
        break;
    case SettingsID::GCAInput_Map_CDown:
        setting = {SETTING_SECTION_GCA, "Map_CDown", 15};
        break;
    case SettingsID::GCAInput_Map_CLeft:
        setting = {SETTING_SECTION_GCA, "Map_CLeft", 3};
        break;
    case SettingsID::GCAInput_Map_CRight:
        setting = {SETTING_SECTION_GCA, "Map_CRight", 2};
        break;

    case SettingsID::RaphnetRaw_Player1AdapterPort:
        setting = {SETTING_SECTION_RAPHNET_INPUT, "Player1AdapterPort", 1};
        break;
    // 0: the port the players before this one left it
    case SettingsID::RaphnetRaw_Player2AdapterPort:
        setting = {SETTING_SECTION_RAPHNET_INPUT, "Player2AdapterPort", 0};
        break;
    case SettingsID::RaphnetRaw_Player3AdapterPort:
        setting = {SETTING_SECTION_RAPHNET_INPUT, "Player3AdapterPort", 0};
        break;
    case SettingsID::RaphnetRaw_Player4AdapterPort:
        setting = {SETTING_SECTION_RAPHNET_INPUT, "Player4AdapterPort", 0};
        break;
    // Read only while the input plugin is RMG-Input-Mixed: empty when every
    // player uses the input plugin's own type.
    case SettingsID::GUI_InputPlayerTypes:
        setting = {SETTING_SECTION_GUI, "InputPlayerTypes", "",
            "Controller type of each player while they differ (0 USB/keyboard, 1 raphnet, 2 GameCube)"};
        break;
    // A GameCube controller has no pak: the game sees this one, offline and
    // online, and a Rumble Pak's motor is the controller's own.
    case SettingsID::GCAInput_Paks:
        setting = {SETTING_SECTION_GCA, "Paks", "",
            "Pak each player's GameCube controller stands in for (0 none, 2 Rumble Pak)"};
        break;

    case SettingsID::Replay_MatchRecordingEnabled:
        setting = {SETTING_SECTION_REPLAY, "MatchRecordingEnabled", false};
        break;
    case SettingsID::Replay_RecordOfflineMatches:
        setting = {SETTING_SECTION_REPLAY, "RecordOfflineMatches", true};
        break;

    }

    return setting;
}

// A name to look for in a list from the core.
struct l_ConfigSearch
{
    const std::string& Name;
    bool Found = false;
};

static void config_listsections_callback(void* context, const char* section)
{
    l_ConfigSearch* search = static_cast<l_ConfigSearch*>(context);
    search->Found = search->Found || search->Name == section;
}

static bool config_section_exists(const std::string& section)
{
    std::string error;
    m64p_error ret;

    if (!m64p::Config.IsHooked())
    {
        return false;
    }

    const std::lock_guard<std::recursive_mutex> lock(l_configMutex);

    l_ConfigSearch search{section};
    ret = m64p::Config.ListSections(&search, &config_listsections_callback);
    if (ret != M64ERR_SUCCESS)
    {
        error = "config_section_exists m64p::Config.ListSections Failed: ";
        error += m64p::Core.ErrorMessage(ret);
        CoreSetError(error);
        return false;
    }

    return search.Found;
}

// The handle is only valid while l_configMutex stays locked.
static bool config_section_open(const std::string& section, m64p_handle& handle)
{
    std::string error;
    m64p_error ret;

    if (!m64p::Config.IsHooked())
    {
        return false;
    }

    if (section.empty())
    {
        error = "config_section_open Failed: cannot open empty section!";
        CoreSetError(error);
        return false;
    }

    ret = m64p::Config.OpenSection(section.c_str(), &handle);
    if (ret != M64ERR_SUCCESS)
    {
        error = "config_section_open m64p::Config.OpenSection Failed: ";
        error = m64p::Core.ErrorMessage(ret);
        CoreSetError(error);
    }

    return ret == M64ERR_SUCCESS;
}

static void config_listkeys_callback(void* context, const char* key, m64p_type)
{
    l_ConfigSearch* search = static_cast<l_ConfigSearch*>(context);
    search->Found = search->Found || search->Name == key;
}

static bool config_key_exists(const std::string& section, const std::string& key)
{
    std::string error;
    m64p_error ret;

    if (!m64p::Config.IsHooked())
    {
        return false;
    }

    const std::lock_guard<std::recursive_mutex> lock(l_configMutex);

    m64p_handle handle = nullptr;
    if (!config_section_open(section, handle))
    {
        return false;
    }

    l_ConfigSearch search{key};
    ret = m64p::Config.ListParameters(handle, &search, &config_listkeys_callback);
    if (ret != M64ERR_SUCCESS)
    {
        error = "config_key_exists m64p::Config.ListParameters Failed: ";
        error += m64p::Core.ErrorMessage(ret);
        CoreSetError(error);
        return false;
    }

    return search.Found;
}

static bool config_option_set(const std::string& section, const std::string& key, m64p_type type, void *value)
{
    std::string error;
    m64p_error ret;

    if (!m64p::Config.IsHooked())
    {
        return false;
    }

    const std::lock_guard<std::recursive_mutex> lock(l_configMutex);

    m64p_handle handle = nullptr;
    if (!config_section_open(section, handle))
    {
        return false;
    }

    ret = m64p::Config.SetParameter(handle, key.c_str(), type, value);
    if (ret != M64ERR_SUCCESS)
    {
        error = "config_option_set m64p::Config.SetParameter Failed: ";
        error += m64p::Core.ErrorMessage(ret);
        CoreSetError(error);
    }

    return ret == M64ERR_SUCCESS;
}

static bool config_option_get(const std::string& section, const std::string& key, m64p_type type, void *value, int size)
{
    std::string error;
    m64p_error ret;

    if (!m64p::Config.IsHooked())
    {
        return false;
    }

    const std::lock_guard<std::recursive_mutex> lock(l_configMutex);

    if (!config_section_exists(section))
    {
        error = "config_option_get Failed: cannot open non-existent section!";
        CoreSetError(error);
        return false;
    }

    m64p_handle handle = nullptr;
    if (!config_section_open(section, handle))
    {
        return false;
    }

    ret = m64p::Config.GetParameter(handle, key.c_str(), type, value, size);
    if (ret != M64ERR_SUCCESS)
    {
        error = "config_option_get m64p::Config.GetParameter Failed: ";
        error += m64p::Core.ErrorMessage(ret);
        CoreSetError(error);
    }

    return ret == M64ERR_SUCCESS;
}

static bool config_option_default_set(const std::string& section, const std::string& key, m64p_type type, void *value, const char* description)
{
    std::string error;
    m64p_error ret;

    const std::lock_guard<std::recursive_mutex> lock(l_configMutex);

    m64p_handle handle = nullptr;
    if (!config_section_open(section, handle))
    {
        return false;
    }

    switch (type)
    {
        default:
        {
            ret = M64ERR_INPUT_INVALID;
            error = "config_option_default_set Failed: invalid type parameter!";
        } break;
        case M64TYPE_INT:
        {
            ret = m64p::Config.SetDefaultInt(handle, key.c_str(), *static_cast<int*>(value), description);
            error = "config_option_default_set m64p::Config.SetDefaultInt Failed: ";
            error += m64p::Core.ErrorMessage(ret);
        } break;
        case M64TYPE_BOOL:
        {
            ret = m64p::Config.SetDefaultBool(handle, key.c_str(), *static_cast<bool*>(value), description);
            error = "config_option_default_set m64p::Config.SetDefaultBool Failed: ";
            error += m64p::Core.ErrorMessage(ret);
        } break;
        case M64TYPE_FLOAT:
        {
            ret = m64p::Config.SetDefaultFloat(handle, key.c_str(), *static_cast<float*>(value), description);
            error = "config_option_default_set m64p::Config.SetDefaultFloat Failed: ";
            error += m64p::Core.ErrorMessage(ret);
        } break;
        case M64TYPE_STRING:
        {
            ret = m64p::Config.SetDefaultString(handle, key.c_str(), static_cast<char*>(value), description);
            error = "config_option_default_set m64p::Config.SetDefaultString Failed: ";
            error += m64p::Core.ErrorMessage(ret);
        } break;
    }

    if (ret != M64ERR_SUCCESS)
    {
        CoreSetError(error);
    }

    return ret == M64ERR_SUCCESS;
}

static bool int_list_to_string(const std::vector<int>& intList, std::string& string)
{
    for (size_t i = 0; i < intList.size(); i++)
    {
        int num = intList[i];
        string += std::to_string(num);

        // don't add seperator at end
        // of the list
        if (i < (intList.size() - 1))
        {
            string += ";";
        }
    }
    return true;
}

static bool string_to_int_list(const std::string& string, std::vector<int>& intList)
{
    std::string error;

    // split string by ';'
    // and append list with each item
    std::stringstream value_str_stream(string);
    std::string tmp_str;
    int num;

    while (std::getline(value_str_stream, tmp_str, ';'))
    {
        if (!CoreStringToInt(tmp_str, num))
        {
            error = "string_to_int_list: failed to parse string into integer!";
            CoreSetError(error);
            return false;
        }

        intList.emplace_back(num);
    }

    return true;
}

static bool string_list_to_string(const std::vector<std::string>& stringList, std::string& string)
{
    std::string error;

    for (size_t i = 0; i < stringList.size(); i++)
    {
        std::string str = stringList[i];

        // ensure the string doesn't contain
        // the separator character
        if (str.find(";") != std::string::npos)
        {
            error = "string_list_to_string: string cannot contain ';'!";
            CoreSetError(error);
            return false;
        }

        string += str;

        // don't add separator at end
        // of the list
        if (i < (stringList.size() - 1))
        {
            string += ";";
        }
    }

    return true;
}

static bool string_to_string_list(const std::string& string, std::vector<std::string>& stringList)
{
    std::string error;

    // split string by ';'
    // and append list with each item
    std::stringstream value_str_stream(string);
    std::string tmp_str;
    while (std::getline(value_str_stream, tmp_str, ';'))
    {
        stringList.emplace_back(tmp_str);
    }

    return true;
}

static bool parse_version_component(const std::string& version, size_t& position, int& value)
{
    if (position >= version.size() ||
        !std::isdigit(static_cast<unsigned char>(version[position])))
    {
        return false;
    }

    value = 0;
    while (position < version.size() &&
        std::isdigit(static_cast<unsigned char>(version[position])))
    {
        value = (value * 10) + (version[position] - '0');
        position++;
    }

    return true;
}

static bool parse_settings_version(const std::string& version, int& major, int& minor, int& patch)
{
    size_t position = 0;
    if (position < version.size() && (version[position] == 'v' || version[position] == 'V'))
    {
        position++;
    }
    if (position < version.size() && version[position] == '.')
    {
        position++;
    }

    if (!parse_version_component(version, position, major))
    {
        return false;
    }
    if (position >= version.size() || version[position] != '.')
    {
        return false;
    }
    position++;

    if (!parse_version_component(version, position, minor))
    {
        return false;
    }
    if (position >= version.size() || version[position] != '.')
    {
        return false;
    }
    position++;

    return parse_version_component(version, position, patch);
}

static bool settings_version_at_or_before(const std::string& version, int major, int minor, int patch)
{
    int parsedMajor = 0;
    int parsedMinor = 0;
    int parsedPatch = 0;
    if (!parse_settings_version(version, parsedMajor, parsedMinor, parsedPatch))
    {
        return false;
    }

    if (parsedMajor != major)
    {
        return parsedMajor < major;
    }
    if (parsedMinor != minor)
    {
        return parsedMinor < minor;
    }
    return parsedPatch <= patch;
}

// whether a hotkey that's new in these settings would
// take the keys the user has given another one
static bool new_hotkey_is_taken(SettingsID settingId, const l_Setting& setting)
{
    if ((settingId != SettingsID::KeyBinding_IncreaseVolumeFine &&
         settingId != SettingsID::KeyBinding_DecreaseVolumeFine) ||
        !config_section_exists(setting.Section) ||
        config_key_exists(setting.Section, setting.Key))
    {
        return false;
    }

    for (int i = static_cast<int>(SettingsID::KeyBinding_StartROM);
         i <= static_cast<int>(SettingsID::KeyBinding_ToggleMuteVolume); i++)
    {
        const l_Setting other = get_setting(static_cast<SettingsID>(i));
        if (other.Key != setting.Key &&
            config_key_exists(other.Section, other.Key) &&
            CoreSettingsGetStringValue(static_cast<SettingsID>(i)) == std::get<std::string>(setting.DefaultValue))
        {
            return true;
        }
    }

    return false;
}

//
// Exported Functions
//

CORE_EXPORT bool CoreSettingsSave(void)
{
    std::string error;
    m64p_error ret;

    if (!m64p::Config.IsHooked())
    {
        return false;
    }

    // A viewer window keeps its changes in memory; the file is the main
    // window's. (The core would skip the write too.)
    if (CoreUserFilesReadOnly())
    {
        return true;
    }

    const std::lock_guard<std::recursive_mutex> lock(l_configMutex);
    ret = m64p::Config.SaveFile();
    if (ret != M64ERR_SUCCESS)
    {
        error = "CoreSettingsSave m64p::Config.SaveFile Failed: ";
        error += m64p::Core.ErrorMessage(ret);
        CoreSetError(error);
    }

    return ret == M64ERR_SUCCESS;
}

CORE_EXPORT bool CoreSettingsUpgrade(void)
{
    std::string settingsVersion;
    std::string settingsVersionRaw;
    std::string settingsString;

    settingsVersionRaw = CoreSettingsGetStringValue(SettingsID::GUI_Version);
    settingsVersion = settingsVersionRaw;
    if (settingsVersion.size() > 6)
    { // strip git prefix
        settingsVersion = settingsVersion.substr(0, 6);
    }

    // we don't need to do anything
    // when the core version and the settings version match
    if (settingsVersion == CoreGetVersion())
    {
        return true;
    }

    if (settingsVersion.empty())
    { // settings version was introduced in >v0.1.5
#ifndef PORTABLE_INSTALL // only applies to non-portable installs (i.e flatpak)
        // sadly v0.1.5 introduced an issue,
        // in v0.1.4 the screenshot directory was set to 'Screenshots',
        // in v0.1.5 it was changed to '$HOME/Pictures/RMG'
        // and it was included in CoreCreateDirectories(),
        // which, when someone upgraded to v0.1.5 would fail
        // because we lacked permissions to create the 'Screenshots' directory
        settingsString = CoreGetScreenshotDirectory();
        if (settingsString == "Screenshots")
        {
            CoreSettingsSetValue(SettingsID::Core_ScreenshotPath, CoreGetDefaultScreenshotDirectory());
        }
#endif
    }

    if (settingsVersion == "v0.2.1" ||
        settingsVersion == "v0.2.2" ||
        settingsVersion == "v0.2.3")
    {
        // sadly when introducing the new RMG-Audio based on mupen64plus-audio-sdl
        // 1) sync audio seems to cause crackling for some users
        // 2) sync audio breaks the 'Limit FPS' option
        // so to fix those issues, we'll disable the sync audio option
        // if it's enabled
        if (CoreSettingsGetBoolValue(SettingsID::Audio_Synchronize))
        {
            CoreSettingsSetValue(SettingsID::Audio_Synchronize, false);
        }
    }

    if (settingsVersion == "v0.6.8" || 
        settingsVersion == "v0.6.9" ||
        settingsVersion == "v0.7.0" ||
        settingsVersion == "v0.7.0" ||
        settingsVersion == "v0.7.1" ||
        settingsVersion == "v0.7.2" ||
        settingsVersion == "v0.7.3" ||
        settingsVersion == "v0.7.4" ||
        settingsVersion == "v0.7.5" ||
        settingsVersion == "v0.7.6" ||
        settingsVersion == "v0.7.7" ||
        settingsVersion == "v0.7.8" ||
        settingsVersion == "v0.7.9")
    {
        // in v0.8.0 RMG switched to the dispatcher server for netplay,
        // to keep support for the json file, we only empty that setting
        // when it is the default value because the default json url
        // no longer exists
        settingsString = CoreSettingsGetStringValue(SettingsID::Netplay_ServerJsonUrl);
        if (settingsString == "https://m64p.s3.amazonaws.com/servers.json")
        {
            CoreSettingsSetValue(SettingsID::Netplay_ServerJsonUrl, std::string(""));
        }
    }

    if (settingsVersion.empty() || settings_version_at_or_before(settingsVersionRaw, 0, 9, 5))
    {
        settingsString = CoreSettingsGetStringValue(SettingsID::GUI_Theme);
        if (settingsString == "Native")
        {
            CoreSettingsSetValue(SettingsID::GUI_Theme, std::string("Modern"));
        }

        CoreSettingsSetValue(SettingsID::Rollback_EnableLocalTesting, false);
        CoreSettingsSetValue(SettingsID::Kaillera_FlashOnJoin, true);
    }

    if (settingsVersion.empty() || settings_version_at_or_before(settingsVersionRaw, 0, 9, 7))
    {
        constexpr int oldEquivalentSensitivityAtSliderZero = 90;
        constexpr int oldEquivalentSensitivityPerHundredSlider = 45;
        constexpr int minMigratedSensitivity = 100;
        constexpr int maxMigratedSensitivity = 200;
        const l_Setting gcaSensitivity = get_setting(SettingsID::GCAInput_Sensitivity);

        if (config_key_exists(gcaSensitivity.Section, gcaSensitivity.Key))
        {
            const int sensitivity = CoreSettingsGetIntValue(SettingsID::GCAInput_Sensitivity);
            if (sensitivity > minMigratedSensitivity)
            {
                const int migratedSensitivity =
                    (((sensitivity - oldEquivalentSensitivityAtSliderZero) * 100) +
                    (oldEquivalentSensitivityPerHundredSlider / 2)) /
                    oldEquivalentSensitivityPerHundredSlider;
                CoreSettingsSetValue(SettingsID::GCAInput_Sensitivity,
                    std::clamp(migratedSensitivity, minMigratedSensitivity, maxMigratedSensitivity));
            }
        }
    }

    // save core version
    CoreSettingsSetValue(SettingsID::GUI_Version, CoreGetVersion());
    CoreSettingsSave();
    return true;
}

CORE_EXPORT bool CoreSettingsSetupDefaults(void)
{
    l_Setting setting;
    bool ret = false;
    bool hasForceUsedSetOnce = CoreSettingsGetBoolValue(SettingsID::Settings_HasForceUsedSetOnce);

    for (int i = 0; i < static_cast<int>(SettingsID::Invalid); i++)
    {
        setting = get_setting((SettingsID)i);

        if (setting.Section.empty())
        {
            continue;
        }

        switch (setting.DefaultValue.index())
        {
            case 1:
            {
                int value = std::get<int>(setting.DefaultValue);
                ret = config_option_default_set(setting.Section, setting.Key, M64TYPE_INT, &value, setting.Description.c_str());
            } break;
            case 2:
            {
                bool value = std::get<bool>(setting.DefaultValue);
                ret = config_option_default_set(setting.Section, setting.Key, M64TYPE_BOOL, &value, setting.Description.c_str());
            } break;
            case 3:
            {
                float value = std::get<float>(setting.DefaultValue);
                ret = config_option_default_set(setting.Section, setting.Key, M64TYPE_FLOAT, &value, setting.Description.c_str());
            } break;
            case 4:
            {
                std::string value = std::get<std::string>(setting.DefaultValue);
                if (new_hotkey_is_taken((SettingsID)i, setting))
                {
                    value.clear();
                }
                if (setting.ForceUseSetAlways ||
                    (setting.ForceUseSetOnce && !hasForceUsedSetOnce))
                {
                    ret = config_option_set(setting.Section, setting.Key, M64TYPE_STRING, const_cast<char*>(value.c_str()));
                }
                else if (!setting.ForceUseSetOnce && !setting.ForceUseSetAlways)
                {
                    ret = config_option_default_set(setting.Section, setting.Key, M64TYPE_STRING, const_cast<char*>(value.c_str()), setting.Description.c_str());
                }
            } break;
            default:
            {
                ret = false;
            } break;
        }

        if (!ret)
        {
            return false;
        }
    }

    if (!hasForceUsedSetOnce)
    {
        CoreSettingsSetValue(SettingsID::Settings_HasForceUsedSetOnce, true);
    }

    return true;
}

CORE_EXPORT bool CoreSettingsSectionExists(std::string section)
{
    return config_section_exists(section);
}

CORE_EXPORT bool CoreSettingsRevertSection(std::string section)
{
    std::string error;
    m64p_error ret;

    if (!m64p::Config.IsHooked())
    {
        return false;
    }

    const std::lock_guard<std::recursive_mutex> lock(l_configMutex);
    ret = m64p::Config.RevertChanges(section.c_str());
    if (ret != M64ERR_SUCCESS)
    {
        error = "CoreSettingsRevertSection m64p::Config.RevertChanges() Failed: ";
        error = m64p::Core.ErrorMessage(ret);
        CoreSetError(error);
    }

    return ret == M64ERR_SUCCESS;
}

CORE_EXPORT bool CoreSettingsDeleteSection(std::string section)
{
    std::string error;
    m64p_error ret;

    if (!m64p::Config.IsHooked())
    {
        return false;
    }

    const std::lock_guard<std::recursive_mutex> lock(l_configMutex);

    if (!config_section_exists(section))
    {
        error = "CoreSettingsDeleteSection Failed: cannot non-existent section!";
        CoreSetError(error);
        return false;
    }

    ret = m64p::Config.DeleteSection(section.c_str());
    if (ret != M64ERR_SUCCESS)
    {
        error = "CoreSettingsDeleteSection m64p::Config.DeleteSection() Failed: ";
        error = m64p::Core.ErrorMessage(ret);
        CoreSetError(error);
    }

    return ret == M64ERR_SUCCESS;
}

CORE_EXPORT bool CoreSettingsKeyExists(std::string section, std::string key)
{
    return config_key_exists(section, key);
}

CORE_EXPORT bool CoreSettingsSetValue(SettingsID settingId, int value)
{
    l_Setting setting = get_setting(settingId);
    return config_option_set(setting.Section, setting.Key, M64TYPE_INT, &value);
}

CORE_EXPORT bool CoreSettingsSetValue(SettingsID settingId, bool value)
{
    l_Setting setting = get_setting(settingId);
    int intValue = value ? 1 : 0;
    return config_option_set(setting.Section, setting.Key, M64TYPE_BOOL, &intValue);
}

CORE_EXPORT bool CoreSettingsSetValue(SettingsID settingId, float value)
{
    l_Setting setting = get_setting(settingId);
    return config_option_set(setting.Section, setting.Key, M64TYPE_FLOAT, &value);
}

CORE_EXPORT bool CoreSettingsSetValue(SettingsID settingId, std::string value)
{
    l_Setting setting = get_setting(settingId);
    return config_option_set(setting.Section, setting.Key, M64TYPE_STRING, const_cast<char*>(value.c_str()));
}

CORE_EXPORT bool CoreSettingsSetValue(SettingsID settingId, std::vector<int> value)
{
    std::string value_str;
    if (!int_list_to_string(value, value_str))
    {
        return false;
    }
    return CoreSettingsSetValue(settingId, value_str);
}

CORE_EXPORT bool CoreSettingsSetValue(SettingsID settingId, std::vector<std::string> value)
{
    std::string value_str;
    if (!string_list_to_string(value, value_str))
    {
        return false;
    }
    return CoreSettingsSetValue(settingId, value_str);
}

CORE_EXPORT bool CoreSettingsSetValue(SettingsID settingId, std::string section, int value)
{
    l_Setting setting = get_setting(settingId);
    return config_option_set(section, setting.Key, M64TYPE_INT, &value);
}

CORE_EXPORT bool CoreSettingsSetValue(SettingsID settingId, std::string section, bool value)
{
    l_Setting setting = get_setting(settingId);
    int intValue = value ? 1 : 0;
    return config_option_set(section, setting.Key, M64TYPE_BOOL, &intValue);
}

CORE_EXPORT bool CoreSettingsSetValue(SettingsID settingId, std::string section, float value)
{
    l_Setting setting = get_setting(settingId);
    return config_option_set(section, setting.Key, M64TYPE_FLOAT, &value);
}

CORE_EXPORT bool CoreSettingsSetValue(SettingsID settingId, std::string section, std::string value)
{
    l_Setting setting = get_setting(settingId);
    return config_option_set(section, setting.Key, M64TYPE_STRING, const_cast<char*>(value.c_str()));
}

CORE_EXPORT bool CoreSettingsSetValue(SettingsID settingId, std::string section, std::vector<int> value)
{
    std::string value_str;
    if (!int_list_to_string(value, value_str))
    {
        return false;
    }
    return CoreSettingsSetValue(settingId, section, value_str);
}

CORE_EXPORT bool CoreSettingsSetValue(SettingsID settingId, std::string section, std::vector<std::string> value)
{
    std::string value_str;
    if (!string_list_to_string(value, value_str))
    {
        return false;
    }
    return CoreSettingsSetValue(settingId, section, value_str);
}

CORE_EXPORT bool CoreSettingsSetValue(std::string section, std::string key, int value)
{
    return config_option_set(section, key, M64TYPE_INT, &value);
}

CORE_EXPORT bool CoreSettingsSetValue(std::string section, std::string key, bool value)
{
    int intValue = value ? 1 : 0;
    return config_option_set(section, key, M64TYPE_BOOL, &intValue);
}

CORE_EXPORT bool CoreSettingsSetValue(std::string section, std::string key, float value)
{
    return config_option_set(section, key, M64TYPE_FLOAT, &value);
}

CORE_EXPORT bool CoreSettingsSetValue(std::string section, std::string key, std::string value)
{
    return config_option_set(section, key, M64TYPE_STRING, const_cast<char*>(value.c_str()));
}

CORE_EXPORT bool CoreSettingsSetValue(std::string section, std::string key, std::vector<int> value)
{
    std::string value_str;
    if (!int_list_to_string(value, value_str))
    {
        return false;
    }
    return CoreSettingsSetValue(section, key, value_str);
}

CORE_EXPORT bool CoreSettingsSetValue(std::string section, std::string key, std::vector<std::string> value)
{
    std::string value_str;
    if (!string_list_to_string(value, value_str))
    {
        return false;
    }
    return CoreSettingsSetValue(section, key, value_str);
}

CORE_EXPORT int CoreSettingsGetDefaultIntValue(SettingsID settingId)
{
    l_Setting setting = get_setting(settingId);
    return std::get<int>(setting.DefaultValue);
}

CORE_EXPORT bool CoreSettingsGetDefaultBoolValue(SettingsID settingId)
{
    l_Setting setting = get_setting(settingId);
    return std::get<bool>(setting.DefaultValue);
}

CORE_EXPORT float CoreSettingsGetDefaultFloatValue(SettingsID settingId)
{
    l_Setting setting = get_setting(settingId);
    return std::get<float>(setting.DefaultValue);
}

CORE_EXPORT std::string CoreSettingsGetDefaultStringValue(SettingsID settingId)
{
    l_Setting setting = get_setting(settingId);
    return std::get<std::string>(setting.DefaultValue);
}

CORE_EXPORT std::vector<int> CoreSettingsGetDefaultIntListValue(SettingsID settingId)
{
    l_Setting setting = get_setting(settingId);
    std::string string = std::get<std::string>(setting.DefaultValue);
    std::vector<int> intList;
    if (!string_to_int_list(string, intList))
    {
        return std::vector<int>();
    }
    return intList;
}

CORE_EXPORT int CoreSettingsGetIntValue(SettingsID settingId)
{
    l_Setting setting = get_setting(settingId);
    int value = setting.DefaultValue.index() == 0 ? 0 : std::get<int>(setting.DefaultValue);
    config_option_get(setting.Section, setting.Key, M64TYPE_INT, &value, sizeof(value));
    return value;
}

CORE_EXPORT bool CoreSettingsGetBoolValue(SettingsID settingId)
{
    l_Setting setting = get_setting(settingId);
    int value = setting.DefaultValue.index() == 0 ? 0 : (std::get<bool>(setting.DefaultValue) ? 1 : 0);
    config_option_get(setting.Section, setting.Key, M64TYPE_BOOL, &value, sizeof(value));
    return value > 0;
}

CORE_EXPORT float CoreSettingsGetFloatValue(SettingsID settingId)
{
    l_Setting setting = get_setting(settingId);
    float value = setting.DefaultValue.index() == 0 ? 0.0f : std::get<float>(setting.DefaultValue);
    config_option_get(setting.Section, setting.Key, M64TYPE_FLOAT, &value, sizeof(value));
    return value;
}

CORE_EXPORT std::string CoreSettingsGetStringValue(SettingsID settingId)
{
    l_Setting setting = get_setting(settingId);
    char value[STR_SIZE] = {0};
    config_option_get(setting.Section, setting.Key, M64TYPE_STRING, value, sizeof(value));
    return std::string(value);
}

CORE_EXPORT std::vector<int> CoreSettingsGetIntListValue(SettingsID settingId)
{
    l_Setting setting = get_setting(settingId);
    return CoreSettingsGetIntListValue(settingId, setting.Section);
}

CORE_EXPORT std::vector<std::string> CoreSettingsGetStringListValue(SettingsID settingId)
{
    l_Setting setting = get_setting(settingId);
    return CoreSettingsGetStringListValue(settingId, setting.Section);
}

CORE_EXPORT int CoreSettingsGetIntValue(SettingsID settingId, std::string section)
{
    l_Setting setting = get_setting(settingId);
    int value = setting.DefaultValue.index() == 0 ? 0 : std::get<int>(setting.DefaultValue);
    config_option_get(section, setting.Key, M64TYPE_INT, &value, sizeof(value));
    return value;
}

CORE_EXPORT bool CoreSettingsGetBoolValue(SettingsID settingId, std::string section)
{
    l_Setting setting = get_setting(settingId);
    int value = setting.DefaultValue.index() == 0 ? 0 : (std::get<bool>(setting.DefaultValue) ? 1 : 0);
    config_option_get(section, setting.Key, M64TYPE_BOOL, &value, sizeof(value));
    return value;
}

CORE_EXPORT float CoreSettingsGetFloatValue(SettingsID settingId, std::string section)
{
    l_Setting setting = get_setting(settingId);
    float value = setting.DefaultValue.index() == 0 ? 0.0f : std::get<float>(setting.DefaultValue);
    config_option_get(section, setting.Key, M64TYPE_FLOAT, &value, sizeof(value));
    return value;
}

CORE_EXPORT std::string CoreSettingsGetStringValue(SettingsID settingId, std::string section)
{
    l_Setting setting = get_setting(settingId);
    char value[STR_SIZE] = {0};
    config_option_get(section, setting.Key, M64TYPE_STRING, value, sizeof(value));
    return std::string(value);
}

CORE_EXPORT std::vector<int> CoreSettingsGetIntListValue(SettingsID settingId, std::string section)
{
    l_Setting setting = get_setting(settingId);
    std::vector<int> value;

    std::string value_str;
    value_str = CoreSettingsGetStringValue(settingId, section);

    if (!string_to_int_list(value_str, value))
    {
        return std::vector<int>();
    }

    return value;
}

CORE_EXPORT std::vector<std::string> CoreSettingsGetStringListValue(SettingsID settingId, std::string section)
{
    l_Setting setting = get_setting(settingId);
    std::vector<std::string> value;

    std::string value_str;
    value_str = CoreSettingsGetStringValue(settingId, section);

    if (!string_to_string_list(value_str, value))
    {
        return std::vector<std::string>();
    }

    return value;
}


CORE_EXPORT int CoreSettingsGetIntValue(std::string section, std::string key, int defaultValue)
{
    int value = defaultValue;
    config_option_get(section, key, M64TYPE_INT, &value, sizeof(value));
    return value;
}

CORE_EXPORT bool CoreSettingsGetBoolValue(std::string section, std::string key, bool defaultValue)
{
    int value = defaultValue;
    config_option_get(section, key, M64TYPE_BOOL, &value, sizeof(value));
    return value;
}

CORE_EXPORT float CoreSettingsGetFloatValue(std::string section, std::string key, float defaultValue)
{
    float value = defaultValue;
    config_option_get(section, key, M64TYPE_FLOAT, &value, sizeof(value));
    return value;
}

CORE_EXPORT std::string CoreSettingsGetStringValue(std::string section, std::string key)
{
    char value[STR_SIZE] = {0};
    config_option_get(section, key, M64TYPE_STRING, value, sizeof(value));
    return std::string(value);
}

CORE_EXPORT std::vector<int> CoreSettingsGetIntListValue(std::string section, std::string key)
{
    std::vector<int> value;

    std::string value_str;
    value_str = CoreSettingsGetStringValue(section, key);

    if (!string_to_int_list(value_str, value))
    {
        return std::vector<int>();
    }

    return value;
}

CORE_EXPORT std::vector<std::string> CoreSettingsGetStringListValue(std::string section, std::string key)
{
    std::vector<std::string> value;

    std::string value_str;
    value_str = CoreSettingsGetStringValue(section, key);

    if (!string_to_string_list(value_str, value))
    {
        return std::vector<std::string>();
    }

    return value;
}
