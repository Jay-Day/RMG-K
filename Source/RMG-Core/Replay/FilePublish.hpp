/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef CORE_REPLAY_FILEPUBLISH_HPP
#define CORE_REPLAY_FILEPUBLISH_HPP

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>

namespace rmgk::replay
{
// Outcome of PublishFile(): on success, path holds the published destination and error is empty
// (warning may carry a non-fatal post-publish notice, e.g. a failed temp unlink or dir sync).
struct PublishResult
{
    std::optional<std::filesystem::path> path;
    std::string error;
    std::string warning;
};

// Publishes head followed by optional body at dir/<stem><ext> (or -2, -3, ... on collision)
// via a unique synced temporary file so readers never observe half-written files and concurrent
// writers never overwrite existing recordings. Takes stem and ext as filesystem::path so native
// Unicode paths on Windows do not round-trip through narrow strings.
// Known limit: Windows paths exceeding MAX_PATH without the \\?\ prefix are not supported.
PublishResult PublishFile(
    const std::filesystem::path& dir,
    const std::filesystem::path& stem,
    const std::filesystem::path& ext,
    std::span<const std::uint8_t> head,
    std::span<const std::uint8_t> body = {});
} // namespace rmgk::replay

#endif // CORE_REPLAY_FILEPUBLISH_HPP
