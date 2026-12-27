/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef RMGK_LOGWRITER_HPP
#define RMGK_LOGWRITER_HPP

#include <filesystem>
#include <string>

// Writes log files from a background thread, about once a second. Every call
// but flush() only queues the work, so the caller never waits for the disk.
// Work is done in the order it was queued. A crash loses the last second.
// A file another program holds is tried again until it opens.
namespace rmgk_logwriter
{
// Starts the file over, empty. text: newlines become the platform's.
void create(const std::filesystem::path& path, bool text = true);
// Appends to the file, opening it first if it isn't open.
void append(const std::filesystem::path& path, std::string data, bool text = true);
void close(const std::filesystem::path& path);
// Closes the file and deletes it.
void discard(const std::filesystem::path& path);
// Returns once everything queued before is written, except for files that
// can't be opened. The file at path is tried again for about two seconds.
void flush(const std::filesystem::path& path = {});
} // namespace rmgk_logwriter

#endif // RMGK_LOGWRITER_HPP
