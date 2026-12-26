#ifndef USB_STICK_RANGE_HPP
#define USB_STICK_RANGE_HPP

#include <RMG-Core/Settings.hpp>

#include <algorithm>
#include <cmath>

inline constexpr int USB_STICK_RANGE_MAX = 127;
inline constexpr int USB_STICK_REAL_N64_RANGE = 83;

inline int GetUsbStickRangePercent(int range)
{
    return static_cast<int>(std::lround(range * 100.0 / USB_STICK_RANGE_MAX));
}

inline int LoadUsbStickRange(const std::string& section)
{
    if (CoreSettingsKeyExists(section, "AxisRange"))
    {
        return std::clamp(CoreSettingsGetIntValue(SettingsID::Input_AxisRange, section), 0, USB_STICK_RANGE_MAX);
    }
    if (CoreSettingsKeyExists(section, "Range"))
    {
        // Older profiles stored a percentage and truncated the scaled axis output.
        const int percent = std::clamp(CoreSettingsGetIntValue(SettingsID::Input_Range, section), 0, 100);
        return percent * USB_STICK_RANGE_MAX / 100;
    }
    return USB_STICK_REAL_N64_RANGE;
}

inline int ScaleUsbStickAxis(double input, double deadzone, int range)
{
    const double magnitude = std::min(std::abs(input), 1.0);
    if (magnitude <= deadzone)
    {
        return 0;
    }
    const double travel = (magnitude - deadzone) / (1.0 - deadzone);
    const int output = static_cast<int>(travel * range);
    return input < 0 ? -output : output;
}

#endif // USB_STICK_RANGE_HPP
