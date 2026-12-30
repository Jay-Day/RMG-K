#define CORE_INTERNAL
#include "GameFixes.hpp"
#include "CachedRomHeaderAndSettings.hpp"
#include "Callback.hpp"
#include "Settings.hpp"
#include "Archive.hpp"
#include "Library.hpp"
#include "String.hpp"
#include "Error.hpp"
#include "File.hpp"

#include "m64p/Api.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <map>

//
// Local Variables
//

namespace
{
constexpr char kSectionMagic[8] = { 'R', 'M', 'G', 'K', 'F', 'I', 'X', '1' };

struct SignatureWord
{
    uint32_t Value;
    uint32_t Mask;
};

// mnPlayersVSUpdateControllerOrders (the decomp's name for it), at 0x8013A2A4
// in the US release, ROM 0x138524:
//
//   for (player = 0; player < 4; player++) {
//       orders[player] = -1;
//       if (list[0] != -1)
//           for (i = 0; list[i] != -1; i++)
//               if (list[i] == player) orders[player] = i;
//   }
//
// The list is gSYControllerDeviceStatuses: the connected controllers' ports
// then -1s, four bytes, right after the u32 count of connected controllers.
// The immediates are masked out (the Japanese release has other addresses),
// and so are the two words Smash Remix replaces with a jump to its own code.
constexpr SignatureWord kControllerScan[] = {
    { 0x3c030000, 0xffff0000 }, // +00 lui   v1, hi(orders)
    { 0x3c050000, 0xffff0000 }, // +04 lui   a1, hi(list)
    { 0x80a50000, 0xffff0000 }, // +08 lb    a1, lo(list)(a1)
    { 0x24630000, 0xffff0000 }, // +0c addiu v1, v1, lo(orders)
    { 0x00001025, 0xffffffff }, // +10 move  v0, zero
    { 0x24090004, 0xffffffff }, // +14 li    t1, 4
    { 0x2408ffff, 0xffffffff }, // +18 li    t0, -1
    { 0xac680000, 0xffffffff }, // +1c sw    t0, 0(v1)
    { 0x1105000c, 0xffffffff }, // +20 beq   t0, a1, +54
    { 0x00002025, 0xffffffff }, // +24 move  a0, zero
    { 0x3c0e0000, 0xffff0000 }, // +28 lui   t6, hi(list)
    { 0x25c60000, 0xffff0000 }, // +2c addiu a2, t6, lo(list)
    { 0x80c70000, 0xffffffff }, // +30 lb    a3, 0(a2)
    { 0x54470003, 0xffffffff }, // +34 bnel  v0, a3, +44
    { 0x80c70001, 0xffffffff }, // +38 lb    a3, 1(a2)
    { 0x00000000, 0x00000000 }, // +3c sw    a0, 0(v1)    (checked below)
    { 0x00000000, 0x00000000 }, // +40 lb    a3, 1(a2)    (checked below)
    { 0x24840001, 0xffffffff }, // +44 addiu a0, a0, 1
    { 0x24c60001, 0xffffffff }, // +48 addiu a2, a2, 1
    { 0x1507fff9, 0xffffffff }, // +4c bne   t0, a3, +34  (on while list[i] != -1)
    { 0x00000000, 0xffffffff }, // +50 nop
    { 0x24420001, 0xffffffff }, // +54 addiu v0, v0, 1
    { 0x1449fff0, 0xffffffff }, // +58 bne   v0, t1, +1c
    { 0x24630004, 0xffffffff }, // +5c addiu v1, v1, 4
    { 0x03e00008, 0xffffffff }, // +60 jr    ra
};
constexpr size_t kControllerScanWords = sizeof(kControllerScan) / sizeof(kControllerScan[0]);

// One word a fix for a single release changes.
struct RomWordPatch
{
    uint32_t Offset;
    uint32_t Word;
    uint32_t Was;
};

#include "GameFixesSmashRemix.inc"

// Smash Remix 2.0.1's header
constexpr uint32_t kSmashRemixCrc1 = 0x34ee4749;
constexpr uint32_t kSmashRemixCrc2 = 0x1833c64c;

// The fixes the next synced session plays with (CoreSetNetplayGameFixes).
std::atomic<uint32_t> l_StagedFixes{0};
// The fixes in the open ROM (CoreApplyGameFixes).
std::vector<CoreAppliedGameFix> l_AppliedFixes;
// Where the open ROM has room for each fix (CoreFindOpenRomGameFixes), and
// whether it's a game that may have any.
std::vector<CoreGameFix> l_OpenRomFixes;
uint32_t l_OpenRomCandidates = 0;

// Reads a ROM image's words in .z64 order, whatever order the file has.
class RomWords
{
public:
    // whole words only: an odd tail byte or two is never code
    RomWords(const void* image, size_t size) : m_Image(static_cast<const unsigned char*>(image)), m_Size(size & ~size_t(3))
    {
        if (m_Image == nullptr || m_Size < 0x40)
        {
            return;
        }
        const unsigned char* head = m_Image;
        if (head[0] == 0x80 && head[1] == 0x37 && head[2] == 0x12 && head[3] == 0x40)
        {
            m_Swap = 0;
            m_Valid = true;
        }
        else if (head[0] == 0x37 && head[1] == 0x80 && head[2] == 0x40 && head[3] == 0x12)
        {
            m_Swap = 1;
            m_Valid = true;
        }
        else if (head[0] == 0x40 && head[1] == 0x12 && head[2] == 0x37 && head[3] == 0x80)
        {
            m_Swap = 3;
            m_Valid = true;
        }
    }

    bool Valid(void) const { return m_Valid; }
    size_t Size(void) const { return m_Size; }

    unsigned char Byte(size_t offset) const
    {
        return m_Image[offset ^ m_Swap];
    }

    uint32_t Word(size_t offset) const
    {
        return (uint32_t(Byte(offset)) << 24) | (uint32_t(Byte(offset + 1)) << 16) |
               (uint32_t(Byte(offset + 2)) << 8) | uint32_t(Byte(offset + 3));
    }

    // what CoreGameFixesForHeader reads of the header
    CoreRomHeader Header(void) const
    {
        CoreRomHeader header{};
        header.CRC1 = Word(0x10);
        header.CRC2 = Word(0x14);
        for (size_t i = 0x3b; i < 0x3f; i++)
        {
            header.GameID.push_back(static_cast<char>(Byte(i)));
        }
        return header;
    }

private:
    const unsigned char* m_Image = nullptr;
    size_t m_Size = 0;
    size_t m_Swap = 0;
    bool m_Valid = false;
};

std::vector<uint8_t> word_bytes(uint32_t word)
{
    return { uint8_t(word >> 24), uint8_t(word >> 16), uint8_t(word >> 8), uint8_t(word) };
}

CoreGameOptionPatch word_patch(uint32_t offset, uint32_t word, uint32_t expect)
{
    CoreGameOptionPatch patch;
    patch.Offset = offset;
    patch.Bytes = word_bytes(word);
    patch.Expect = word_bytes(expect);
    return patch;
}

int32_t sign_extend16(uint32_t immediate)
{
    return static_cast<int16_t>(static_cast<uint16_t>(immediate & 0xffff));
}

// The patches that end the controller scan at the controller count, for the
// copy at `offset`, or none when the code there isn't one this fix knows.
std::vector<CoreGameOptionPatch> controller_scan_patches(const RomWords& rom, size_t offset)
{
    uint32_t words[kControllerScanWords];
    for (size_t i = 0; i < kControllerScanWords; i++)
    {
        words[i] = rom.Word(offset + i * 4);
        if ((words[i] & kControllerScan[i].Mask) != kControllerScan[i].Value)
        {
            return {};
        }
    }

    // +3c/+40: the game's own "orders[player] = i; a3 = list[i + 1]", or
    // Smash Remix's jump to its version of them (and nop), which leaves a1
    // alone and comes back at +44.
    const bool vanilla = words[15] == 0xac640000 && words[16] == 0x80c70001;
    const bool jumpOut = (words[15] >> 26) == 0x02 && words[16] == 0x00000000;
    if (!vanilla && !jumpOut)
    {
        return {};
    }

    // Both loads of the list name the same address, word aligned, and the
    // count right before it is in reach of the same lui.
    const int64_t list = int64_t(words[1] & 0xffff) * 0x10000 + sign_extend16(words[2]);
    const int64_t listAgain = int64_t(words[10] & 0xffff) * 0x10000 + sign_extend16(words[11]);
    const int32_t countLow = sign_extend16(words[2]) - 4;
    if (list != listAgain || (list & 3) != 0 || countLow < -0x8000)
    {
        return {};
    }

    // +08 lw  a1, lo(count)(a1)   a1 = the count, not list[0]
    // +20 beq a1, zero, +54       list[0] is -1 just when the count is 0
    // +4c bne a0, a1, +34         on while i < count, where list[i] is -1
    // With fewer than four controllers each makes the same choice on every
    // pass as the instruction it replaces, so the game runs as before.
    const uint32_t base = static_cast<uint32_t>(offset);
    return {
        word_patch(base + 0x08, 0x8ca50000 | (uint32_t(countLow) & 0xffff), words[2]),
        word_patch(base + 0x20, 0x10a0000c, words[8]),
        word_patch(base + 0x4c, 0x1485fff9, words[19]),
    };
}

// A single release's fix, one patch for each run of words, or none when the ROM
// doesn't have every word it replaces.
template <size_t N>
std::vector<CoreGameOptionPatch> word_patches(const RomWords& rom, const RomWordPatch (&words)[N])
{
    std::vector<CoreGameOptionPatch> patches;
    for (const RomWordPatch& word : words)
    {
        if (word.Offset + 4 > rom.Size() || rom.Word(word.Offset) != word.Was)
        {
            return {};
        }
        CoreGameOptionPatch patch = word_patch(word.Offset, word.Word, word.Was);
        if (!patches.empty() && patches.back().Offset + patches.back().Bytes.size() == word.Offset)
        {
            CoreGameOptionPatch& run = patches.back();
            run.Bytes.insert(run.Bytes.end(), patch.Bytes.begin(), patch.Bytes.end());
            run.Expect.insert(run.Expect.end(), patch.Expect.begin(), patch.Expect.end());
        }
        else
        {
            patches.push_back(std::move(patch));
        }
    }
    return patches;
}

template <size_t N>
void find_release_fix(const RomWords& rom, uint32_t id, const RomWordPatch (&words)[N], std::vector<CoreGameFix>& found)
{
    std::vector<CoreGameOptionPatch> patches = word_patches(rom, words);
    if (!patches.empty())
    {
        found.push_back({ id, words[0].Offset, std::move(patches) });
    }
}

std::string fix_name(uint32_t id)
{
    switch (id)
    {
    case CoreGameFixSmashControllerScan:
        return "Smash 64 VS character select controller scan";
    case CoreGameFixRemixCargoStale:
        return "Smash Remix 2.0.1 DK cargo pick-up staling";
    case CoreGameFixRemixJapanese:
        return "Smash Remix 2.0.1 Japanese characters and rules";
    default:
        return "game fix " + std::to_string(id);
    }
}

std::string hex(uint32_t value)
{
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%X", static_cast<unsigned int>(value));
    return buffer;
}
} // namespace

//
// Exported Functions
//

CORE_EXPORT std::vector<CoreGameFix> CoreFindGameFixes(const void* image, size_t size, uint32_t fixes)
{
    std::vector<CoreGameFix> found;
    const RomWords rom(image, size);
    if (!rom.Valid())
    {
        return found;
    }

    // Only games that may have a fix get searched: opening a ROM to list it
    // comes through here too.
    fixes &= CoreGameFixesForHeader(rom.Header());
    if ((fixes & CoreGameFixSmashControllerScan) != 0)
    {
        const size_t length = kControllerScanWords * 4;
        for (size_t offset = 0; offset + length <= rom.Size(); offset += 4)
        {
            // the first word is the cheap test
            if ((rom.Word(offset) & kControllerScan[0].Mask) != kControllerScan[0].Value)
            {
                continue;
            }
            std::vector<CoreGameOptionPatch> patches = controller_scan_patches(rom, offset);
            if (!patches.empty())
            {
                found.push_back({ CoreGameFixSmashControllerScan, static_cast<uint32_t>(offset), std::move(patches) });
            }
        }
    }
    if ((fixes & CoreGameFixRemixCargoStale) != 0)
    {
        find_release_fix(rom, CoreGameFixRemixCargoStale, kRemixCargoStale, found);
    }
    if ((fixes & CoreGameFixRemixJapanese) != 0)
    {
        find_release_fix(rom, CoreGameFixRemixJapanese, kRemixJapanese, found);
    }
    return found;
}

CORE_EXPORT std::vector<CoreGameFix> CoreFindGameFixes(const std::filesystem::path& rom, uint32_t fixes)
{
    std::vector<char> image;
    const std::string extension = CoreLowerString(rom.has_extension() ? rom.extension().string() : std::string());
    if (extension == ".zip" || extension == ".7z")
    {
        std::filesystem::path extracted;
        bool isDisk = false;
        if (!CoreReadArchiveFile(rom, extracted, isDisk, image) || isDisk)
        {
            return {};
        }
    }
    else if (extension == ".d64" || extension == ".ndd" || !CoreReadFile(rom, image))
    {
        return {};
    }
    return CoreFindGameFixes(image.data(), image.size(), fixes);
}

CORE_EXPORT uint32_t CoreGameFixesForHeader(const CoreRomHeader& header)
{
    // as camera_smooth_rom_supported in Plugins.cpp
    if (header.GameID.size() != 4 || header.GameID.compare(1, 2, "AL") != 0)
    {
        return 0;
    }
    uint32_t fixes = CoreGameFixSmashControllerScan;
    if (header.CRC1 == kSmashRemixCrc1 && header.CRC2 == kSmashRemixCrc2)
    {
        fixes |= CoreGameFixRemixCargoStale | CoreGameFixRemixJapanese;
    }
    return fixes;
}

CORE_EXPORT uint32_t CoreGetGameFixesSetting(void)
{
    return CoreSettingsGetBoolValue(SettingsID::Core_GameFixes) ? CoreGameFixesAll : 0;
}

CORE_EXPORT uint32_t CoreGetHostGameFixes(const std::filesystem::path& rom)
{
    CoreRomHeader header;
    const uint32_t fixes = CoreGetGameFixesSetting();
    if (fixes == 0 || !CoreGetCachedRomHeaderAndSettings(rom, nullptr, &header, nullptr, nullptr))
    {
        return 0;
    }
    return fixes & CoreGameFixesForHeader(header);
}

CORE_EXPORT void CoreSetNetplayGameFixes(uint32_t fixes)
{
    l_StagedFixes = fixes;
}

CORE_EXPORT void CoreClearNetplayGameFixes(void)
{
    l_StagedFixes = 0;
}

CORE_EXPORT uint32_t CoreGetNetplayGameFixes(void)
{
    return l_StagedFixes;
}

CORE_EXPORT std::string CoreSerializeNetplayGameFixes(uint32_t fixes)
{
    std::string out(kSectionMagic, sizeof(kSectionMagic));
    for (int i = 0; i < 4; i++)
    {
        out.push_back(static_cast<char>((fixes >> (i * 8)) & 0xff));
    }
    return out;
}

CORE_EXPORT bool CoreDeserializeNetplayGameFixes(const std::string& in, uint32_t& fixes, bool replay)
{
    fixes = 0;
    if (in.size() != sizeof(kSectionMagic) + 4 || std::memcmp(in.data(), kSectionMagic, sizeof(kSectionMagic)) != 0)
    {
        CoreSetError(replay ? "This replay's game fixes are damaged." : "CoreDeserializeNetplayGameFixes: invalid game fixes");
        return false;
    }
    uint32_t parsed = 0;
    for (int i = 0; i < 4; i++)
    {
        parsed |= uint32_t(static_cast<unsigned char>(in[sizeof(kSectionMagic) + i])) << (i * 8);
    }
    if ((parsed & ~CoreGameFixesAll) != 0)
    {
        CoreSetError(replay ? "This replay was played with a game fix this version of RMG-K doesn't have. Update RMG-K to watch it."
                            : "The host's RMG-K plays this match with a game fix this version doesn't have. Update RMG-K to join it.");
        return false;
    }
    fixes = parsed;
    return true;
}

void CoreFindOpenRomGameFixes(const void* image, size_t size)
{
    l_OpenRomFixes.clear();
    l_OpenRomCandidates = 0;
    const RomWords rom(image, size);
    if (rom.Valid())
    {
        l_OpenRomCandidates = CoreGameFixesForHeader(rom.Header());
        l_OpenRomFixes = CoreFindGameFixes(image, size, CoreGameFixesAll);
    }
}

void CoreApplyGameFixes(bool offline, bool synced)
{
    l_AppliedFixes.clear();

    uint32_t fixes = 0;
    if (offline)
    {
        fixes = CoreGetGameFixesSetting();
    }
    else if (synced)
    {
        fixes = l_StagedFixes;
    }
    fixes &= l_OpenRomCandidates;
    if (fixes == 0 || !m64p::Core.IsHooked())
    {
        return;
    }

    uint32_t applied = 0;
    std::map<uint32_t, std::vector<CoreGameOptionPatch>> appliedPatches;
    for (const CoreGameFix& fix : l_OpenRomFixes)
    {
        if ((fix.Id & fixes) == 0)
        {
            continue;
        }
        std::vector<m64p_rom_patch> patches;
        for (const CoreGameOptionPatch& patch : fix.Patches)
        {
            patches.push_back({ patch.Offset, static_cast<unsigned int>(patch.Bytes.size()), patch.Bytes.data(),
                patch.Expect.data() });
        }
        const uint32_t where = fix.Offset;
        const m64p_error ret = m64p::Core.DoCommand(M64CMD_ROM_PATCH, static_cast<int>(patches.size()), patches.data());
        if (ret == M64ERR_SUCCESS)
        {
            applied |= fix.Id;
            std::vector<CoreGameOptionPatch>& all = appliedPatches[fix.Id];
            all.insert(all.end(), fix.Patches.begin(), fix.Patches.end());
            CoreAddCallbackMessage(CoreDebugMessageType::Info,
                "Game fix on: " + fix_name(fix.Id) + " (ROM " + hex(where) + ")");
        }
        else
        {
            // a game option changed that code: every player has the same
            // options, so the fix is off for all of them
            CoreAddCallbackMessage(CoreDebugMessageType::Warning,
                "Game fix not applied: " + fix_name(fix.Id) + " (ROM " + hex(where) +
                "), the game's code there was changed");
        }
    }

    for (const auto& [id, patches] : appliedPatches)
    {
        l_AppliedFixes.push_back({ id, CoreHashGameOptionPatches(patches, 0) });
    }

    for (uint32_t bit = 1; bit != 0 && bit <= fixes; bit <<= 1)
    {
        if ((fixes & bit) != 0 && (applied & bit) == 0 &&
            std::none_of(l_OpenRomFixes.begin(), l_OpenRomFixes.end(), [bit](const CoreGameFix& fix) { return fix.Id == bit; }))
        {
            CoreAddCallbackMessage(CoreDebugMessageType::Info,
                "Game fix not applied: " + fix_name(bit) + ", the game's code for it isn't in this ROM");
        }
    }
}

std::vector<CoreAppliedGameFix> CoreGetAppliedGameFixes(void)
{
    return l_AppliedFixes;
}
