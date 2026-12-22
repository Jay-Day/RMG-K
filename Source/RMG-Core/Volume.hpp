/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef CORE_VOLUME_HPP
#define CORE_VOLUME_HPP

// attempts to retrieve the current volume,
// returns -1 on error. Some audio plugins say 0 while they're muted
int CoreGetVolume(void);

// attempts to set the volume
bool CoreSetVolume(int value);

// attempts to change the audio volume by step percent, from 0 to 100,
// turning it up unmutes the audio first, turning it down leaves it muted
bool CoreChangeVolume(int step);

// attempts to toggle whether the audio is muted
bool CoreToggleMuteVolume(void);

// returns whether the audio is muted (a volume of 0 counts
// with an audio plugin that doesn't tell them apart),
// only meaningful while a game is running
bool CoreIsVolumeMuted(void);

#endif // CORE_VOLUME_HPP