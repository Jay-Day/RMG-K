/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#define INPUT_PLUGIN_API_VERSION 0x020100

#define M64P_PLUGIN_PROTOTYPES 1
#include <RMG-Core/m64p/api/m64p_common.h>
#include <RMG-Core/m64p/api/m64p_plugin.h>
#include <RMG-Core/m64p/api/m64p_custom.h>
#include <RMG-Core/m64p/api/m64p_types.h>

#include <RMG-Core/Settings.hpp>
#include <RMG-Core/Plugins.hpp>
#include <RMG-Core/ReportSchedule.hpp>
#include <libusb.h>

#include "Adapter.hpp"
#include "GCInput.hpp"
#include "ControllerPorts.hpp"
#include "PlayerSettings.hpp"
#include "UserInterface/MainDialog.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <thread>
#include <array>
#include <mutex>
#include <sstream>

//
// Local Defines
//

#define NUM_CONTROLLERS    4
#define GCA_VENDOR_ID  0x057e
#define GCA_PRODUCT_ID 0x0337

#define GCA_ENDPOINT_IN  0x81
#define GCA_ENDPOINT_OUT 0x02

#define GCA_COMMAND_POLL 0x13
#define GCA_COMMAND_RUMBLE 0x11

#define GCA_IS_WAVEBIRD_MASK 1 << 5
#define GCA_IS_WIRED_GC_CONTROLLER_MASK 1 << 4

//
// Local Structures
//

struct SettingsProfile
{
    double DeadzoneValue = 0.09;
    double SensitivityValue = 1.0;

    double TriggerTreshold = 0.5;
    double CButtonTreshold = 0.4;
    bool LeftTriggerAnalog = true;
    bool RightTriggerAnalog = true;

    GCButtonMapping Mapping;
};

//
// Local variables
//

// libusb variables
static bool l_UsbInitialized = false;

// GCA variables
static libusb_device_handle* l_DeviceHandle = nullptr;

// Interrupt endpoint addresses, discovered from the USB descriptor in gca_init().
// Default to the genuine WUP-028 adapter's values; clones / alt-firmware (e.g. the
// HHL GC Pocket / RP2040) present 057e:0337 but enumerate their endpoints at
// different addresses, so we read them from the descriptor rather than assuming.
static uint8_t l_EndpointIn  = GCA_ENDPOINT_IN;
static uint8_t l_EndpointOut = GCA_ENDPOINT_OUT;
static std::atomic<bool> l_PollThreadRunning;
static std::atomic<bool> l_PolledState;
static std::mutex l_ControllerStateMutex;
static std::array<GameCubeAdapterControllerState, 4> l_ControllerState;
static std::thread l_PollThread;
static std::array<SettingsProfile, NUM_CONTROLLERS> l_Settings;
static bool l_LiveConfigOpen = false;

// Maps Control index (0-3) to physical adapter port index (0-3).
// -1 means no controller mapped to this Control slot.
static std::array<int, NUM_CONTROLLERS> l_ControlToPort = {-1, -1, -1, -1};
// The players this plugin reads, one bit each: all of them, unless the
// mixed-types plugin gives some to another plugin.
static std::atomic<int> l_OwnedControllers{0xf};

struct HintRequest
{
    int control;
    std::uint64_t ticket;
    InputPadSample publish;
    std::chrono::steady_clock::time_point expires;
};
static HintRequest l_Hint{}; // protected by l_ControllerStateMutex

// Report schedule (rollback netplay). Every report the adapter sends is a
// timestamp, changed or not: the poll thread fits the interval they arrive on,
// so netplay can wait for a report that's due just after its controller read.
static rmgk::input::ReportScheduleFit l_ReportFit; // poll thread only
static std::mutex l_ReportScheduleMutex;
static rmgk::input::ReportSchedule l_ReportSchedule; // protected by l_ReportScheduleMutex

// Config polling flag (true when config dialog started the poll thread)
static bool l_ConfigPollingStarted = false;

// Rumble (RMG-K): a Rumble Pak a player's GameCube controller stands in for
// (SettingsID::GCAInput_Paks), the core's offline or an online match's. Each
// adapter port's motor as the game last set it; the poll thread sends them
// with the adapter's rumble command (0x11, then a byte per port), so the game
// never waits on USB for it. The motors need the adapter's second USB plug.
static std::array<std::atomic<uint8_t>, NUM_CONTROLLERS> l_RumbleWanted{};
static std::atomic<bool> l_RumbleChanged{false};
static std::array<uint8_t, NUM_CONTROLLERS> l_RumbleSent{}; // poll thread, or with it stopped
static std::array<bool, NUM_CONTROLLERS> l_RumblePak{}; // protected by l_ControllerStateMutex

// mupen64plus debug callback
static void (*l_DebugCallback)(void *, int, const char *) = nullptr;
static void *l_DebugCallContext                           = nullptr;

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
// Internal Functions
//

static bool usb_init(void)
{
    std::string debugMessage;

    int ret = libusb_init(nullptr);
    if (ret != LIBUSB_SUCCESS)
    {
        debugMessage = "usb_init(): failed to initialize libusb: ";
        debugMessage += libusb_error_name(ret);
        PluginDebugMessage(M64MSG_ERROR, debugMessage);
        return false;
    }

    l_UsbInitialized = true;
    return true;
}

static void usb_quit(void)
{
    if (l_UsbInitialized)
    {
        libusb_exit(nullptr);
        l_UsbInitialized = false;
    }
}

static void gca_reset_state(void)
{
    {
        std::lock_guard lock(l_ControllerStateMutex);
        l_ControllerState = {0};
        l_Hint = {};
    }
    std::lock_guard lock(l_ReportScheduleMutex);
    l_ReportSchedule = {};
}

static std::int64_t steady_now_us(void)
{
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

// When the newest report arrived (steady clock microseconds, 0 = none), for
// InputGetPadStateAgeUs: every report is each port's newest state.
static std::atomic<std::int64_t> l_LastReportUs{0};

// Poll thread: one report arrived at arrivedUs.
static void observe_report(std::int64_t arrivedUs)
{
    l_LastReportUs.store(arrivedUs);
    l_ReportFit.Observe(arrivedUs, arrivedUs);
    std::lock_guard lock(l_ReportScheduleMutex);
    l_ReportSchedule = l_ReportFit.Schedule();
}

static void log_report_schedule(void)
{
    const rmgk::input::ReportSchedule& schedule = l_ReportFit.Schedule();
    const rmgk::input::ReportScheduleStats& stats = l_ReportFit.Stats();
    if (stats.observed == 0)
    {
        return;
    }
    std::ostringstream message;
    message << "gca report schedule: locked=" << schedule.locked << " steady=" << schedule.steady
            << " interval_us=" << schedule.periodUs << " fast_interval_us=" << schedule.fastIntervalUs
            << " points=" << schedule.points << " residual_us=" << schedule.residualUs
            << " margin_us=" << schedule.marginUs << " arrival_us_q05/q50/q95=" << stats.q05Us << "/"
            << stats.q50Us << "/" << stats.q95Us << " reports=" << stats.observed << " on_grid=" << stats.onGrid
            << " off_grid=" << stats.offGrid << " late=" << stats.late << " locks=" << stats.locks
            << " unlocks=" << stats.unlocks << " fraction_fixes=" << stats.fractionFixes
            << " unsteady_arrivals_offgrid/late/spread=" << stats.unsteadyOffGrid << "/" << stats.unsteadyLate << "/"
            << stats.unsteadySpread;
    PluginDebugMessage(M64MSG_INFO, message.str());
}

// Read the active config descriptor and pick the interrupt IN/OUT endpoint
// addresses for the claimed interface (interface 0). Logs the full endpoint layout
// so an unexpected adapter (clone / alt-firmware) is visible in the plugin log.
// Leaves the genuine-adapter defaults in place if nothing usable is found.
static void gca_discover_endpoints(void)
{
    l_EndpointIn  = GCA_ENDPOINT_IN;
    l_EndpointOut = GCA_ENDPOINT_OUT;

    libusb_device* dev = libusb_get_device(l_DeviceHandle);
    libusb_config_descriptor* config = nullptr;
    if (dev == nullptr ||
        libusb_get_active_config_descriptor(dev, &config) != LIBUSB_SUCCESS ||
        config == nullptr)
    {
        PluginDebugMessage(M64MSG_WARNING,
            "gca_discover_endpoints(): could not read config descriptor; using default endpoints");
        return;
    }

    bool foundIn  = false;
    bool foundOut = false;
    for (int ifaceIdx = 0; ifaceIdx < config->bNumInterfaces; ifaceIdx++)
    {
        const libusb_interface& iface = config->interface[ifaceIdx];
        for (int alt = 0; alt < iface.num_altsetting; alt++)
        {
            const libusb_interface_descriptor& asd = iface.altsetting[alt];
            for (int ep = 0; ep < asd.bNumEndpoints; ep++)
            {
                const libusb_endpoint_descriptor& epd = asd.endpoint[ep];
                const bool isInterrupt =
                    (epd.bmAttributes & LIBUSB_TRANSFER_TYPE_MASK) == LIBUSB_TRANSFER_TYPE_INTERRUPT;
                const bool isIn =
                    (epd.bEndpointAddress & LIBUSB_ENDPOINT_DIR_MASK) == LIBUSB_ENDPOINT_IN;

                std::ostringstream descMsg;
                descMsg << "gca_discover_endpoints(): iface=" << (int)asd.bInterfaceNumber
                        << " class=0x" << std::hex << (int)asd.bInterfaceClass
                        << " ep_addr=0x" << (int)epd.bEndpointAddress
                        << " attr=0x" << (int)epd.bmAttributes << std::dec
                        << (isInterrupt ? " interrupt" : "")
                        << (isIn ? " IN" : " OUT");
                PluginDebugMessage(M64MSG_INFO, descMsg.str());

                // Only adopt endpoints from the interface we claim (interface 0).
                if (asd.bInterfaceNumber != 0 || !isInterrupt)
                {
                    continue;
                }
                if (isIn)
                {
                    l_EndpointIn = epd.bEndpointAddress;
                    foundIn = true;
                }
                else
                {
                    l_EndpointOut = epd.bEndpointAddress;
                    foundOut = true;
                }
            }
        }
    }
    libusb_free_config_descriptor(config);

    std::ostringstream epMsg;
    epMsg << "gca_discover_endpoints(): using in=0x" << std::hex << (int)l_EndpointIn
          << " out=0x" << (int)l_EndpointOut << std::dec
          << ((foundIn && foundOut) ? " (discovered)" : " (defaults)");
    PluginDebugMessage(M64MSG_INFO, epMsg.str());
}

static bool gca_init(void)
{
    std::string debugMessage;
    int ret;

    // reset state
    gca_reset_state();
    l_PolledState.store(false);
    l_PollThreadRunning.store(true);

    // attempt open device
    l_DeviceHandle = libusb_open_device_with_vid_pid(nullptr, GCA_VENDOR_ID, GCA_PRODUCT_ID);
    if (l_DeviceHandle == nullptr)
    {
        debugMessage = "gca_init(): failed to open adapter!";
        PluginDebugMessage(M64MSG_ERROR, debugMessage);
        return false;
    }

    // according to dolphin, this makes
    // the Nyko-brand adapters work
    libusb_control_transfer(l_DeviceHandle, 0x21, 11, 0x0001, 0, nullptr, 0, 1000);

    // only detach kernel driver when required
    if (libusb_kernel_driver_active(l_DeviceHandle, 0) == 1)
    {
        ret = libusb_detach_kernel_driver(l_DeviceHandle, 0);
        if (ret != LIBUSB_SUCCESS)
        {
            libusb_close(l_DeviceHandle);
            debugMessage = "gca_init(): failed to detach kernel driver: ";
            debugMessage += libusb_error_name(ret);
            PluginDebugMessage(M64MSG_ERROR, debugMessage);
            return false;
        }
    }

    ret = libusb_claim_interface(l_DeviceHandle, 0);
    if (ret != LIBUSB_SUCCESS)
    {
        libusb_close(l_DeviceHandle);
        debugMessage = "gca_init(): failed to claim interface: ";
        debugMessage += libusb_error_name(ret);
        PluginDebugMessage(M64MSG_ERROR, debugMessage);
        return false;
    }

    // Discover the real interrupt endpoint addresses before talking to the adapter.
    // The genuine WUP-028 uses IN 0x81 / OUT 0x02, but alt-firmware adapters (HHL GC
    // Pocket / RP2040) number them differently, which made the hard-coded OUT
    // transfer below fail with LIBUSB_ERROR_NOT_FOUND.
    gca_discover_endpoints();

    // attempt to begin polling
    uint8_t cmd = GCA_COMMAND_POLL;
    ret = libusb_interrupt_transfer(l_DeviceHandle, l_EndpointOut, &cmd, sizeof(cmd), nullptr, 16);
    if (ret != LIBUSB_SUCCESS)
    {
        libusb_release_interface(l_DeviceHandle, 0);
        libusb_close(l_DeviceHandle);
        debugMessage = "gca_init(): failed to send polling cmd: ";
        debugMessage += libusb_error_name(ret);
        PluginDebugMessage(M64MSG_ERROR, debugMessage);
        return false;
    }

    debugMessage = "gca_init(): successfully opened adapter";
    PluginDebugMessage(M64MSG_INFO, debugMessage);
    return true;
}

static void gca_quit(void)
{
    if (l_DeviceHandle != nullptr)
    {
        libusb_release_interface(l_DeviceHandle, 0);
        libusb_close(l_DeviceHandle);
        l_DeviceHandle = nullptr;
    }
}

static BUTTONS map_controller(const GameCubeAdapterControllerState& state, const SettingsProfile& settings);

// A player's motor, for a controller this plugin reads (not another plugin's
// under the mixed-types plugin). False for one it doesn't. It runs only for
// a player whose own choice is a Rumble Pak (load_settings), whatever pak an
// online match gave the seat (a late joiner's is its last player's); off
// always goes, so a choice changed mid-game stops it.
static bool set_rumble(int control, bool on)
{
    int port = -1;
    {
        std::lock_guard lock(l_ControllerStateMutex);
        if (control >= 0 && control < NUM_CONTROLLERS)
        {
            port = l_ControlToPort[control];
            on = on && l_RumblePak[static_cast<size_t>(control)];
        }
    }
    if (port < 0)
    {
        return false;
    }
    l_RumbleWanted[port].store(on ? 1 : 0);
    l_RumbleChanged.store(true);
    return true;
}

// The poll thread, or with it stopped: sends the motors when they changed;
// all of them off with off. A failed send isn't retried until the next change.
static void send_rumble(bool off)
{
    std::array<uint8_t, NUM_CONTROLLERS> wanted{};
    for (int i = 0; i < NUM_CONTROLLERS; i++)
    {
        wanted[i] = off ? 0 : l_RumbleWanted[i].load();
    }
    if (wanted == l_RumbleSent || l_DeviceHandle == nullptr)
    {
        return;
    }
    l_RumbleSent = wanted;
    uint8_t cmd[1 + NUM_CONTROLLERS] = {GCA_COMMAND_RUMBLE, wanted[0], wanted[1], wanted[2], wanted[3]};
    int transferred = 0;
    const int ret = libusb_interrupt_transfer(l_DeviceHandle, l_EndpointOut, cmd, sizeof(cmd), &transferred, 16);
    if (ret != LIBUSB_SUCCESS)
    {
        PluginDebugMessage(M64MSG_WARNING, std::string("send_rumble(): failed to send rumble cmd: ") + libusb_error_name(ret));
    }
}

static void accept_report(const std::array<GameCubeAdapterControllerState, NUM_CONTROLLERS>& state)
{
    HintRequest hint;
    BUTTONS keys;
    {
        std::lock_guard lock(l_ControllerStateMutex);
        l_ControllerState = state;
        if (!l_Hint.publish) return;
        if (std::chrono::steady_clock::now() >= l_Hint.expires) {
            l_Hint = {};
            return;
        }
        hint = l_Hint;
        const int port = l_ControlToPort[hint.control];
        if (port < 0) return;
        keys = map_controller(state[port], l_Settings[hint.control]);
    }
    // Same byte order as rollback_sample_input_value, including signed axes.
    const auto* bytes = reinterpret_cast<const unsigned char*>(&keys.Value);
    const std::uint32_t pad = (std::uint32_t(bytes[0]) << 24) | (std::uint32_t(bytes[1]) << 16)
        | (std::uint32_t(bytes[2]) << 8) | bytes[3];
    hint.publish(hint.ticket, pad);
}

static void gca_poll_thread(void)
{
    uint8_t readBuf[37] = {0};
    int transferred = 0;
    int ret;
    int offset;
    std::array<GameCubeAdapterControllerState, 4> state;
    std::string debugMessage;
    l_ReportFit.Reset();

    while (l_PollThreadRunning.load(std::memory_order_relaxed))
    {
        ret = libusb_interrupt_transfer(l_DeviceHandle, l_EndpointIn, readBuf, sizeof(readBuf), &transferred, 16);
        const std::int64_t arrivedUs = steady_now_us();
        if (ret == LIBUSB_ERROR_NO_DEVICE)
        {
            debugMessage = "gca_poll_thread(): adapter disconnected, stopping polling thread";
            PluginDebugMessage(M64MSG_WARNING, debugMessage);

            // reset state
            gca_reset_state();
            log_report_schedule();

            // ensure that we don't get stuck in InitiateControllers(),
            // because that might be waiting on l_PolledState to be set
            l_PolledState.store(true);
            return;
        }
        else if (ret != LIBUSB_SUCCESS || transferred != sizeof(readBuf))
        {
            debugMessage = "gca_poll_thread(): failed to retrieve input buffer: ";
            debugMessage += libusb_error_name(ret);
            PluginDebugMessage(M64MSG_WARNING, debugMessage);
            continue;
        }

        for (int i = 0; i < NUM_CONTROLLERS; i++)
        {
            offset = (i * 9);
            state[i].Status       = readBuf[offset + 1];
            state[i].Buttons1     = readBuf[offset + 2];
            state[i].Buttons2     = readBuf[offset + 3];
            state[i].LeftStickX   = readBuf[offset + 4];
            state[i].LeftStickY   = readBuf[offset + 5];
            state[i].RightStickX  = readBuf[offset + 6];
            state[i].RightStickY  = readBuf[offset + 7];
            state[i].LeftTrigger  = readBuf[offset + 8];
            state[i].RightTrigger = readBuf[offset + 9];
        }

        accept_report(state);
        observe_report(arrivedUs);

        // A port without a controller has its motor off, so that one
        // plugged in later doesn't start shaking.
        for (int i = 0; i < NUM_CONTROLLERS; i++)
        {
            if ((state[i].Status >> 4) == 0 && l_RumbleWanted[i].load() != 0)
            {
                l_RumbleWanted[i].store(0);
                l_RumbleChanged.store(true);
            }
        }
        if (l_RumbleChanged.exchange(false))
        {
            send_rumble(false);
        }

        l_PolledState.store(true, std::memory_order_relaxed);

        // poll every 1ms
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    log_report_schedule();
}

static void load_settings(void)
{
    const std::array<bool, NUM_CONTROLLERS> portEnabled = {
        CoreSettingsGetBoolValue(SettingsID::GCAInput_Port1Enabled),
        CoreSettingsGetBoolValue(SettingsID::GCAInput_Port2Enabled),
        CoreSettingsGetBoolValue(SettingsID::GCAInput_Port3Enabled),
        CoreSettingsGetBoolValue(SettingsID::GCAInput_Port4Enabled)
    };
    auto controlToPort = ResolveGameCubeControllerPorts(
        CoreSettingsGetIntListValue(SettingsID::GCAInput_ControllerPorts), portEnabled);
    const int owned = l_OwnedControllers.load();
    for (int player = 0; player < NUM_CONTROLLERS; ++player)
        if (!(owned & (1 << player))) controlToPort[static_cast<size_t>(player)] = -1;
    // 2: a Rumble Pak (RMG-Core's CoreNetplayPak), else none
    const std::vector<int> paks = CoreSettingsGetIntListValue(SettingsID::GCAInput_Paks);
    std::array<bool, NUM_CONTROLLERS> rumblePak{};
    for (size_t player = 0; player < rumblePak.size(); ++player)
        rumblePak[player] = player < paks.size() && paks[player] == 2;
    std::array<SettingsProfile, NUM_CONTROLLERS> profiles;
    for (int player = 0; player < NUM_CONTROLLERS; ++player)
    {
        SettingsProfile& settings = profiles[player];
        settings.DeadzoneValue = static_cast<double>(ReadGameCubePlayerInt(SettingsID::GCAInput_Deadzone, player)) / 100.0;
        settings.SensitivityValue = GCASensitivityPercentToScale(ReadGameCubePlayerInt(SettingsID::GCAInput_Sensitivity, player));
        settings.CButtonTreshold = static_cast<double>(ReadGameCubePlayerInt(SettingsID::GCAInput_CButtonTreshold, player)) / 100.0;
        settings.TriggerTreshold = static_cast<double>(ReadGameCubePlayerInt(SettingsID::GCAInput_TriggerTreshold, player)) / 100.0;
        settings.LeftTriggerAnalog = ReadGameCubePlayerBool(SettingsID::GCAInput_LeftTriggerAnalog, player);
        settings.RightTriggerAnalog = ReadGameCubePlayerBool(SettingsID::GCAInput_RightTriggerAnalog, player);

        settings.Mapping.A       = static_cast<GCInput>(ReadGameCubePlayerInt(SettingsID::GCAInput_Map_A, player));
        settings.Mapping.B       = static_cast<GCInput>(ReadGameCubePlayerInt(SettingsID::GCAInput_Map_B, player));
        settings.Mapping.Start   = static_cast<GCInput>(ReadGameCubePlayerInt(SettingsID::GCAInput_Map_Start, player));
        settings.Mapping.Z       = static_cast<GCInput>(ReadGameCubePlayerInt(SettingsID::GCAInput_Map_Z, player));
        settings.Mapping.Z2      = static_cast<GCInput>(ReadGameCubePlayerInt(SettingsID::GCAInput_Map_Z2, player));
        settings.Mapping.L       = static_cast<GCInput>(ReadGameCubePlayerInt(SettingsID::GCAInput_Map_L, player));
        settings.Mapping.R       = static_cast<GCInput>(ReadGameCubePlayerInt(SettingsID::GCAInput_Map_R, player));
        settings.Mapping.DpadUp    = static_cast<GCInput>(ReadGameCubePlayerInt(SettingsID::GCAInput_Map_DpadUp, player));
        settings.Mapping.DpadDown  = static_cast<GCInput>(ReadGameCubePlayerInt(SettingsID::GCAInput_Map_DpadDown, player));
        settings.Mapping.DpadLeft  = static_cast<GCInput>(ReadGameCubePlayerInt(SettingsID::GCAInput_Map_DpadLeft, player));
        settings.Mapping.DpadRight = static_cast<GCInput>(ReadGameCubePlayerInt(SettingsID::GCAInput_Map_DpadRight, player));
        settings.Mapping.CUp     = static_cast<GCInput>(ReadGameCubePlayerInt(SettingsID::GCAInput_Map_CUp, player));
        settings.Mapping.CDown   = static_cast<GCInput>(ReadGameCubePlayerInt(SettingsID::GCAInput_Map_CDown, player));
        settings.Mapping.CLeft   = static_cast<GCInput>(ReadGameCubePlayerInt(SettingsID::GCAInput_Map_CLeft, player));
        settings.Mapping.CRight  = static_cast<GCInput>(ReadGameCubePlayerInt(SettingsID::GCAInput_Map_CRight, player));

        ApplyGCTriggerModes(settings.Mapping, settings.LeftTriggerAnalog, settings.RightTriggerAnalog);
    }

    std::lock_guard lock(l_ControllerStateMutex);
    l_Settings = profiles;
    l_ControlToPort = controlToPort;
    l_RumblePak = rumblePak;
}

static int scale_axis(const double input, const double deadzone, const double n64Max)
{
    const double inputAbs = std::abs(input);

    if (inputAbs <= deadzone)
    {
        return 0;
    }

    const double deadzoneRelation = 1.0 / (1.0 - deadzone);
    const double scaled = (inputAbs - deadzone) * deadzoneRelation * n64Max;

    const double axisMax = std::min(n64Max, static_cast<double>(INT8_MAX));
    const int result = static_cast<int>(std::min(scaled, axisMax));
    return (input >= 0) ? result : -result;
}

//
// Adapter Accessor Functions (for config UI)
//

bool GCA_StartConfigPolling(void)
{
    // If poll thread is already running, nothing to do
    if (l_PollThreadRunning.load())
    {
        return true;
    }

    if (!l_UsbInitialized)
    {
        if (!usb_init())
        {
            return false;
        }
    }

    if (!gca_init())
    {
        return false;
    }

    l_PollThread = std::thread(gca_poll_thread);
    l_ConfigPollingStarted = true;

    // Wait for initial state
    while (!l_PolledState.load())
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    return true;
}

void GCA_StopConfigPolling(void)
{
    if (!l_ConfigPollingStarted)
    {
        return;
    }

    if (l_PollThread.joinable())
    {
        l_PollThreadRunning.store(false);
        l_PollThread.join();
    }

    gca_quit();
    l_ConfigPollingStarted = false;
}

GameCubeAdapterControllerState GCA_GetControllerState(int port)
{
    std::lock_guard<std::mutex> lock(l_ControllerStateMutex);
    return l_ControllerState[port];
}

//
// Basic Plugin Functions
//

EXPORT m64p_error CALL PluginStartup(m64p_dynlib_handle CoreLibHandle, void *Context, void (*DebugCallback)(void *, int, const char *))
{
    // setup debug callback
    l_DebugCallback    = DebugCallback;
    l_DebugCallContext = Context;

    if (!usb_init())
    {
        return M64ERR_SYSTEM_FAIL;
    }

    l_OwnedControllers = 0xf;
    load_settings();
    return M64ERR_SUCCESS;
}

EXPORT m64p_error CALL PluginShutdown(void)
{
    // clear debug callback
    l_DebugCallback    = nullptr;
    l_DebugCallContext = nullptr;

    usb_quit();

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
        *pluginNamePtr = "Rosalie's Mupen GUI - GameCube Adapter Input Plugin";
    }

    if (capabilities != nullptr)
    {
        *capabilities = 0;
    }

    return M64ERR_SUCCESS;
}

//
// Custom Plugin Functions
//

EXPORT m64p_error CALL PluginConfig(void* parent)
{
    UserInterface::MainDialog dialog((QWidget*)parent);
    dialog.exec();

    // re-load settings
    load_settings();

    return M64ERR_SUCCESS;
}

// From the mixed-types plugin: the players this plugin reads, one bit each.
// The others read nothing here and aren't reported present.
extern "C" EXPORT void CALL RMGKInputSetOwnedControllers(int mask)
{
    l_OwnedControllers = mask & 0xf;
    load_settings();
}

extern "C" EXPORT void CALL RMGGameCubeReadControllerState(int port, GameCubeAdapterControllerState& state)
{
    state = port >= 0 && port < NUM_CONTROLLERS ? GCA_GetControllerState(port) : GameCubeAdapterControllerState{};
}

extern "C" EXPORT m64p_error CALL RMGInputConfigureLive(void (*showDialog)(void*), void* context)
{
    if (!showDialog) return M64ERR_INPUT_ASSERT;
    {
        std::lock_guard lock(l_ControllerStateMutex);
        if (l_LiveConfigOpen) return M64ERR_INVALID_STATE;
        l_LiveConfigOpen = true;
        l_Hint = {};
    }

    // Keep the adapter polling so the editor can capture raw input.
    showDialog(context);
    load_settings();

    std::lock_guard lock(l_ControllerStateMutex);
    l_LiveConfigOpen = false;
    return M64ERR_SUCCESS;
}

//
// Input Plugin Functions
//

EXPORT void CALL ControllerCommand(int Control, unsigned char* Command)
{
    // The core's Rumble Pak for a player with one (InitiateControllers)
    // writes its motor at 0xC000.
    if (Command != nullptr && (Command[0] & 0x3f) == 0x23 && Command[2] == 0x03 && Command[3] == 0xc0)
    {
        set_rumble(Control, Command[5] != 0);
    }
}

// RMG-K: an online match's rumble pak (RMG-Core's NetplayControllers.hpp)
// shakes this player's GameCube controller, if they chose one (set_rumble).
extern "C" EXPORT int CALL RMGKInputSetRumble(int control, int on)
{
    return set_rumble(control, on != 0) ? 1 : 0;
}

extern "C" EXPORT void CALL InputArmPadSamples(int control, std::uint64_t ticket, InputPadSample publish)
{
    std::lock_guard lock(l_ControllerStateMutex);
    l_Hint = {};
    if (!l_LiveConfigOpen && control >= 0 && control < NUM_CONTROLLERS && publish)
        l_Hint = {control, ticket, publish, std::chrono::steady_clock::now() + std::chrono::milliseconds(16)};
}

// Rollback netplay asks this once per real frame, from the emulation thread,
// just before its controller read: the adapter's measured report interval, how
// long until its next report is due (negative when it's due but may still be
// on its way), and how long after that it has usually arrived. Returns 1 when
// the schedule is steady enough to wait for that report, otherwise 0.
extern "C" EXPORT int CALL InputGetPadSchedule(int control, int* intervalUs, int* dueInUs, int* marginUs)
{
    if (intervalUs == nullptr || dueInUs == nullptr || marginUs == nullptr)
    {
        return 0;
    }
    *intervalUs = *dueInUs = *marginUs = 0;
    if (control < 0 || control >= NUM_CONTROLLERS || !l_PollThreadRunning.load(std::memory_order_relaxed))
    {
        return 0;
    }
    {
        std::lock_guard lock(l_ControllerStateMutex);
        if (l_LiveConfigOpen || l_ControlToPort[control] < 0)
        {
            return 0;
        }
    }
    rmgk::input::ReportSchedule schedule;
    {
        std::lock_guard lock(l_ReportScheduleMutex);
        schedule = l_ReportSchedule;
    }
    const std::int64_t nowUs = steady_now_us();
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
// in microseconds, the newest report arrived, or -1 when there's none (no
// adapter, or it stopped sending). An atomic read only.
extern "C" EXPORT int CALL InputGetPadStateAgeUs(int control)
{
    if (control < 0 || control >= NUM_CONTROLLERS || !l_PollThreadRunning.load(std::memory_order_relaxed))
    {
        return -1;
    }
    const std::int64_t lastUs = l_LastReportUs.load();
    if (lastUs == 0)
    {
        return -1;
    }
    const std::int64_t ageUs = steady_now_us() - lastUs;
    return ageUs > 1'000'000 ? -1 : static_cast<int>(std::max<std::int64_t>(ageUs, 0));
}

static BUTTONS map_controller(const GameCubeAdapterControllerState& state, const SettingsProfile& settings)
{
    BUTTONS keys{};
    if (!state.Status)
    {
        return keys;
    }

    const GCButtonMapping& map = settings.Mapping;
    const double trigT = settings.TriggerTreshold;
    const double cT = settings.CButtonTreshold;
    const auto inputActive = [&](GCInput input)
    {
        return isGCInputActive(state, input, trigT, cT,
            settings.LeftTriggerAnalog, settings.RightTriggerAnalog);
    };

    keys.A_BUTTON     = inputActive(map.A);
    keys.B_BUTTON     = inputActive(map.B);
    keys.START_BUTTON = inputActive(map.Start);
    keys.Z_TRIG       = inputActive(map.Z) || (map.Z2 != GCInput::None && inputActive(map.Z2));
    keys.L_TRIG       = inputActive(map.L);
    keys.R_TRIG       = inputActive(map.R);
    keys.U_DPAD       = inputActive(map.DpadUp);
    keys.D_DPAD       = inputActive(map.DpadDown);
    keys.L_DPAD       = inputActive(map.DpadLeft);
    keys.R_DPAD       = inputActive(map.DpadRight);
    keys.U_CBUTTON    = inputActive(map.CUp);
    keys.D_CBUTTON    = inputActive(map.CDown);
    keys.L_CBUTTON    = inputActive(map.CLeft);
    keys.R_CBUTTON    = inputActive(map.CRight);

    // Analog stick (not remappable)
    const int8_t x = static_cast<int8_t>(state.LeftStickX + 128);
    const int8_t y = static_cast<int8_t>(state.LeftStickY + 128);

    const double inputX = static_cast<double>(x) / static_cast<double>(INT8_MAX);
    const double inputY = static_cast<double>(y) / static_cast<double>(INT8_MAX);
    const double n64Max = GCA_N64_AXIS_PEAK * settings.SensitivityValue;

    keys.X_AXIS = scale_axis(inputX, settings.DeadzoneValue, n64Max);
    keys.Y_AXIS = scale_axis(inputY, settings.DeadzoneValue, n64Max);
    return keys;
}

EXPORT void CALL GetKeys(int Control, BUTTONS* Keys)
{
    std::lock_guard lock(l_ControllerStateMutex);
    const int port = Control >= 0 && Control < NUM_CONTROLLERS ? l_ControlToPort[Control] : -1;
    *Keys = !l_LiveConfigOpen && port >= 0 ? map_controller(l_ControllerState[port], l_Settings[Control]) : BUTTONS{};
}

EXPORT void CALL InitiateControllers(CONTROL_INFO ControlInfo)
{
    load_settings();

    if (!gca_init())
    {
        return;
    }

    // start polling thread
    l_PollThread = std::thread(gca_poll_thread);

    // wait for initial state to be polled
    while (!l_PolledState.load())
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    // Report controller presence once for the emulated ports. Live settings
    // can change local routing without changing the game's controller setup.
    // A player with a Rumble Pak gets the core's, whose motor writes come to
    // ControllerCommand.
    std::lock_guard lock(l_ControllerStateMutex);
    for (int i = 0; i < NUM_CONTROLLERS; i++)
    {
        const int port = l_ControlToPort[i];

        const bool connectedToAdapter = port >= 0 && l_ControllerState[port].Status & (GCA_IS_WAVEBIRD_MASK | GCA_IS_WIRED_GC_CONTROLLER_MASK);
        ControlInfo.Controls[i].Present = connectedToAdapter ? 1 : 0;
        ControlInfo.Controls[i].Plugin = port >= 0 && l_RumblePak[i] ? PLUGIN_RUMBLE_PAK : PLUGIN_NONE;
    }
}

EXPORT void CALL ReadController(int Control, unsigned char *Command)
{
}

EXPORT int CALL RomOpen(void)
{
    return 1;
}

EXPORT void CALL RomClosed(void)
{
    // wait for polling thread to stop
    if (l_PollThread.joinable())
    {
        l_PollThreadRunning.store(false);
        l_PollThread.join();
    }

    // every motor off before the adapter is let go
    send_rumble(true);
    for (std::atomic<uint8_t>& wanted : l_RumbleWanted)
    {
        wanted.store(0);
    }
    l_RumbleChanged.store(false);
    l_RumbleSent = {};

    gca_quit();
    gca_reset_state();
}

EXPORT void CALL SDL_KeyDown(int keymod, int keysym)
{
}

EXPORT void CALL SDL_KeyUp(int keymod, int keysym)
{
}
