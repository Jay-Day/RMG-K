#ifndef CORE_REPLAY_RMGRFORMAT_HPP
#define CORE_REPLAY_RMGRFORMAT_HPP

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>

namespace rmgk::replay
{
// Container v7 wire constants (docs/RMGR_SPEC.md §3.1).
inline constexpr std::uint8_t kContainerVersion = 7;
inline constexpr std::size_t kHeaderSize = 152;
inline constexpr std::size_t kFileIdSize = 16;
inline constexpr std::size_t kGameFamilySize = 16;
inline constexpr std::size_t kGoodNameSize = 64;
inline constexpr std::size_t kClientNameSize = 32;

static_assert(
    4u + 1u + 2u + 1u + kGameFamilySize + kGoodNameSize + kClientNameSize + 8u + 4u + 4u + kFileIdSize == kHeaderSize,
    "FileHeader field sizes must sum to kHeaderSize");

struct HeaderInfo
{
    std::uint16_t familyVersion = 0;
    std::string gameFamily;
    std::string goodName;
    std::string clientName;
    std::uint64_t recordedAtEpochMillis = 0;
    // Random RFC 4122 version-4 UUID in canonical byte order; identifies this file (§3.1).
    std::array<std::uint8_t, kFileIdSize> fileId{};
};

// Returns a fresh random RFC 4122 version-4 UUID (16 bytes, canonical byte order).
std::array<std::uint8_t, kFileIdSize> GenerateFileId() noexcept;

// Fallback generator used when std::random_device fails; exposed for testing.
std::array<std::uint8_t, kFileIdSize> GenerateFileIdFallback() noexcept;

// Copies sanitized UTF-8 into a NUL-padded fixed-width field, truncating on character boundaries (§7).
void WriteFixedUtf8(std::uint8_t* dest, std::size_t destSize, std::string_view text) noexcept;

// Endian-independent little-endian writer over a caller-owned byte buffer.
// Overflow is sticky: once a write would exceed capacity, Ok() becomes false
// and all subsequent writes are ignored so later fields cannot misalign.
class ByteWriter
{
  public:
    // Constructs a writer targeting [data, data + capacity).
    ByteWriter(std::uint8_t* data, std::size_t capacity) noexcept
        : data_(data), capacity_(data != nullptr ? capacity : 0),
          ok_(data != nullptr || capacity == 0) {}

    // Returns true if no write has overflowed the backing buffer.
    bool Ok() const noexcept { return this->ok_; }

    // Returns the number of bytes written so far.
    std::size_t Written() const noexcept { return this->pos_; }

    // Appends an unsigned or signed byte, little-endian integer, or IEEE-754 float.
    void WriteU8(std::uint8_t v) noexcept { if (this->CanWrite(1u)) { this->data_[this->pos_++] = v; } }
    void WriteS8(std::int8_t v) noexcept { this->WriteU8(static_cast<std::uint8_t>(v)); }
    void WriteU16(std::uint16_t v) noexcept { this->WriteLe(v); }
    void WriteU32(std::uint32_t v) noexcept { this->WriteLe(v); }
    void WriteS32(std::int32_t v) noexcept { this->WriteLe(static_cast<std::uint32_t>(v)); }
    void WriteU64(std::uint64_t v) noexcept { this->WriteLe(v); }
    void WriteF32(float v) noexcept { this->WriteLe(std::bit_cast<std::uint32_t>(v)); }

    // Appends raw bytes, marking overflow if len exceeds remaining space.
    void WriteBytes(const void* src, std::size_t len) noexcept
    {
        if (!this->CanWrite(len)) { return; }
        if (len > 0)
        {
            if (src == nullptr) { this->ok_ = false; return; }
            std::memcpy(this->data_ + this->pos_, src, len);
            this->pos_ += len;
        }
    }

    // Appends count zero bytes, marking overflow if count exceeds remaining space.
    void WriteZeros(std::size_t count) noexcept
    {
        if (!this->CanWrite(count)) { return; }
        if (count > 0)
        {
            std::memset(this->data_ + this->pos_, 0, count);
            this->pos_ += count;
        }
    }

    // Appends a NUL-padded, sanitized UTF-8 string field of exactly fieldSize bytes.
    void WriteFixedUtf8Field(std::size_t fieldSize, std::string_view text) noexcept
    {
        if (!this->CanWrite(fieldSize)) { return; }
        if (fieldSize > 0)
        {
            WriteFixedUtf8(this->data_ + this->pos_, fieldSize, text);
            this->pos_ += fieldSize;
        }
    }

  private:
    bool CanWrite(std::size_t need) noexcept
    {
        // Reject sizes above PTRDIFF_MAX explicitly so both runtime overflow checks and
        // compiler range analysis prove memcpy/memset bounds stay within valid object sizes.
        if (!this->ok_ ||
            need > static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) ||
            need > this->capacity_ - this->pos_)
        {
            this->ok_ = false;
            return false;
        }
        return true;
    }

    template <typename Unsigned>
    void WriteLe(Unsigned v) noexcept
    {
        if (!this->CanWrite(sizeof(Unsigned))) { return; }
        for (std::size_t i = 0; i < sizeof(Unsigned); ++i)
        {
            this->data_[this->pos_++] = static_cast<std::uint8_t>((v >> (i * 8u)) & 0xFFu);
        }
    }

    std::uint8_t* data_ = nullptr;
    std::size_t capacity_ = 0;
    std::size_t pos_ = 0;
    bool ok_ = true;
};

// Serializes the uncompressed 152-byte container v7 file header (§3.1).
std::array<std::uint8_t, kHeaderSize> SerializeHeader(
    const HeaderInfo& info,
    std::uint32_t uncompressedLength,
    std::uint32_t compressedLength) noexcept;
} // namespace rmgk::replay

#endif // CORE_REPLAY_RMGRFORMAT_HPP
