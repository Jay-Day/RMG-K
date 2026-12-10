/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef CORE_REPLAY_RMGRWRITER_HPP
#define CORE_REPLAY_RMGRWRITER_HPP

#include "Replay/EventBuffer.hpp"
#include "Replay/RmgrFormat.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace rmgk::replay
{
// Core event wire sizes and constants (docs/RMGR_SPEC.md §§4-5.0).
inline constexpr std::size_t kPlayerNameSize = 32;
inline constexpr std::size_t kSaveDataHeaderSize = 16;
inline constexpr std::size_t kSaveDataChunkSize = 256;
inline constexpr std::uint16_t kCheatIndexNone = 0xFFFFu;

inline constexpr std::uint16_t kMatchStartPayloadSize = 132;
inline constexpr std::uint16_t kInputFramePayloadSize = 9;
inline constexpr std::uint16_t kMatchEndPayloadSize = 5;
inline constexpr std::uint16_t kSessionSettingsPayloadSize = 16;
inline constexpr std::uint16_t kCheatCodePayloadSize = 14;
inline constexpr std::uint16_t kSaveDataPayloadSize = 272;

static_assert(kSaveDataHeaderSize + kSaveDataChunkSize == kSaveDataPayloadSize,
              "SaveData header + chunk sizes must equal kSaveDataPayloadSize");

// Core event codes present in every .rmgr v6 file (docs/RMGR_SPEC.md §§4, 5.0).
enum class CoreEventCode : std::uint8_t
{
    EventPayloads   = 0x01,
    MatchStart      = 0x02,
    InputFrame      = 0x03,
    MatchEnd        = 0x05,
    SessionSettings = 0x0A,
    CheatCode       = 0x0B,
    SaveData        = 0x0E,
};

// Port slot occupancy written into MatchStart (§4.1).
enum class SlotType : std::uint8_t
{
    Human = 0,
    Cpu   = 1,
    Empty = 2,
};

// Cartridge / Controller Pak save memory kind written into SaveData (§4.6).
enum class SaveKind : std::uint8_t
{
    Eeprom         = 0,
    Sram           = 1,
    FlashRam       = 2,
    ControllerPak0 = 3,
    ControllerPak1 = 4,
    ControllerPak2 = 5,
    ControllerPak3 = 6,
};

struct EventPayloadEntry
{
    std::uint8_t code = 0;
    std::uint16_t size = 0;
};

struct MatchStartData
{
    std::array<std::string, 4> playerNames;
    std::array<SlotType, 4> slotType = {
        SlotType::Empty, SlotType::Empty, SlotType::Empty, SlotType::Empty};
};

struct InputFrameData
{
    std::int32_t frame = 0;
    std::uint8_t port = 0;
    std::uint16_t buttons = 0;
    std::int8_t stickX = 0;
    std::int8_t stickY = 0;
};

struct MatchEndData
{
    std::int32_t finalFrame = 0;
    std::uint8_t endReason = 0;
};

struct SessionSettingsData
{
    std::uint32_t countPerOp = 0;
    std::uint32_t countPerOpDenomPot = 0;
    std::int32_t siDmaDuration = 0;
    std::uint8_t expansionPak = 0;
    std::uint8_t saveType = 0;
    std::uint8_t randomizeInterrupt = 0;
    std::uint8_t saveSource = 0;
};

struct CheatCodeData
{
    std::int32_t frame = 0;
    std::uint16_t cheatIndex = 0;
    std::uint32_t address = 0;
    std::uint32_t value = 0;
};

// Raw save bytes in mupen64plus-core's in-memory layout (SRAM/FlashRAM are
// word-swizzled on little-endian hosts and unswizzled automatically by kind).
struct RawSaveKind
{
    SaveKind kind = SaveKind::Eeprom;
    std::vector<std::uint8_t> bytes;
};

// Serializes container v6 core events and arbitrary family extension events into an EventBuffer.
// All write methods are noexcept: on failure or invalid input, the current event is rolled back
// atomically and Failed() remains true until Reset().
class RmgrWriter
{
  public:
    // Constructs a writer; optional slab allocator hook supports allocation-failure tests.
    explicit RmgrWriter(EventBuffer::SlabAllocator allocator = nullptr) noexcept
        : buffer_(allocator) {}

    // Resets the event buffer and failure state for a new match.
    void Reset() noexcept { this->buffer_.Clear(); }

    // Returns true if any prior write failed.
    bool Failed() const noexcept { return this->buffer_.Failed(); }

    // Writes the mandatory EventPayloads (0x01) table: 6 core events plus validated family extensions.
    bool WriteEventPayloads(std::span<const EventPayloadEntry> extensionEntries) noexcept;

    // Writes a MatchStart (0x02) event.
    bool WriteMatchStart(const MatchStartData& data) noexcept;

    // Writes an InputFrame (0x03) event; returns its payload offset for countdown frame patching.
    std::optional<std::size_t> WriteInputFrame(const InputFrameData& data) noexcept;

    // Writes a MatchEnd (0x05) event.
    bool WriteMatchEnd(const MatchEndData& data) noexcept;

    // Writes a SessionSettings (0x0A) event.
    bool WriteSessionSettings(const SessionSettingsData& data) noexcept;

    // Writes a CheatCode (0x0B) event.
    bool WriteCheatCode(const CheatCodeData& data) noexcept;

    // Writes SaveData (0x0E) chunks in cartridge byte order for one save kind.
    bool WriteSaveData(const RawSaveKind& save, std::int32_t frame = 0) noexcept;

    // Appends an arbitrary 1-byte event code + payload; returns its payload offset, or nullopt on failure.
    std::optional<std::size_t> WriteRawEvent(
        std::uint8_t code, const std::uint8_t* payload, std::size_t size) noexcept;

    // Returns the current event buffer byte length (checkpoint cursor for rollback).
    std::size_t BufferSize() const noexcept { return this->buffer_.Size(); }

    // Truncates the event buffer back to a prior checkpoint size in O(1).
    void TruncateTo(std::size_t size) noexcept { this->buffer_.TruncateTo(size); }

    // Patches a little-endian int32_t at byteOffset inside the event buffer.
    void PatchS32At(std::size_t byteOffset, std::int32_t value) noexcept
    {
        this->buffer_.PatchS32At(byteOffset, value);
    }

    // Copies the buffered event stream into a flat vector.
    std::vector<std::uint8_t> CopyBytes() const { return this->buffer_.CopyToVector(); }

  private:
    EventBuffer buffer_;
};
} // namespace rmgk::replay

#endif // CORE_REPLAY_RMGRWRITER_HPP
