#ifndef CORE_REPLAY_RMGRWRITER_HPP
#define CORE_REPLAY_RMGRWRITER_HPP

#include "Replay/EventBuffer.hpp"
#include "Replay/RmgrFormat.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <string>
#include <vector>

namespace rmgk::replay
{
// Core event wire sizes and constants (docs/RMGR_SPEC.md §§4-5.0).
inline constexpr std::size_t kPlayerNameSize = 32;
inline constexpr std::size_t kSaveDataHeaderSize = 16;
inline constexpr std::size_t kSaveDataChunkSize = 256;
inline constexpr std::uint16_t kCheatIndexNone = 0xFFFFu;
inline constexpr std::size_t kPluginIdSize = 32;

// SessionSettings.frameBufferEmulation values (docs/RMGR_SPEC.md §4.4).
inline constexpr std::uint8_t kFbEmulationOff = 0;
inline constexpr std::uint8_t kFbEmulationOn = 1;
inline constexpr std::uint8_t kFbEmulationUnknown = 0xFF;

inline constexpr std::uint16_t kMatchStartPayloadSize = 132;
inline constexpr std::uint16_t kInputFramePayloadSize = 9;
inline constexpr std::uint16_t kMatchEndPayloadSize = 5;
inline constexpr std::uint16_t kSessionSettingsPayloadSize = 81;
inline constexpr std::uint16_t kCheatCodePayloadSize = 14;
inline constexpr std::uint16_t kSaveDataPayloadSize = 272;
inline constexpr std::size_t kRomPatchIdSize = 32;
inline constexpr std::size_t kRomPatchParamSize = 256;
inline constexpr std::uint16_t kRomPatchPayloadSize = 300;

static_assert(kSaveDataHeaderSize + kSaveDataChunkSize == kSaveDataPayloadSize,
              "SaveData header + chunk sizes must equal kSaveDataPayloadSize");

// Core event codes present in every .rmgr v7 file (docs/RMGR_SPEC.md §§4, 5.0).
enum class CoreEventCode : std::uint8_t
{
    EventPayloads   = 0x01,
    MatchStart      = 0x02,
    InputFrame      = 0x03,
    MatchEnd        = 0x05,
    SessionSettings = 0x0A,
    CheatCode       = 0x0B,
    SaveData        = 0x0E,
    RomPatch        = 0x10,
};

// Port slot occupancy written into MatchStart (§4.1).
enum class SlotType : std::uint8_t
{
    Human = 0,
    Cpu   = 1,
    Empty = 2,
};

// Match termination reason written into MatchEnd (§4.3).
enum class MatchEndReason : std::uint8_t
{
    Aborted = 0,
    Normal  = 1,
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

// Non-owning view for zero-allocation MatchStart serialization on the emulation thread.
struct MatchStartView
{
    std::array<std::string_view, 4> playerNames;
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
    MatchEndReason endReason = MatchEndReason::Aborted;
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
    // NUL-padded ASCII plugin ids, see MakePluginId.
    std::array<std::uint8_t, kPluginIdSize> gfxPlugin{};
    std::array<std::uint8_t, kPluginIdSize> rspPlugin{};
    std::uint8_t frameBufferEmulation = kFbEmulationUnknown;
};

// The id recorded for a plugin: its file name without directory (either
// separator) and without a platform extension (.dll, .so, .dylib), so the
// Windows and Linux builds of a plugin give the same id. Cut at 32 bytes,
// NUL-padded. An empty name gives all zeros.
std::array<std::uint8_t, kPluginIdSize> MakePluginId(std::string_view pluginFile) noexcept;

// The frame buffer emulation byte for a plugin's own answer (>0 on, 0 off,
// <0 no such setting or unknown).
std::uint8_t FrameBufferEmulationByte(int pluginValue) noexcept;

struct CheatCodeData
{
    std::int32_t frame = 0;
    std::uint16_t cheatIndex = 0;
    std::uint32_t address = 0;
    std::uint32_t value = 0;
};

// What kind of change to the ROM a RomPatch event names (docs/RMGR_SPEC.md §4.7).
enum class RomPatchKind : std::uint8_t
{
    GameFix    = 1, // fixNumber says which
    GameOption = 2, // id and param say which
};

// Non-owning view of one change made to the ROM before the game booted.
struct RomPatchView
{
    RomPatchKind kind = RomPatchKind::GameFix;
    std::uint64_t hash = 0; // of the patches it made
    std::string_view id;
    std::string_view param;
    std::uint8_t fixNumber = 0;
};

// Raw save bytes in mupen64plus-core's in-memory layout (SRAM/FlashRAM are
// word-swizzled on little-endian hosts and unswizzled automatically by kind).
struct RawSaveKind
{
    SaveKind kind = SaveKind::Eeprom;
    std::vector<std::uint8_t> bytes;
};

// Non-owning view of one raw save memory buffer for zero-allocation SaveData serialization.
struct RawSaveView
{
    SaveKind kind = SaveKind::Eeprom;
    std::span<const std::uint8_t> bytes;
};

// Serializes container v7 core events into an EventBuffer.
// All write methods are noexcept: on allocation or validation failure, the
// current event is rolled back atomically and Failed() remains true until Reset().
class RmgrWriter
{
  public:
    // Detached match stream handed off for off-thread compression; carries hasMatchEnd
    // so the background writer can enforce docs/RMGR_SPEC.md §3.4 (no file without MatchEnd).
    struct DetachedStream
    {
        EventBuffer::DetachedBuffer buffer;
        bool hasMatchEnd = false;
        std::size_t eventPayloadsEndOffset = 0;
        std::size_t matchEndEndOffset = 0;
    };

    // Resets the event buffer and writer state for a new match.
    void Reset() noexcept;

    // Returns true if any prior write failed.
    bool Failed() const noexcept { return this->buffer_.Failed(); }

    // Pre-allocates at least slabCount slabs off the hot path. Worst-case match-open prelude
    // with cartridge save kinds 0-2 (2 KiB EEPROM + 32 KiB SRAM + 128 KiB FlashRAM, ~172 KiB
    // framed, plus ~23 KiB Remix settings) is ~195 KiB and fits in one 256 KiB slab. Controller
    // Pak kinds 3-6 can exceed one slab and may allocate another (amortized slab growth).
    // Detach() empties the slabs, so callers re-reserve one slab after Detach(), not on match open.
    bool ReserveSlabs(std::size_t slabCount) noexcept { return this->buffer_.ReserveSlabs(slabCount); }

    // Writes the mandatory EventPayloads (0x01) table once: 7 core events plus validated family extensions.
    bool WriteEventPayloads(std::span<const EventPayloadEntry> extensionEntries) noexcept;

    // Writes a MatchStart (0x02) event (view overload performs zero heap allocations).
    bool WriteMatchStart(const MatchStartData& data) noexcept;
    bool WriteMatchStartView(const MatchStartView& data) noexcept;

    // Writes an InputFrame (0x03) event; fails if port is outside 0..3.
    bool WriteInputFrame(const InputFrameData& data) noexcept;

    // Writes a MatchEnd (0x05) event.
    bool WriteMatchEnd(const MatchEndData& data) noexcept;

    // Writes a SessionSettings (0x0A) event.
    bool WriteSessionSettings(const SessionSettingsData& data) noexcept;

    // Writes a CheatCode (0x0B) event.
    bool WriteCheatCode(const CheatCodeData& data) noexcept;

    // Writes SaveData (0x0E) chunks in cartridge byte order for one save kind.
    bool WriteSaveData(const RawSaveKind& save, std::int32_t frame = 0) noexcept;
    bool WriteSaveDataView(RawSaveView save, std::int32_t frame = 0) noexcept;

    // Writes a RomPatch (0x10) event; fails if id or param doesn't fit, since a cut one
    // would name another option or stage list.
    bool WriteRomPatch(const RomPatchView& patch) noexcept;

    // Writes one game-family extension event previously declared via WriteEventPayloads.
    // Fails atomically if EventPayloads was not written, code is undeclared/core, or size mismatches.
    bool WriteExtensionEvent(std::uint8_t code, std::span<const std::uint8_t> payload) noexcept;

    // Marks the writer permanently failed until Reset() (used by extension encoders on invalid input).
    void MarkFailed() noexcept { this->buffer_.MarkFailed(); }

    // Current uncompressed byte length of buffered events.
    std::size_t Size() const noexcept { return this->buffer_.Size(); }

    // Rewinds buffered events to newSize in O(1) for rollback, updating MatchEnd and
    // EventPayloads state if truncated past their end offsets. Does not clear Failed().
    void TruncateTo(std::size_t newSize) noexcept;

    // Overwrites a little-endian int32_t at byteOffset (used for deferred countdown renumbering).
    bool PatchS32At(std::size_t byteOffset, std::int32_t value) noexcept
    {
        return this->buffer_.PatchS32At(byteOffset, value);
    }

    // Copies the buffered event stream into a flat vector (off-thread / test-only).
    std::vector<std::uint8_t> CopyBytes() const { return this->buffer_.CopyToVector(); }

    // Moves buffered slabs out in O(1) (noexcept) for off-thread compression;
    // leaves Failed() sticky so callers must Reset() explicitly before reusing after failure.
    DetachedStream Detach() noexcept;

    // Restores a detached stream back into this writer in O(1) without allocating
    // (frees any previously held slabs; use SwapSlabs first if preserving a spare slab).
    void RestoreDetached(
        DetachedStream&& detached, std::span<const EventPayloadEntry> extensionEntries) noexcept;

    // Swaps internal slab storage with a caller-owned pre-reserved spare slab vector and resets
    // writer state in O(1) without heap allocation (rollback deferred finalize / unwind).
    void SwapSlabsAndReset(std::vector<std::unique_ptr<EventBuffer::Slab>>& spareSlabs) noexcept;

  private:
    bool WriteRawEvent(std::uint8_t code, const std::uint8_t* payload, std::size_t size) noexcept;

    EventBuffer buffer_;
    std::array<bool, 256> extensionDeclared_{};
    std::array<std::uint16_t, 256> extensionSizes_{};
    bool eventPayloadsWritten_ = false;
    std::size_t eventPayloadsEndOffset_ = 0;
    bool matchEndWritten_ = false;
    std::size_t matchEndEndOffset_ = 0;
};
} // namespace rmgk::replay

#endif // CORE_REPLAY_RMGRWRITER_HPP
