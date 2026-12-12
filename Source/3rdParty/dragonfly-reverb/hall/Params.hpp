/*
 * Dragonfly Reverb, parameters
 * Copyright (c) 2018 Michael Willis, Rob van den Berg
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 3 of
 * the License, or any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * For a full copy of the GNU General Public License see the LICENSE file.
 */

// From plugins/dragonfly-hall-reverb/DistrhoPluginInfo.h

#ifndef DRAGONFLY_HALL_PARAMS_HPP_INCLUDED
#define DRAGONFLY_HALL_PARAMS_HPP_INCLUDED

namespace DragonflyHall {

enum Parameters
{
    paramDry = 0,
    paramEarly,
    paramLate,
    paramSize,
    paramWidth,
    paramPredelay,
    paramDiffuse,
    paramLowCut,
    paramLowXover,
    paramLowMult,
    paramHighCut,
    paramHighXover,
    paramHighMult,
    paramSpin,
    paramWander,
    paramDecay,
    paramEarlySend,
    paramModulation,
    paramCount
};

// The default preset, "Small Clear Hall"
static const float DEFAULTS[paramCount] = { 80.0, 10.0, 20.0, 24.0, 100.0, 4.0, 90.0, 4.0, 500, 1.30, 7600, 5500, 0.50, 3.3, 15.0, 1.3, 20.0, 15.0 };

}

#endif
