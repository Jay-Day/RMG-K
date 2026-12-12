#define CORE_INTERNAL
#include "StageList.hpp"
#include "Library.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <optional>
#include <set>

//
// Local Variables
//

namespace
{
// Crockford's base32: no I, L, O or U, so a code can't be misread or spell much.
constexpr char kCodeAlphabet[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
// The code, most significant bit first: the version, the Random switch, the
// page count less one; per page its row count less one and per row the
// index of its (start column, length) in kRowShapes; then per stage, in
// match order, its id and a bit for each switch it has (hazards, then
// movement; 1 is off). Then the checksum, and zero bits to a whole
// character. The rows say how many stages there are.
constexpr uint32_t kCodeVersion = 0;
constexpr int kVersionBits = 2;
constexpr int kRandomBits = 1;
constexpr int kPageCountBits = 3;
constexpr int kRowCountBits = 2;
constexpr int kRowBits = 5;
constexpr int kStageBits = 8;
constexpr int kCrcBits = 16;
constexpr int kGroupLength = 4;
// Every row a grid of up to 6 columns can have: by start column, then length.
constexpr int kShapeColumns = 6;
constexpr int kRowShapes = kShapeColumns * (kShapeColumns + 1) / 2;

int row_shape(const CoreStageListRow& row)
{
    int index = 0;
    for (int start = 0; start < row.Start; start++)
        index += kShapeColumns - start;
    return index + row.Length - 1;
}

CoreStageListRow row_of_shape(int index)
{
    int start = 0;
    while (index >= kShapeColumns - start)
        index -= kShapeColumns - start++;
    return { uint8_t(start), uint8_t(index + 1) };
}

// The stage icon file is a quarter of a megabyte; nothing in the file table
// of a ROM the pack fits is near this.
constexpr size_t kMaxFileBytes = 4 * 1024 * 1024;

// A string of '0'/'1': codes are at most a few hundred bits.
using Bits = std::string;

void append_bits(Bits& bits, uint32_t value, int count)
{
    for (int i = count - 1; i >= 0; i--)
        bits.push_back(((value >> i) & 1) ? '1' : '0');
}

uint32_t read_bits(const Bits& bits, size_t at, int count)
{
    uint32_t value = 0;
    for (int i = 0; i < count; i++)
        value = (value << 1) | (bits[at + i] == '1' ? 1u : 0u);
    return value;
}

// CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF, no reflection, no final xor)
// over the salt and then the bits, zero-padded to whole bytes.
uint16_t code_crc(const std::string& salt, const Bits& bits)
{
    uint32_t crc = 0xFFFF;
    const auto feed = [&crc](uint8_t byte) {
        crc ^= uint32_t(byte) << 8;
        for (int i = 0; i < 8; i++)
            crc = ((crc & 0x8000) ? ((crc << 1) ^ 0x1021) : (crc << 1)) & 0xFFFF;
    };
    for (unsigned char c : salt)
        feed(c);
    for (size_t i = 0; i < bits.size(); i += 8)
    {
        uint8_t byte = 0;
        for (size_t k = 0; k < 8; k++)
            byte = uint8_t((byte << 1) | ((i + k < bits.size() && bits[i + k] == '1') ? 1 : 0));
        feed(byte);
    }
    return uint16_t(crc);
}

uint32_t be32(const std::vector<char>& data, size_t at)
{
    const auto* p = reinterpret_cast<const unsigned char*>(data.data()) + at;
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

uint32_t be32(const std::vector<uint8_t>& data, size_t at)
{
    const uint8_t* p = data.data() + at;
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

uint16_t be16(const std::vector<uint8_t>& data, size_t at)
{
    return uint16_t((data[at] << 8) | data[at + 1]);
}

//
// vpk0, the game's compression (a port of syDmaDecodeVpk0 in the original
// game's decompilation): Huffman-coded literals and back references, read
// most significant bit first from big-endian 16-bit words.
//

class Vpk0Reader
{
  public:
    Vpk0Reader(const uint8_t* data, size_t size) : m_data(data), m_size(size)
    {
    }

    bool bits(int count, uint32_t& out)
    {
        while (m_count < count)
        {
            if (m_pos + 2 > m_size)
                return false;
            m_buffer = ((m_buffer << 16) | (uint64_t(m_data[m_pos]) << 8) | m_data[m_pos + 1]) & 0xFFFFFFFFFFFFull;
            m_pos += 2;
            m_count += 16;
        }
        m_count -= count;
        out = uint32_t((m_buffer >> m_count) & ((uint64_t(1) << count) - 1));
        return true;
    }

  private:
    const uint8_t* m_data;
    size_t m_size;
    size_t m_pos = 0;
    uint64_t m_buffer = 0;
    int m_count = 0;
};

struct Vpk0Node
{
    int Left = -1;
    int Right = -1;
    // A leaf's value: how many bits to read next.
    int Value = 0;
};

// Builds a tree into nodes and returns its root, or -1 for an empty one.
bool vpk0_tree(Vpk0Reader& reader, std::vector<Vpk0Node>& nodes, int& root)
{
    std::vector<int> stack;
    for (;;)
    {
        uint32_t bit = 0;
        if (!reader.bits(1, bit))
            return false;
        if (bit == 1)
        {
            if (stack.size() < 2)
                break;
            const int right = stack.back();
            stack.pop_back();
            const int left = stack.back();
            stack.pop_back();
            nodes.push_back({ left, right, 0 });
            stack.push_back(int(nodes.size()) - 1);
        }
        else
        {
            uint32_t value = 0;
            if (!reader.bits(8, value))
                return false;
            nodes.push_back({ -1, -1, int(value) });
            stack.push_back(int(nodes.size()) - 1);
        }
        if (nodes.size() > 4096)
            return false;
    }
    root = stack.empty() ? -1 : stack.front();
    return true;
}

bool vpk0_value(Vpk0Reader& reader, const std::vector<Vpk0Node>& nodes, int root, uint32_t& out)
{
    if (root < 0)
        return false;
    int node = root;
    while (nodes[size_t(node)].Left >= 0)
    {
        uint32_t bit = 0;
        if (!reader.bits(1, bit))
            return false;
        node = bit ? nodes[size_t(node)].Right : nodes[size_t(node)].Left;
    }
    const int width = nodes[size_t(node)].Value;
    if (width > 32)
        return false;
    if (width == 0)
    {
        out = 0;
        return true;
    }
    return reader.bits(width, out);
}

bool vpk0_decode(const uint8_t* data, size_t size, std::vector<uint8_t>& out)
{
    Vpk0Reader reader(data, size);
    uint32_t magic = 0, outSize = 0, method = 0;
    if (size < 9 || std::memcmp(data, "vpk0", 4) != 0 || !reader.bits(32, magic) || !reader.bits(32, outSize) ||
        !reader.bits(8, method) || outSize > kMaxFileBytes)
        return false;
    std::vector<Vpk0Node> nodes;
    int offsets = -1, lengths = -1;
    if (!vpk0_tree(reader, nodes, offsets) || !vpk0_tree(reader, nodes, lengths))
        return false;

    out.clear();
    out.reserve(outSize);
    while (out.size() < outSize)
    {
        uint32_t flag = 0;
        if (!reader.bits(1, flag))
            return false;
        if (flag == 0)
        {
            uint32_t literal = 0;
            if (!reader.bits(8, literal))
                return false;
            out.push_back(uint8_t(literal));
            continue;
        }
        int64_t from = 0;
        uint32_t value = 0;
        if (!vpk0_value(reader, nodes, offsets, value))
            return false;
        if (method != 0)
        {
            uint32_t extra = 0;
            if (value <= 2)
            {
                extra = value + 1;
                if (!vpk0_value(reader, nodes, offsets, value))
                    return false;
            }
            from = int64_t(out.size()) - int64_t(value) * 4 - int64_t(extra) + 8;
        }
        else
        {
            from = int64_t(out.size()) - int64_t(value);
        }
        uint32_t length = 0;
        if (!vpk0_value(reader, nodes, lengths, length))
            return false;
        // Overlapping copies repeat what they just wrote, byte by byte.
        for (uint32_t k = 0; k < length; k++)
        {
            const int64_t at = from + k;
            if (at < 0 || at >= int64_t(out.size()))
                return false;
            out.push_back(out[size_t(at)]);
        }
    }
    out.resize(outSize);
    return true;
}

//
// The game's file table: 12-byte big-endian entries, u32 data offset (bit
// 31: vpk0-compressed) from the end of the table, u16 internal relocation
// chain start, u16 stored size, u16 external chain start, u16 size, the
// sizes and chain starts in 32-bit words (0xFFFF: no chain).
//

struct GameFile
{
    std::vector<uint8_t> Data;
    // Pointer words that point into another file: offset -> file id.
    std::map<uint32_t, uint32_t> Externs;
};

bool load_game_file(const std::vector<char>& rom, const CoreStageListLayout& layout, uint32_t id, GameFile& file)
{
    if (id >= layout.FileCount)
        return false;
    const uint64_t entry = uint64_t(layout.FileTable) + uint64_t(id) * 12;
    const uint64_t dataBase = uint64_t(layout.FileTable) + (uint64_t(layout.FileCount) + 1) * 12;
    if (entry + 12 > rom.size())
        return false;
    const uint32_t word = be32(rom, size_t(entry));
    const auto u16at = [&rom](uint64_t at) {
        return uint16_t((uint8_t(rom[size_t(at)]) << 8) | uint8_t(rom[size_t(at) + 1]));
    };
    const uint16_t externChain = u16at(entry + 8);
    const uint64_t storedBytes = uint64_t(u16at(entry + 6)) * 4;
    const uint64_t sizeBytes = uint64_t(u16at(entry + 10)) * 4;
    const uint64_t start = dataBase + (word & 0x7FFFFFFF);
    if (start + storedBytes > rom.size() || sizeBytes > kMaxFileBytes)
        return false;

    const auto* stored = reinterpret_cast<const uint8_t*>(rom.data()) + start;
    if (word & 0x80000000)
    {
        if (!vpk0_decode(stored, size_t(storedBytes), file.Data))
            return false;
    }
    else
    {
        file.Data.assign(stored, stored + storedBytes);
    }
    if (file.Data.size() != sizeBytes)
        return false;

    // The file ids of the external pointers follow the stored data, in chain order.
    uint64_t idsAt = start + storedBytes;
    std::set<uint32_t> seen;
    for (uint32_t at = externChain; at != 0xFFFF;)
    {
        const uint32_t offset = at * 4;
        if (offset + 4 > file.Data.size() || idsAt + 2 > rom.size() || !seen.insert(offset).second)
            return false;
        file.Externs[offset] = u16at(idsAt);
        idsAt += 2;
        at = be16(file.Data, offset);
    }
    return true;
}

class GameFiles
{
  public:
    GameFiles(const std::vector<char>& rom, const CoreStageListLayout& layout) : m_rom(rom), m_layout(layout)
    {
    }

    const GameFile* file(uint32_t id)
    {
        auto it = m_files.find(id);
        if (it == m_files.end())
        {
            std::optional<GameFile> loaded(std::in_place);
            if (!load_game_file(m_rom, m_layout, id, *loaded))
                loaded.reset();
            it = m_files.emplace(id, std::move(loaded)).first;
        }
        return it->second ? &*it->second : nullptr;
    }

    // Where the pointer word at offset in file id points: the file (the
    // same one, or the one an external pointer names) and the offset in it.
    bool deref(uint32_t id, uint32_t offset, uint32_t& targetFile, uint32_t& target)
    {
        const GameFile* f = file(id);
        if (!f || offset + 4 > f->Data.size())
            return false;
        target = (be32(f->Data, offset) & 0xFFFF) * 4;
        const auto ext = f->Externs.find(offset);
        targetFile = ext != f->Externs.end() ? ext->second : id;
        const GameFile* t = file(targetFile);
        return t && target < t->Data.size();
    }

  private:
    const std::vector<char>& m_rom;
    const CoreStageListLayout& m_layout;
    std::map<uint32_t, std::optional<GameFile>> m_files;
};

uint8_t scale5(uint32_t value)
{
    return uint8_t(value * 255 / 31);
}

// A picture in the game's 16-bit RGBA: 5 bits each of red, green and blue,
// then an alpha bit.
struct GamePicture
{
    int Width = 0;
    int Height = 0;
    std::vector<uint16_t> Texels;
};

CoreStageIcon to_icon(const GamePicture& picture)
{
    CoreStageIcon icon;
    icon.Width = picture.Width;
    icon.Height = picture.Height;
    icon.Rgba.reserve(picture.Texels.size() * 4);
    for (const uint16_t v : picture.Texels)
    {
        icon.Rgba.push_back(scale5((v >> 11) & 31));
        icon.Rgba.push_back(scale5((v >> 6) & 31));
        icon.Rgba.push_back(scale5((v >> 1) & 31));
        icon.Rgba.push_back((v & 1) ? 255 : 0);
    }
    return icon;
}

// A libultra Sprite (0x44 bytes) with 16-bit RGBA bitmaps, which every stage
// icon and background is: width +0x04, height +0x06, attr +0x14, bitmap count
// +0x28, bitmap height +0x2C, format and texel size +0x30/+0x31, Bitmap*
// +0x34. A Bitmap (0x10 bytes): width, image width, buffer pointer at +8, rows
// at +0xC. The bitmaps stack top to bottom, the sprite's bitmap height apart:
// a background's have a row more than that, which the next one covers.
// SP_TEXSHUF in attr: odd rows are stored with their 32-bit words swapped in
// each 64-bit pair, as TMEM wants them, so texel x of an odd row sits at x ^ 2.
bool read_sprite(GameFiles& files, uint32_t fileId, uint32_t at, GamePicture& picture)
{
    const GameFile* f = files.file(fileId);
    if (!f || uint64_t(at) + 0x44 > f->Data.size())
        return false;
    const std::vector<uint8_t>& d = f->Data;
    const uint16_t attr = be16(d, at + 0x14);
    const uint16_t bitmaps = be16(d, at + 0x28);
    const int bitmapHeight = int16_t(be16(d, at + 0x2C));
    const uint8_t format = d[at + 0x30];
    const uint8_t texel = d[at + 0x31];
    if (format != 0 || texel != 2 || bitmaps == 0 || bitmaps > 64)
        return false;
    uint32_t bitmapFile = 0, bitmapAt = 0;
    if (!files.deref(fileId, at + 0x34, bitmapFile, bitmapAt))
        return false;

    picture = {};
    for (uint32_t i = 0; i < bitmaps; i++)
    {
        const GameFile* bf = files.file(bitmapFile);
        const uint32_t entry = bitmapAt + i * 16;
        if (!bf || uint64_t(entry) + 16 > bf->Data.size())
            return false;
        const int width = int16_t(be16(bf->Data, entry));
        const int imageWidth = int16_t(be16(bf->Data, entry + 2));
        const int storedRows = int16_t(be16(bf->Data, entry + 12));
        const int rows = bitmapHeight > 0 ? std::min(storedRows, bitmapHeight) : storedRows;
        uint32_t bufferFile = 0, bufferAt = 0;
        if (width <= 0 || width > 1024 || imageWidth < width || rows <= 0 || picture.Height + rows > 1024 ||
            (picture.Width != 0 && picture.Width != width) || !files.deref(bitmapFile, entry + 8, bufferFile, bufferAt))
            return false;
        const GameFile* buffer = files.file(bufferFile);
        if (!buffer || uint64_t(bufferAt) + uint64_t(rows) * imageWidth * 2 > buffer->Data.size())
            return false;
        picture.Width = width;
        for (int y = 0; y < rows; y++)
        {
            for (int x = 0; x < width; x++)
            {
                const int stored = ((attr & 0x200) && (y & 1)) ? (x ^ 2) : x;
                if (stored >= imageWidth)
                    return false;
                picture.Texels.push_back(be16(buffer->Data, bufferAt + (uint32_t(y) * imageWidth + stored) * 2));
            }
        }
        picture.Height += rows;
    }
    return picture.Width > 0 && picture.Height > 0;
}

// Shrinks a picture to a 40x30 stage icon: each texel is the average of the
// texels it covers, per 5-bit channel and rounded to the nearest, opaque.
// Whole numbers only, so every build makes the same icon.
bool shrink_to_icon(const GamePicture& picture, GamePicture& icon)
{
    constexpr int iconWidth = 40, iconHeight = 30;
    if (picture.Width < iconWidth || picture.Height < iconHeight)
        return false;
    icon = { iconWidth, iconHeight, {} };
    for (int y = 0; y < iconHeight; y++)
    {
        const int top = y * picture.Height / iconHeight, bottom = (y + 1) * picture.Height / iconHeight;
        for (int x = 0; x < iconWidth; x++)
        {
            const int left = x * picture.Width / iconWidth, right = (x + 1) * picture.Width / iconWidth;
            uint32_t red = 0, green = 0, blue = 0;
            for (int sy = top; sy < bottom; sy++)
            {
                for (int sx = left; sx < right; sx++)
                {
                    const uint16_t v = picture.Texels[size_t(sy) * picture.Width + sx];
                    red += (v >> 11) & 31;
                    green += (v >> 6) & 31;
                    blue += (v >> 1) & 31;
                }
            }
            const uint32_t count = uint32_t((bottom - top) * (right - left));
            const auto average = [count](uint32_t sum) { return (sum + count / 2) / count; };
            icon.Texels.push_back(uint16_t((average(red) << 11) | (average(green) << 6) | (average(blue) << 1) | 1));
        }
    }
    return true;
}
} // namespace

//
// Exported Functions
//

CORE_EXPORT const CoreStageListStage* CoreStageListInfo::stage(int id) const
{
    for (const CoreStageListStage& s : Stages)
    {
        if (s.Id == id)
            return &s;
    }
    return nullptr;
}

CORE_EXPORT const CoreStageListPreset* CoreStageListInfo::preset(const std::string& id) const
{
    for (const CoreStageListPreset& p : Presets)
    {
        if (p.Id == id)
            return &p;
    }
    return nullptr;
}

namespace
{
// Moves the grid left (or right) so that its leftmost row starts in column 0.
void shift_to_column0(CoreStageList& list)
{
    int first = -1;
    for (const CoreStageListPage& page : list.Pages)
    {
        for (const CoreStageListRow& row : page)
            first = first < 0 ? row.Start : std::min(first, int(row.Start));
    }
    if (first <= 0)
        return;
    for (CoreStageListPage& page : list.Pages)
    {
        for (CoreStageListRow& row : page)
            row.Start = uint8_t(row.Start - first);
    }
}

// Whether every row of every page shares a column with the row above it
// (Random's cell counts as its row's).
bool rows_touch(const CoreStageList& list)
{
    for (size_t p = 0; p < list.Pages.size(); p++)
    {
        for (size_t r = 1; r < list.Pages[p].size(); r++)
        {
            const CoreStageListRow& above = list.Pages[p][r - 1];
            const CoreStageListRow& row = list.Pages[p][r];
            if (row.Start >= above.Start + CoreStageListInfo::rowCells(list, p, r - 1) ||
                above.Start >= row.Start + CoreStageListInfo::rowCells(list, p, r))
                return false;
        }
    }
    return true;
}

// Moves each row that doesn't share a column with the row above it over by
// the least amount that makes it, top to bottom. A row moved stays within
// the columns the row above it uses, so the grid gets no wider than it was.
void touch_rows(CoreStageList& list)
{
    for (size_t p = 0; p < list.Pages.size(); p++)
    {
        for (size_t r = 1; r < list.Pages[p].size(); r++)
        {
            const CoreStageListRow& above = list.Pages[p][r - 1];
            CoreStageListRow& row = list.Pages[p][r];
            const int aboveEnd = above.Start + CoreStageListInfo::rowCells(list, p, r - 1);
            const int cells = CoreStageListInfo::rowCells(list, p, r);
            if (row.Start + cells <= above.Start)
                row.Start = uint8_t(above.Start - cells + 1);
            else if (row.Start >= aboveEnd)
                row.Start = uint8_t(aboveEnd - 1);
        }
    }
}

// Makes room for Random's cell on every page (CoreStageListSetRandom).
bool fit_random(const CoreStageListInfo& info, CoreStageList& list)
{
    if (info.Columns < 2)
        return false;
    for (size_t p = 0; p < list.Pages.size(); p++)
    {
        CoreStageListRow& bottom = list.Pages[p].back();
        while (bottom.Start > 0 && bottom.Start + bottom.Length + 1 > info.Columns)
            bottom.Start--;
        if (bottom.Start + bottom.Length + 1 <= info.Columns)
            continue;
        // Its last stage starts a row of its own: the stages keep their order.
        bottom.Length--;
        if (int(list.Pages[p].size()) < info.Rows)
            list.Pages[p].push_back({ 0, 1 });
        else
            list.Pages.insert(list.Pages.begin() + std::ptrdiff_t(p) + 1, CoreStageListPage{ { 0, 1 } });
    }
    return int(list.Pages.size()) <= info.MaxPages;
}

// A list as cells, to move a stage around in: per page, per row, its start
// column and the stages' indexes into the list.
struct ModelRow
{
    int Start = 0;
    std::vector<int> Items;
};
using Model = std::vector<std::vector<ModelRow>>;

Model model_of(const CoreStageList& list)
{
    Model model;
    int next = 0;
    for (const CoreStageListPage& page : list.Pages)
    {
        model.emplace_back();
        for (const CoreStageListRow& row : page)
        {
            ModelRow r{ row.Start, {} };
            for (int k = 0; k < row.Length; k++)
                r.Items.push_back(next++);
            model.back().push_back(std::move(r));
        }
    }
    return model;
}

// The list back from a model: its stages in the model's order. Rows can
// start left of column 0 here; the list is moved over.
CoreStageList list_of(const Model& model, const CoreStageList& from)
{
    CoreStageList list;
    list.Random = from.Random;
    int first = 0;
    for (const auto& page : model)
    {
        for (const ModelRow& row : page)
            first = std::min(first, row.Start);
    }
    for (const auto& page : model)
    {
        if (page.empty())
            continue;
        list.Pages.emplace_back();
        for (const ModelRow& row : page)
        {
            for (int index : row.Items)
                list.Stages.push_back(from.Stages[size_t(index)]);
            list.Pages.back().push_back({ uint8_t(row.Start - first), uint8_t(row.Items.size()) });
        }
    }
    return list;
}

// Whether a page of a model has every row sharing a column with the one
// above it, Random's cell counted on the bottom row.
bool model_rows_touch(const std::vector<ModelRow>& rows, bool random)
{
    const auto cells = [&rows, random](size_t r) {
        return int(rows[r].Items.size()) + (random && r + 1 == rows.size() ? 1 : 0);
    };
    for (size_t r = 1; r < rows.size(); r++)
    {
        if (rows[r].Start >= rows[r - 1].Start + cells(r - 1) || rows[r - 1].Start >= rows[r].Start + cells(r))
            return false;
    }
    return true;
}

// How a row closes up when an item leaves it: Ends keeps the rest where it is
// when the item was at either end, and closes the items after it up when it
// was in the middle; FromLeft closes the items before it up instead; Keep
// keeps the row's cells (an item went in elsewhere on the row).
enum class Close
{
    Ends,
    FromLeft,
    Keep,
};

// Takes the item that is value out of the model, its row closing up as close
// says. An empty row and an empty page go.
void take_out(Model& model, int value, Close close = Close::Ends)
{
    for (auto& page : model)
    {
        for (auto row = page.begin(); row != page.end(); ++row)
        {
            const auto at = std::find(row->Items.begin(), row->Items.end(), value);
            if (at == row->Items.end())
                continue;
            if (close == Close::FromLeft || (close == Close::Ends && at == row->Items.begin()))
                row->Start++;
            row->Items.erase(at);
            if (row->Items.empty())
                page.erase(row);
            model.erase(std::remove_if(model.begin(), model.end(), [](const auto& p) { return p.empty(); }), model.end());
            return;
        }
    }
}

// The model's item that a stage being moved leaves in its old cell, so the
// cells keep their places while it goes in at the new one.
constexpr int kMark = -1;

bool has_mark(const ModelRow& row)
{
    return std::find(row.Items.begin(), row.Items.end(), kMark) != row.Items.end();
}

// Puts item (an index into from's stages, the last one for a new stage) in at
// a cell of model, which may have kMark where it was, as CoreStageListMove
// describes; the list it makes, or false where it can't go.
bool drop_in(const CoreStageListInfo& info, const CoreStageList& from, Model model, int item, int page, int row,
             int column, bool between, CoreStageList& out)
{
    if (page < 0 || page > int(model.size()) || row < 0)
        return false;
    if (page == int(model.size()))
    {
        // A new page after the last; not for a stage that's alone on its own
        // page, which would only move that page.
        if (int(model.size()) >= info.MaxPages || row != 0)
            return false;
        for (const auto& p : model)
        {
            if (p.size() == 1 && p[0].Items.size() == 1 && p[0].Items[0] == kMark)
                return false;
        }
        model.emplace_back();
    }
    std::vector<ModelRow>& rows = model[size_t(page)];
    Close close = Close::Ends;
    // The row it goes in may move left to stay within the grid.
    bool fit = false;
    if (row < int(rows.size()))
    {
        ModelRow& r = rows[size_t(row)];
        const int end = r.Start + int(r.Items.size());
        const bool own = has_mark(r);
        if (r.Items.size() == 1 && r.Items[0] == kMark)
        {
            // Its own row, which only it is on: the row goes where it's
            // dropped (between its own edges, nowhere).
            r = { between ? r.Start : column, { item } };
        }
        else if (column >= r.Start && (column < end || (between && column == end)))
        {
            // In front of the stage in column (or after the last): on its own
            // row only the order changes; another row grows to the right.
            r.Items.insert(r.Items.begin() + (column - r.Start), item);
            close = own ? Close::Keep : Close::Ends;
            fit = !own;
        }
        else if (!between && column == r.Start - 1)
        {
            r.Items.insert(r.Items.begin(), item);
            r.Start--;
        }
        else if (!between && column == end)
        {
            // On its own row, the stages left of its old cell close up, so
            // that it lands in the cell it's dropped on.
            r.Items.push_back(item);
            close = own ? Close::FromLeft : Close::Ends;
        }
        else
        {
            return false;
        }
    }
    else if (!between && row == int(rows.size()) && int(rows.size()) < info.Rows)
    {
        rows.push_back({ column, { item } });
    }
    else
    {
        return false;
    }
    take_out(model, kMark, close);
    for (auto& p : model)
    {
        for (size_t r = 0; fit && r < p.size(); r++)
        {
            if (std::find(p[r].Items.begin(), p[r].Items.end(), item) == p[r].Items.end())
                continue;
            // Random's cell is on the page's bottom row only.
            const int cells = int(p[r].Items.size()) + (from.Random && r + 1 == p.size() ? 1 : 0);
            p[r].Start -= std::max(0, p[r].Start + cells - info.Columns);
            fit = false;
        }
    }
    // The row it's dropped on has to share a column with the rows next to it
    // as they are then; the others are moved over to touch again.
    for (const auto& p : model)
    {
        for (size_t r = 0; r < p.size(); r++)
        {
            if (std::find(p[r].Items.begin(), p[r].Items.end(), item) == p[r].Items.end())
                continue;
            const size_t end = std::min(r + 2, p.size());
            const std::vector<ModelRow> around(p.begin() + std::ptrdiff_t(r == 0 ? 0 : r - 1),
                                               p.begin() + std::ptrdiff_t(end));
            // Random's cell is on the page's bottom row only.
            if (!model_rows_touch(around, from.Random && end == p.size()))
                return false;
        }
    }
    CoreStageList next = list_of(model, from);
    touch_rows(next);
    if (CoreNormalizeStageList(info, next) != CoreStageListProblem::None)
        return false;
    out = std::move(next);
    return true;
}
} // namespace

CORE_EXPORT CoreStageListProblem CoreNormalizeStageList(const CoreStageListInfo& info, CoreStageList& list)
{
    if (list.Stages.empty())
        return CoreStageListProblem::Empty;
    if (int(list.Stages.size()) > info.MaxStages)
        return CoreStageListProblem::TooMany;
    std::set<int> seen;
    for (CoreStageListEntry& entry : list.Stages)
    {
        const CoreStageListStage* s = info.stage(entry.Stage);
        if (!s)
            return CoreStageListProblem::UnknownStage;
        if (!seen.insert(entry.Stage).second)
            return CoreStageListProblem::Repeated;
        entry.Mode &= uint8_t((s->Hazards ? CoreStageModeHazardsOff : 0) | (s->Movement ? CoreStageModeMovementOff : 0));
    }

    if (list.Pages.empty() || int(list.Pages.size()) > info.MaxPages)
        return CoreStageListProblem::BadLayout;
    size_t stages = 0;
    for (const CoreStageListPage& page : list.Pages)
    {
        if (page.empty() || int(page.size()) > info.Rows)
            return CoreStageListProblem::BadLayout;
        for (const CoreStageListRow& row : page)
        {
            if (row.Length == 0)
                return CoreStageListProblem::BadLayout;
            stages += row.Length;
        }
    }
    if (stages != list.Stages.size() || !rows_touch(list))
        return CoreStageListProblem::BadLayout;
    shift_to_column0(list);
    for (size_t p = 0; p < list.Pages.size(); p++)
    {
        for (size_t r = 0; r < list.Pages[p].size(); r++)
        {
            if (list.Pages[p][r].Start + CoreStageListInfo::rowCells(list, p, r) > info.Columns)
                return CoreStageListProblem::BadLayout;
        }
    }
    return CoreStageListProblem::None;
}

CORE_EXPORT void CoreStageListGridSize(const CoreStageListInfo& info, const CoreStageList& list, int& columns, int& rows)
{
    (void)info;
    columns = 0;
    rows = 0;
    for (size_t p = 0; p < list.Pages.size(); p++)
    {
        rows = std::max(rows, int(list.Pages[p].size()));
        for (size_t r = 0; r < list.Pages[p].size(); r++)
            columns = std::max(columns, list.Pages[p][r].Start + CoreStageListInfo::rowCells(list, p, r));
    }
}

CORE_EXPORT void CoreStageListPageShift(const CoreStageListInfo& info, const CoreStageList& list, size_t page,
                                        int& halfColumns, int& halfRows)
{
    halfColumns = 0;
    halfRows = 0;
    if (page >= list.Pages.size() || list.Pages[page].empty())
        return;
    int columns = 0, rows = 0;
    CoreStageListGridSize(info, list, columns, rows);
    int left = columns, right = 0;
    for (size_t r = 0; r < list.Pages[page].size(); r++)
    {
        left = std::min(left, int(list.Pages[page][r].Start));
        right = std::max(right, list.Pages[page][r].Start + CoreStageListInfo::rowCells(list, page, r));
    }
    // Half a cell for each free column right of the page more than left of
    // it, and for each free row under it (its rows start at the top).
    halfColumns = (columns - right) - left;
    halfRows = rows - int(list.Pages[page].size());
}

// Adds a stage on a page: in its first row with room for one more, else on a
// new row under its bottom row. False, and the list unchanged, when it's full.
static bool append_on_page(const CoreStageListInfo& info, CoreStageList& list, size_t page,
                           const CoreStageListEntry& entry)
{
    size_t index = 0;
    for (size_t p = 0; p < page; p++)
    {
        for (const CoreStageListRow& row : list.Pages[p])
            index += row.Length;
    }
    // A row grown at either end still shares a column with the rows next to it.
    for (size_t r = 0; r < list.Pages[page].size(); r++)
    {
        CoreStageListRow& row = list.Pages[page][r];
        const int cells = CoreStageListInfo::rowCells(list, page, r) + 1;
        if (row.Start + cells <= info.Columns)
        {
            list.Stages.insert(list.Stages.begin() + std::ptrdiff_t(index + row.Length), entry);
            row.Length++;
            return true;
        }
        if (row.Start > 0 && row.Start - 1 + cells <= info.Columns)
        {
            list.Stages.insert(list.Stages.begin() + std::ptrdiff_t(index), entry);
            row.Start--;
            row.Length++;
            return true;
        }
        index += row.Length;
    }
    if (int(list.Pages[page].size()) >= info.Rows)
        return false;
    list.Stages.insert(list.Stages.begin() + std::ptrdiff_t(index), entry);
    list.Pages[page].push_back({ 0, 1 });
    touch_rows(list);
    return true;
}

CORE_EXPORT bool CoreStageListAppend(const CoreStageListInfo& info, CoreStageList& list, const CoreStageListEntry& entry,
                                     size_t page)
{
    if (int(list.Stages.size()) >= info.MaxStages)
        return false;
    for (size_t p = page; p < list.Pages.size(); p++)
    {
        if (append_on_page(info, list, p, entry))
            return true;
    }
    if (int(list.Pages.size()) < info.MaxPages)
    {
        list.Stages.push_back(entry);
        list.Pages.push_back({ { 0, 1 } });
        return true;
    }
    for (size_t p = 0; p < std::min(page, list.Pages.size()); p++)
    {
        if (append_on_page(info, list, p, entry))
            return true;
    }
    return false;
}

CORE_EXPORT void CoreStageListRemove(const CoreStageListInfo& info, CoreStageList& list, size_t index)
{
    if (index >= list.Stages.size())
        return;
    Model model = model_of(list);
    take_out(model, int(index));
    CoreStageList next = list_of(model, list);
    if (next.Stages.empty())
        next.Random = true;
    else if (next.Random)
        fit_random(info, next);
    touch_rows(next);
    shift_to_column0(next);
    list = std::move(next);
}

CORE_EXPORT bool CoreStageListMove(const CoreStageListInfo& info, CoreStageList& list, size_t index, int page, int row,
                                   int column, bool between)
{
    if (index >= list.Stages.size())
        return false;
    Model model = model_of(list);
    for (auto& p : model)
    {
        for (ModelRow& r : p)
            std::replace(r.Items.begin(), r.Items.end(), int(index), kMark);
    }
    CoreStageList next;
    if (!drop_in(info, list, std::move(model), int(index), page, row, column, between, next))
        return false;
    list = std::move(next);
    return true;
}

CORE_EXPORT bool CoreStageListInsert(const CoreStageListInfo& info, CoreStageList& list, const CoreStageListEntry& entry,
                                     int page, int row, int column, bool between)
{
    if (int(list.Stages.size()) >= info.MaxStages)
        return false;
    for (const CoreStageListEntry& e : list.Stages)
    {
        if (e.Stage == entry.Stage)
            return false;
    }
    CoreStageList from = list;
    from.Stages.push_back(entry);
    CoreStageList next;
    if (list.Pages.empty())
    {
        // The first stage: the row is wherever it's dropped.
        if (page != 0 || row != 0 || between)
            return false;
        next = from;
        next.Pages.push_back({ { uint8_t(std::max(column, 0)), 1 } });
        if (CoreNormalizeStageList(info, next) != CoreStageListProblem::None)
            return false;
    }
    else if (!drop_in(info, from, model_of(list), int(list.Stages.size()), page, row, column, between, next))
    {
        return false;
    }
    list = std::move(next);
    return true;
}

CORE_EXPORT bool CoreStageListSwap(CoreStageList& list, size_t first, size_t second)
{
    if (first >= list.Stages.size() || second >= list.Stages.size() || first == second)
        return false;
    std::swap(list.Stages[first], list.Stages[second]);
    return true;
}

CORE_EXPORT bool CoreStageListReplace(const CoreStageListInfo& info, CoreStageList& list, size_t index,
                                      const CoreStageListEntry& entry)
{
    if (index >= list.Stages.size())
        return false;
    for (const CoreStageListEntry& e : list.Stages)
    {
        if (e.Stage == entry.Stage)
            return false;
    }
    CoreStageList next = list;
    next.Stages[index] = entry;
    if (CoreNormalizeStageList(info, next) != CoreStageListProblem::None)
        return false;
    list = std::move(next);
    return true;
}

CORE_EXPORT bool CoreStageListSetRandom(const CoreStageListInfo& info, CoreStageList& list, bool on)
{
    CoreStageList next = list;
    next.Random = on;
    if (on && !next.Pages.empty() && !fit_random(info, next))
        return false;
    touch_rows(next);
    shift_to_column0(next);
    list = std::move(next);
    return true;
}

CORE_EXPORT bool CoreStageListCenter(const CoreStageListInfo& info, CoreStageList& list)
{
    // The widest row's width: rows that don't line up make the grid wider
    // than that, and centred, they don't.
    int columns = 0;
    for (size_t p = 0; p < list.Pages.size(); p++)
    {
        for (size_t r = 0; r < list.Pages[p].size(); r++)
            columns = std::max(columns, CoreStageListInfo::rowCells(list, p, r));
    }
    CoreStageList next = list;
    for (size_t p = 0; p < next.Pages.size(); p++)
    {
        for (size_t r = 0; r < next.Pages[p].size(); r++)
            next.Pages[p][r].Start = uint8_t((columns - CoreStageListInfo::rowCells(next, p, r)) / 2);
    }
    // Every row then holds the column left of the middle (or the middle),
    // so the rows still share a column.
    if (next == list || CoreNormalizeStageList(info, next) != CoreStageListProblem::None)
        return false;
    list = std::move(next);
    return true;
}

// The bits a stage's mode takes in a code: one per switch it has.
static void append_mode(Bits& bits, const CoreStageListStage& stage, uint8_t mode)
{
    if (stage.Hazards)
        append_bits(bits, (mode & CoreStageModeHazardsOff) ? 1 : 0, 1);
    if (stage.Movement)
        append_bits(bits, (mode & CoreStageModeMovementOff) ? 1 : 0, 1);
}

CORE_EXPORT std::string CoreEncodeStageList(const CoreStageListInfo& info, CoreStageList list)
{
    if (CoreNormalizeStageList(info, list) != CoreStageListProblem::None ||
        list.Pages.size() > (1u << kPageCountBits) || info.Columns > kShapeColumns)
        return std::string();
    Bits bits;
    append_bits(bits, kCodeVersion, kVersionBits);
    append_bits(bits, list.Random ? 1 : 0, kRandomBits);
    append_bits(bits, uint32_t(list.Pages.size() - 1), kPageCountBits);
    for (const CoreStageListPage& page : list.Pages)
    {
        if (page.size() > (1u << kRowCountBits))
            return std::string();
        append_bits(bits, uint32_t(page.size() - 1), kRowCountBits);
        for (const CoreStageListRow& row : page)
            append_bits(bits, uint32_t(row_shape(row)), kRowBits);
    }
    for (const CoreStageListEntry& entry : list.Stages)
    {
        append_bits(bits, entry.Stage, kStageBits);
        append_mode(bits, *info.stage(entry.Stage), entry.Mode);
    }
    append_bits(bits, code_crc(info.CodeSalt, bits), kCrcBits);
    while (bits.size() % 5 != 0)
        bits.push_back('0');

    std::string code;
    for (size_t i = 0; i < bits.size(); i += 5)
        code.push_back(kCodeAlphabet[read_bits(bits, i, 5)]);
    return code;
}

CORE_EXPORT std::string CoreFormatStageListCode(const CoreStageListInfo& info, const std::string& code)
{
    if (code.empty())
        return std::string();
    std::string text = info.CodePrefix;
    for (size_t i = 0; i < code.size(); i += kGroupLength)
        text += "-" + code.substr(i, kGroupLength);
    return text;
}

CORE_EXPORT CoreStageListProblem CoreDecodeStageList(const CoreStageListInfo& info, const std::string& code,
                                                     CoreStageList& list)
{
    list = {};
    std::string text;
    for (unsigned char c : code)
    {
        if (c == ' ' || c == '-' || c == '\t' || c == '\r' || c == '\n')
            continue;
        text.push_back(char(std::toupper(c)));
    }
    std::string prefix = info.CodePrefix;
    std::transform(prefix.begin(), prefix.end(), prefix.begin(), [](unsigned char c) { return char(std::toupper(c)); });
    if (!prefix.empty() && text.compare(0, prefix.size(), prefix) == 0)
        text.erase(0, prefix.size());

    Bits bits;
    for (char c : text)
    {
        if (c == 'O')
            c = '0';
        else if (c == 'I' || c == 'L')
            c = '1';
        const char* at = std::strchr(kCodeAlphabet, c);
        if (c == '\0' || at == nullptr)
            return CoreStageListProblem::NotACode;
        append_bits(bits, uint32_t(at - kCodeAlphabet), 5);
    }
    if (bits.size() < size_t(kVersionBits + kRandomBits + kPageCountBits + kRowCountBits + kRowBits + kStageBits + kCrcBits))
        return CoreStageListProblem::BadLength;
    if (read_bits(bits, 0, kVersionBits) != kCodeVersion)
        return CoreStageListProblem::BadVersion;

    // What can't be a list (a row count past Rows, a row past the grid, a
    // stage the pack doesn't have) means a mistyped code: its checksum is in
    // a place this can't tell.
    size_t end = kVersionBits;
    const auto take = [&bits, &end](int count, uint32_t& value) {
        if (bits.size() < end + size_t(count) + kCrcBits)
            return false;
        value = read_bits(bits, end, count);
        end += size_t(count);
        return true;
    };
    CoreStageList read;
    uint32_t value = 0;
    if (!take(kRandomBits, value))
        return CoreStageListProblem::BadLength;
    read.Random = value != 0;
    if (!take(kPageCountBits, value))
        return CoreStageListProblem::BadLength;
    if (int(value) + 1 > info.MaxPages)
        return CoreStageListProblem::BadChecksum;
    read.Pages.resize(size_t(value) + 1);
    size_t stages = 0;
    for (CoreStageListPage& page : read.Pages)
    {
        if (!take(kRowCountBits, value))
            return CoreStageListProblem::BadLength;
        if (int(value) + 1 > info.Rows)
            return CoreStageListProblem::BadChecksum;
        page.resize(size_t(value) + 1);
        for (CoreStageListRow& row : page)
        {
            if (!take(kRowBits, value))
                return CoreStageListProblem::BadLength;
            if (int(value) >= kRowShapes)
                return CoreStageListProblem::BadChecksum;
            row = row_of_shape(int(value));
            stages += row.Length;
        }
    }
    if (int(stages) > info.MaxStages)
        return CoreStageListProblem::BadChecksum;
    for (size_t i = 0; i < stages; i++)
    {
        if (!take(kStageBits, value))
            return CoreStageListProblem::BadLength;
        const CoreStageListStage* stage = info.stage(int(value));
        if (stage == nullptr)
            return CoreStageListProblem::BadChecksum;
        CoreStageListEntry entry{ uint8_t(value), 0 };
        if (stage->Hazards)
        {
            if (!take(1, value))
                return CoreStageListProblem::BadLength;
            entry.Mode |= value ? CoreStageModeHazardsOff : 0;
        }
        if (stage->Movement)
        {
            if (!take(1, value))
                return CoreStageListProblem::BadLength;
            entry.Mode |= value ? CoreStageModeMovementOff : 0;
        }
        read.Stages.push_back(entry);
    }

    // Exactly the padding a code of this many bits has, all zero.
    const size_t padded = (end + kCrcBits + 4) / 5 * 5;
    if (bits.size() != padded || bits.find('1', end + kCrcBits) != Bits::npos)
        return CoreStageListProblem::BadLength;
    if (read_bits(bits, end, kCrcBits) != code_crc(info.CodeSalt, bits.substr(0, end)))
        return CoreStageListProblem::BadChecksum;

    // A list's code is its only one: a grid not moved left isn't a code.
    list = std::move(read);
    const std::vector<CoreStageListPage> pages = list.Pages;
    CoreStageListProblem problem = CoreNormalizeStageList(info, list);
    if (problem == CoreStageListProblem::None && list.Pages != pages)
        problem = CoreStageListProblem::BadChecksum;
    if (problem != CoreStageListProblem::None)
        list = {};
    return problem;
}

// Remix's stage select draws its 6x3 grid of 40x30 icons in a 250x94 area
// at (30, 20). An icon is W x 3W/4 (W a multiple of 4) with a gap of W/20
// (rounded): the widest W, up to 80 with one row, 48 with two (the original
// game's icons) and 40 with three, whose grid fits that area.
constexpr int GridAreaX = 30, GridAreaY = 20, GridAreaW = 250, GridAreaH = 94;

static void grid_icons(int columns, int rows, int& w, int& gap)
{
    const int caps[] = { 80, 48, 40 };
    columns = std::clamp(columns, 1, 6);
    rows = std::clamp(rows, 1, 3);
    w = caps[rows - 1];
    gap = 0;
    for (; w > 4; w -= 4)
    {
        gap = int(std::lround(w / 20.0));
        const int gw = columns * w + (columns - 1) * gap;
        const int gh = rows * (w * 3 / 4) + (rows - 1) * gap;
        if (gw <= GridAreaW && gh <= GridAreaH)
            break;
    }
}

static void put_float(std::vector<uint8_t>& bytes, double v)
{
    const float f = float(v);
    uint32_t u = 0;
    std::memcpy(&u, &f, sizeof u);
    for (int shift = 24; shift >= 0; shift -= 8)
        bytes.push_back(uint8_t(u >> shift));
}

std::vector<uint8_t> CoreStageListGridBlock(int columns, int rows)
{
    // The grid is centred in the area, each margin rounded down to an even
    // pixel, so 5x2 lands on the original game's icons and 6x3 on Remix's.
    constexpr int iconW = 40;
    columns = std::clamp(columns, 1, 6);
    rows = std::clamp(rows, 1, 3);
    int w = 0, gap = 0;
    grid_icons(columns, rows, w, gap);
    const int gw = columns * w + (columns - 1) * gap;
    const int gh = rows * (w * 3 / 4) + (rows - 1) * gap;
    const int x0 = GridAreaX + (GridAreaW - gw) / 4 * 2;
    const int y0 = GridAreaY + (GridAreaH - gh) / 4 * 2;

    std::vector<uint8_t> block;
    const auto put32 = [&block](uint32_t v) {
        for (int shift = 24; shift >= 0; shift -= 8)
            block.push_back(uint8_t(v >> shift));
    };
    const auto putFloat = [&block](double v) { put_float(block, v); };
    block.push_back(uint8_t(columns));
    block.push_back(uint8_t(rows));
    block.push_back(uint8_t(columns * rows));
    block.push_back(0);
    // Image flags: 0x220 (fast copy, as Remix) at scale 1, 0x200 when scaled.
    put32(w == iconW ? 0x02200000u : 0x02000000u);
    putFloat(double(w) / iconW);
    // The cursor, a 62x50 frame: its scale and offset are linear in W
    // through Remix's (W 40: 0.84375, -6) and the original game's (W 48: 1, -7).
    putFloat((w + 3.2) / 51.2);
    putFloat(-(w / 8 + 1));
    putFloat(-(w / 8 + 1));
    for (int c = 0; c < 6; c++)
        putFloat(x0 + c * (w + gap));
    for (int r = 0; r < 3; r++)
        putFloat(y0 + r * (w * 3 / 4 + gap));
    return block;
}

std::vector<uint8_t> CoreStageListShiftTable(const CoreStageListInfo& info, const CoreStageList& list, size_t pages)
{
    // Half a cell is half the icon pitch (icon and gap), rounded down to a
    // whole pixel like the grid's own positions.
    int columns = 0, rows = 0, w = 0, gap = 0;
    CoreStageListGridSize(info, list, columns, rows);
    grid_icons(columns, rows, w, gap);
    std::vector<int> x(pages, 0), y(pages, 0);
    for (size_t p = 0; p < pages && p < list.Pages.size(); p++)
    {
        int halfColumns = 0, halfRows = 0;
        CoreStageListPageShift(info, list, p, halfColumns, halfRows);
        x[p] = int(std::floor(halfColumns * (w + gap) / 2.0));
        y[p] = int(std::floor(halfRows * (w * 3 / 4 + gap) / 2.0));
    }
    std::vector<uint8_t> table;
    for (const int v : x)
        put_float(table, v);
    for (const int v : y)
        put_float(table, v);
    return table;
}

std::vector<CoreGameOptionPatch> CoreStageListPatches(const CoreStageListInfo& info, const CoreStageListLayout& layout,
                                                      const CoreStageList& list)
{
    std::vector<CoreGameOptionPatch> patches;
    int columns = 0, rows = 0;
    CoreStageListGridSize(info, list, columns, rows);

    // The stage select's cells, page by page: a page's first columns x rows
    // cells row by row, each row's stages from its start column and Random
    // after the bottom row's when the list has it; blank everywhere else.
    CoreGameOptionPatch table{ layout.TableOffset, std::vector<uint8_t>(layout.TableExpect.size(), info.BlankCell),
                               layout.TableExpect };
    size_t next = 0;
    const auto put = [&table](size_t at, uint8_t id) {
        if (at < table.Bytes.size())
            table.Bytes[at] = id;
    };
    for (size_t p = 0; p < list.Pages.size(); p++)
    {
        for (size_t r = 0; r < list.Pages[p].size(); r++)
        {
            const CoreStageListRow& row = list.Pages[p][r];
            const size_t first = p * size_t(info.PageCells) + r * size_t(columns) + row.Start;
            for (size_t k = 0; k < row.Length && next < list.Stages.size(); k++)
                put(first + k, list.Stages[next++].Stage);
            if (list.Random && r + 1 == list.Pages[p].size())
                put(first + row.Length, info.RandomStage);
        }
    }
    patches.push_back(std::move(table));

    CoreGameOptionPatch pages{ layout.PagesOffset, std::vector<uint8_t>(layout.PagesExpect.size(), 0), layout.PagesExpect };
    uint32_t count = uint32_t(list.Pages.size());
    for (size_t i = pages.Bytes.size(); i-- > 0; count >>= 8)
        pages.Bytes[i] = uint8_t(count & 0xFF);
    patches.push_back(std::move(pages));

    // Every stage keeps the game's own byte unless the list has it.
    CoreGameOptionPatch modes{ layout.ModesOffset, layout.ModesExpect, layout.ModesExpect };
    for (const CoreStageListEntry& entry : list.Stages)
    {
        if (entry.Stage < modes.Bytes.size())
            modes.Bytes[entry.Stage] = entry.Mode;
    }
    patches.push_back(std::move(modes));

    patches.push_back({ layout.GridOffset, CoreStageListGridBlock(columns, rows), layout.GridExpect });
    patches.push_back({ layout.ShiftsOffset, CoreStageListShiftTable(info, list, layout.ShiftsExpect.size() / 8),
                        layout.ShiftsExpect });
    return patches;
}

bool CoreDecodeStageListIcons(const std::vector<char>& rom, const CoreStageListInfo& info,
                              const CoreStageListLayout& layout, std::map<int, CoreStageIcon>& icons,
                              std::string& error)
{
    icons.clear();
    GameFiles files(rom, layout);
    if (!files.file(layout.IconFile))
    {
        error = "the stage icon file couldn't be read";
        return false;
    }

    std::vector<int> ids;
    for (const CoreStageListStage& s : info.Stages)
        ids.push_back(s.Id);
    ids.push_back(info.RandomStage);
    for (const int id : ids)
    {
        GamePicture icon;
        if (const auto own = layout.Backgrounds.find(id); own != layout.Backgrounds.end())
        {
            GamePicture background;
            if (read_sprite(files, own->second, layout.BackgroundSprite, background) && shrink_to_icon(background, icon))
            {
                icons[id] = to_icon(icon);
                continue;
            }
        }
        const uint64_t at = id == info.RandomStage ? layout.RandomSprite : uint64_t(layout.Sprites) + uint64_t(id) * 4;
        if (at + 4 > rom.size())
            continue;
        const uint32_t word = be32(rom, size_t(at));
        const uint32_t index = word >> 24;
        uint32_t fileId = layout.IconFile;
        uint32_t offset = word & 0xFFFFFF;
        if (index != 0)
        {
            // The file whose base the icon file's n-th file pointer names.
            uint32_t base = 0;
            if (!files.deref(layout.IconFile, layout.FileBases + 4 * (index - 1), fileId, base))
                continue;
            offset += base;
        }
        if (read_sprite(files, fileId, offset, icon))
            icons[id] = to_icon(icon);
    }
    if (icons.empty())
    {
        error = "no stage icons could be decoded";
        return false;
    }
    return true;
}
