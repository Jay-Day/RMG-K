/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef MUSIC_REVERB_HPP
#define MUSIC_REVERB_HPP

// A reverb for the game's music alone, in place of the game's own: the RSP
// plugin hands over what the music sends to the reverb with the samples to
// play (naudio_mix.c), and what comes out is added to those samples here.

// Whether the music goes to it. From any thread, heard from the next samples on.
void music_reverb_set(bool on);

// Everything else is called on the emulation thread.

// A ROM was opened.
void music_reverb_reset(void);

void music_reverb_set_frequency(unsigned int frequency);

// Samples as they are in RDRAM, and the music send that goes with them, nullptr
// for silence. mono: the game's sound is, so what the reverb makes is too.
// Returns the samples to play, good until the next call: the ones given if
// there's no reverb to add.
const void* music_reverb_process(const void* samples, const void* send, unsigned int length, bool mono);

#endif // MUSIC_REVERB_HPP
