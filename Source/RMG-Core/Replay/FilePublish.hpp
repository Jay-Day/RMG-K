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
