#ifndef CORE_REPLAY_RDRAMVIEW_HPP
#define CORE_REPLAY_RDRAMVIEW_HPP

#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace rmgk::replay
{
// Non-owning, bounds-checked reader over mupen64plus-core's RDRAM array.
// mupen64plus-core stores RDRAM as host-endian 32-bit words whose values
// match the big-endian N64 words, so sub-word reads extract via bit shifts
// rather than raw byte pointers.
//
// Lifetime and threading: a view returned by CoreGetRdramView() borrows the
// core's live RDRAM buffer and is only valid while emulation is running.
// Callers must fetch a fresh view each frame and read it only on the emulation
// thread (e.g. inside the frame callback); never cache a view across frames or
// pass it to another thread.
class RdramView
{
  public:
    static constexpr std::size_t kMaxRdramBytes = 0x00800000u;

    // Constructs an empty, invalid view.
    RdramView() noexcept = default;

    // Constructs a view over up to 8 MiB of host-endian 32-bit RDRAM words.
    RdramView(const std::uint32_t* words, std::size_t byteSize) noexcept
    {
        if (words == nullptr)
        {
            return;
        }

        if (byteSize > kMaxRdramBytes)
        {
            byteSize = kMaxRdramBytes;
        }
        // Round down to a whole 32-bit word so word-indexed reads stay in bounds.
        byteSize &= ~std::size_t{3};
        if (byteSize == 0)
        {
            return;
        }

        this->words_ = words;
        this->byteSize_ = byteSize;
    }

    // Returns true when this view references a non-empty RDRAM buffer.
    bool IsValid() const noexcept
    {
        return this->words_ != nullptr && this->byteSize_ > 0;
    }

    // Returns the active readable RDRAM size in bytes (multiple of 4, at most 8 MiB).
    std::size_t ByteSize() const noexcept
    {
        return this->byteSize_;
    }

    // Translates a KSEG0 (0x80000000..) or KSEG1 (0xA0000000..) address to an RDRAM byte offset.
    std::optional<std::size_t> TranslateAddress(std::uint32_t address) const noexcept
    {
        if (!this->IsValid())
        {
            return std::nullopt;
        }

        const std::uint32_t segment = address & 0xFF800000u;
        if (segment != 0x80000000u && segment != 0xA0000000u)
        {
            return std::nullopt;
        }

        const std::size_t offset = static_cast<std::size_t>(address & 0x007FFFFFu);
        if (offset >= this->byteSize_)
        {
            return std::nullopt;
        }

        return offset;
    }

    // Reads one byte at a KSEG0/KSEG1 RDRAM address, or std::nullopt if out of bounds.
    std::optional<std::uint8_t> ReadU8(std::uint32_t address) const noexcept
    {
        const auto offset = this->TranslateAddress(address);
        if (!offset.has_value())
        {
            return std::nullopt;
        }

        const std::uint32_t word = this->words_[*offset >> 2];
        const unsigned shift = static_cast<unsigned>((3u - (*offset & 3u)) * 8u);
        return static_cast<std::uint8_t>((word >> shift) & 0xFFu);
    }

    // Reads a 2-byte-aligned big-endian uint16_t at a KSEG0/KSEG1 RDRAM address.
    std::optional<std::uint16_t> ReadU16(std::uint32_t address) const noexcept
    {
        const auto offset = this->TranslateAddress(address);
        if (!offset.has_value() || (*offset & 1u) != 0 || *offset + 2u > this->byteSize_)
        {
            return std::nullopt;
        }

        const std::uint32_t word = this->words_[*offset >> 2];
        const unsigned shift = static_cast<unsigned>((2u - (*offset & 2u)) * 8u);
        return static_cast<std::uint16_t>((word >> shift) & 0xFFFFu);
    }

    // Reads a 4-byte-aligned big-endian uint32_t at a KSEG0/KSEG1 RDRAM address.
    std::optional<std::uint32_t> ReadU32(std::uint32_t address) const noexcept
    {
        const auto offset = this->TranslateAddress(address);
        if (!offset.has_value() || (*offset & 3u) != 0 || *offset + 4u > this->byteSize_)
        {
            return std::nullopt;
        }

        return this->words_[*offset >> 2];
    }

    // Reads a 4-byte-aligned big-endian int32_t at a KSEG0/KSEG1 RDRAM address.
    std::optional<std::int32_t> ReadS32(std::uint32_t address) const noexcept
    {
        const auto value = this->ReadU32(address);
        if (!value.has_value())
        {
            return std::nullopt;
        }

        return static_cast<std::int32_t>(*value);
    }

    // Reads a 4-byte-aligned IEEE-754 float at a KSEG0/KSEG1 RDRAM address.
    std::optional<float> ReadF32(std::uint32_t address) const noexcept
    {
        static_assert(sizeof(float) == sizeof(std::uint32_t));
        const auto bits = this->ReadU32(address);
        if (!bits.has_value())
        {
            return std::nullopt;
        }

        return std::bit_cast<float>(*bits);
    }

  private:
    const std::uint32_t* words_ = nullptr;
    std::size_t byteSize_ = 0;
};

// Returns a live view of emulated N64 RDRAM, or an invalid view when emulation is stopped.
// Must be called on the emulation thread and never cached across frames or threads.
RdramView CoreGetRdramView(void) noexcept;

// Returns a view of RDRAM after emulation has returned from its run loop, when
// CoreGetRdramView() is already empty. The core keeps RDRAM mapped and unchanged until it
// is shut down, so a session that stops mid-match can still read the final game state.
// byteSize is the size a live view reported earlier in the same session; 0 yields an
// invalid view. Same threading rules as CoreGetRdramView().
RdramView CoreGetRdramViewAfterStop(std::size_t byteSize) noexcept;
} // namespace rmgk::replay

#endif // CORE_REPLAY_RDRAMVIEW_HPP
