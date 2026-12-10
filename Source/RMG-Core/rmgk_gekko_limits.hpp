/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef RMGK_GEKKO_LIMITS_HPP
#define RMGK_GEKKO_LIMITS_HPP

// The largest prediction window a session can have. GekkoNet keeps window + 2
// states, so a load goes back at most window + 1 frames before its newest save.
inline constexpr int kGekkoMaxPredictionWindow = 10;

#endif // RMGK_GEKKO_LIMITS_HPP
