/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef RMGK_STATELOG_HPP
#define RMGK_STATELOG_HPP

#include <filesystem>

// State checks of a netplay match, for its match report (emulation thread).
// Every 10th frame the machine state is hashed in parts. The hashes of the
// final version of each frame go to a file, and a 32-bit checksum goes to
// GekkoNet, which compares it with the other players':
//   upper 16 bits: the parts where a difference means a desync
//   lower 16 bits: memory, which can differ harmlessly in picture data and with
//     different plugins, 4 bits each for RDRAM, RSP and RDP, devices, saves
//   0: this frame wasn't checked
namespace rmgk_statelog
{
// file: see write_header in rmgk_statelog.cpp for its format.
void begin(const std::filesystem::path& file);
void end();
bool active();

// Whether this frame's save is hashed, so it can't be left out.
bool wants_frame(int frame);
// A late join or port swap starts a new session (epoch), with frame numbers
// from 0 and maybe other players at the ports. Every frame before it is final.
void next_session(int epoch);
// Right after the core wrote the save. The first one starts the first session.
void on_save(int epoch, int frame, const unsigned char* state, unsigned int len, unsigned int* checksum);
// Every frame up to this one is final.
void on_confirmed(int frame);

// GekkoNet saw different checksums for a frame. player: the remote's port.
// True the first time in the match that this is a desync.
bool on_difference(int player, int frame, unsigned int local, unsigned int remote);
// The player at this port is gone, so no check follows that shows whether a
// difference with them stays.
void on_left(int port);
// Two different checksums are equal in the parts where a difference means a desync.
bool only_memory(unsigned int local, unsigned int remote);
} // namespace rmgk_statelog

#endif // RMGK_STATELOG_HPP
