/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "EmulationThread.hpp"

#include <RMG-Core/Emulation.hpp>
#include <RMG-Core/Error.hpp>

#ifdef _WIN32
#include <Windows.h>
#elif defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#else // Linux
#include <QDBusConnection>
#include <QDBusReply>
#endif

using namespace Thread;

#ifdef _WIN32
namespace
{
// Mirrors of the Windows 10+ power throttling structures, so this builds
// with older SDK headers. The functions are looked up at run time.
struct PowerThrottlingState
{
    ULONG Version;
    ULONG ControlMask;
    ULONG StateMask;
};
constexpr ULONG kPowerThrottlingVersion = 1;
constexpr ULONG kThrottleExecutionSpeed = 0x1;
constexpr ULONG kThrottleIgnoreTimerResolution = 0x4;
constexpr int kProcessPowerThrottling = 4; // PROCESS_INFORMATION_CLASS
constexpr int kThreadPowerThrottling = 3;  // THREAD_INFORMATION_CLASS

using SetProcessInformationFn = BOOL (WINAPI *)(HANDLE, int, LPVOID, DWORD);
using SetThreadInformationFn = BOOL (WINAPI *)(HANDLE, int, LPVOID, DWORD);

// A netplay match runs at the pace of its slowest player. Keep this thread
// ahead of ordinary background work, and keep Windows from slowing it down
// (efficiency cores, lower clocks, coarser timers) when the window loses
// focus or the PC runs on battery. Passing false restores the defaults.
void setNetplayScheduling(bool netplay)
{
    SetThreadPriority(GetCurrentThread(), netplay ? THREAD_PRIORITY_ABOVE_NORMAL : THREAD_PRIORITY_NORMAL);

    const HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
    if (kernel32 == nullptr)
    {
        return;
    }

    // A control bit with its state bit clear opts out of that throttling;
    // an empty control mask hands the decision back to Windows.
    const auto setProcessInformation = reinterpret_cast<SetProcessInformationFn>(
        reinterpret_cast<void*>(GetProcAddress(kernel32, "SetProcessInformation")));
    if (setProcessInformation != nullptr)
    {
        PowerThrottlingState state = {kPowerThrottlingVersion,
            netplay ? (kThrottleExecutionSpeed | kThrottleIgnoreTimerResolution) : 0, 0};
        if (!setProcessInformation(GetCurrentProcess(), kProcessPowerThrottling, &state, sizeof(state)) && netplay)
        {
            // Windows versions before 11 don't know the timer resolution bit.
            state.ControlMask = kThrottleExecutionSpeed;
            setProcessInformation(GetCurrentProcess(), kProcessPowerThrottling, &state, sizeof(state));
        }
    }

    const auto setThreadInformation = reinterpret_cast<SetThreadInformationFn>(
        reinterpret_cast<void*>(GetProcAddress(kernel32, "SetThreadInformation")));
    if (setThreadInformation != nullptr)
    {
        PowerThrottlingState state = {kPowerThrottlingVersion, netplay ? kThrottleExecutionSpeed : 0, 0};
        setThreadInformation(GetCurrentThread(), kThreadPowerThrottling, &state, sizeof(state));
    }
}
} // namespace
#endif

EmulationThread::EmulationThread(QObject *parent) : QThread(parent)
{
#ifndef _WIN32
    // on Linux, musl has a too small stack size,
    // causing a crash in mesa when using paraLLEl,
    // so to fix it, set a stack size of 2MiB for
    // the emulation thread
    // see https://github.com/Rosalie241/RMG/issues/219
    this->setStackSize(0x200000);
#endif
}

EmulationThread::~EmulationThread(void)
{
}

void EmulationThread::SetRomFile(QString file)
{
    this->rom = file;
}

void EmulationThread::SetDiskFile(QString file)
{
    this->disk = file;
}

void EmulationThread::SetNetplay(QString address, int port, int player)
{
    this->address = address;
    this->port    = port;
    this->player  = player;
}

void EmulationThread::SetGekkoNetplay(QString remoteAddress, int localPort, int remotePort, int localPlayer, int frameDelay, int predictionWindow)
{
    this->address = "GEKKO|" + remoteAddress + "|" + QString::number(remotePort) + "|" +
        QString::number(frameDelay) + "|" + QString::number(predictionWindow);
    this->port = localPort;
    this->player = localPlayer;
}

void EmulationThread::SetLobbyNetplay(QStringList remotePeers, int localPort, int localPlayer, int frameDelay, int predictionWindow)
{
    // Format: LOBBY|<delay>|<prediction>|<slot>,<ip>,<port>|<slot>,<ip>,<port>...
    // Each entry in remotePeers is already pre-formatted as "<slot>,<ip>,<port>".
    QString built = "LOBBY|" + QString::number(frameDelay) + "|" + QString::number(predictionWindow);
    for (const QString& peer : remotePeers)
    {
        built += "|" + peer;
    }
    this->address = built;
    this->port = localPort;
    this->player = localPlayer;
}

void EmulationThread::run(void)
{
    this->nativeThreadId = reinterpret_cast<quintptr>(QThread::currentThreadId());
    this->inhibitScreensaver();
#ifdef _WIN32
    const bool netplay = !this->address.isEmpty();
    if (netplay)
    {
        setNetplayScheduling(true);
    }
#endif

    emit this->on_Emulation_Started();

    bool ret = CoreStartEmulation(this->rom.toStdU32String(), this->disk.toStdU32String(), 
                                  this->address.toStdString(), this->port, this->player);

#ifdef _WIN32
    if (netplay)
    {
        setNetplayScheduling(false);
    }
#endif
    emit this->on_Emulation_Finished(ret, QString::fromStdString(CoreGetError()));

    this->resetState();
    this->uninhibitScreensaver();
}

void EmulationThread::resetState(void)
{
    this->rom.clear();
    this->disk.clear();
    this->address.clear();
    this->port   = -1;
    this->player = -1;
}

void EmulationThread::inhibitScreensaver(void)
{
#ifdef _WIN32
    SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED);
#elif defined(__APPLE__)
    if (this->powerAssertionId != kIOPMNullAssertionID)
    {
        return;
    }

    IOPMAssertionCreateWithName(kIOPMAssertionTypePreventUserIdleDisplaySleep,
                                kIOPMAssertionLevelOn,
                                CFSTR("RMG-K is running a game"),
                                &this->powerAssertionId);
#else
    this->dbusCookieId = 0;
    this->dbusInterface = new QDBusInterface("org.freedesktop.ScreenSaver", "/org/freedesktop/ScreenSaver", "org.freedesktop.ScreenSaver", QDBusConnection::sessionBus());
    if (!this->dbusInterface->isValid())
    {
        return;
    }

    QDBusReply<uint32_t> dbusReply = this->dbusInterface->call("Inhibit", "RMG", "game");
    if (dbusReply.isValid())
    {
        this->dbusCookieId = dbusReply.value();
    }
#endif
}

void EmulationThread::uninhibitScreensaver(void)
{
#ifdef _WIN32
    SetThreadExecutionState(ES_CONTINUOUS);
#elif defined(__APPLE__)
    if (this->powerAssertionId != kIOPMNullAssertionID)
    {
        IOPMAssertionRelease(this->powerAssertionId);
        this->powerAssertionId = kIOPMNullAssertionID;
    }
#else
    if (this->dbusInterface == nullptr)
    {
        return;
    }

    if (this->dbusCookieId != 0)
    {
        this->dbusInterface->call("UnInhibit", this->dbusCookieId);
    }

    this->dbusInterface->deleteLater();
    this->dbusInterface = nullptr;
#endif
}
