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
#include "Screenshot.hpp"
#include "SaveState.hpp"
#include "Callback.hpp"
#include "Library.hpp"
#include "Error.hpp"
#include "rmgk_gekko.hpp"

#include "m64p/Api.hpp"

#include <chrono>
#include <mutex>
#include <string>

//
// Local Variables
//

// During a rollback match: one screenshot at a time, at most one per cooldown.
static constexpr auto kMatchScreenshotCooldown = std::chrono::seconds(2);
// One that never reports back (the game stopped before it was taken) stops
// counting as being saved after this long.
static constexpr auto kScreenshotGiveUp = std::chrono::seconds(10);

static std::mutex l_ScreenshotMutex;
static bool l_ScreenshotInFlight = false;
static bool l_HaveLastScreenshot = false;
static std::chrono::steady_clock::time_point l_LastScreenshot;

//
// Local Functions
//

// Bookkeeping for a screenshot in a rollback match; false when it's turned down.
static bool match_screenshot_allowed(void)
{
    std::unique_lock<std::mutex> lock(l_ScreenshotMutex);
    const auto now = std::chrono::steady_clock::now();
    const bool inFlight = l_ScreenshotInFlight && now - l_LastScreenshot < kScreenshotGiveUp;
    if (inFlight || (l_HaveLastScreenshot && now - l_LastScreenshot < kMatchScreenshotCooldown))
    {
        int secondsLeft = 0;
        if (!inFlight)
        {
            const auto left = std::chrono::ceil<std::chrono::seconds>(
                l_LastScreenshot + kMatchScreenshotCooldown - now).count();
            secondsLeft = left < 1 ? 1 : static_cast<int>(left);
        }
        lock.unlock();
        CoreRefuseNetplayRequest(CoreStateCallbackType::ScreenshotRefused, secondsLeft);
        return false;
    }

    l_ScreenshotInFlight = true;
    l_HaveLastScreenshot = true;
    l_LastScreenshot = now;
    return true;
}

//
// Internal Functions
//

void CoreScreenshotWritten(void)
{
    std::lock_guard<std::mutex> lock(l_ScreenshotMutex);
    l_ScreenshotInFlight = false;
}

//
// Exported Functions
//

CORE_EXPORT bool CoreTakeScreenshot(void)
{
    std::string error;
    m64p_error ret;

    CoreClearNetplayRefusal();

    if (!m64p::Core.IsHooked())
    {
        return false;
    }

    // The core only reads the picture on the emulation thread and writes the
    // PNG in the background, so a screenshot doesn't hold the game up; in a
    // rollback match they're also rationed.
    const bool inMatch = rmgk_gekko::is_netplay_session_active();
    if (inMatch && !match_screenshot_allowed())
    {
        return false;
    }

    ret = m64p::Core.DoCommand(M64CMD_TAKE_NEXT_SCREENSHOT, 0, nullptr);
    if (ret != M64ERR_SUCCESS)
    {
        if (inMatch)
        {
            CoreScreenshotWritten();
        }
        error = "CoreTakeScreenshot M64P::Core.DoCommand(M64CMD_TAKE_NEXT_SCREENSHOT) Failed: ";
        error += m64p::Core.ErrorMessage(ret);
        CoreSetError(error);
    }

    return ret == M64ERR_SUCCESS;
}
