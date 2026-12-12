/*
 * Stage lists: a game option whose patches are made from a list of stages
 * the host picks (Smash Remix's "Stage list"). The pack gives
 * the stages, where the list goes in the ROM and how its share code is
 * salted (an option's "stageList" block); this turns a list into patches, a
 * list into a short text code and back, and reads the stage select's icons
 * out of the player's own ROM.
 */
#ifndef CORE_STAGELIST_HPP
#define CORE_STAGELIST_HPP

#include "GameOptions.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

// What a list entry turns off on its stage. Only what the stage has counts:
// a list is normalized to it.
constexpr uint8_t CoreStageModeHazardsOff = 1;
constexpr uint8_t CoreStageModeMovementOff = 2;

// A stage on a list.
struct CoreStageListEntry
{
    uint8_t Stage = 0;
    // CoreStageModeHazardsOff | CoreStageModeMovementOff
    uint8_t Mode = 0;

    bool operator==(const CoreStageListEntry& other) const
    {
        return Stage == other.Stage && Mode == other.Mode;
    }
    bool operator!=(const CoreStageListEntry& other) const
    {
        return !(*this == other);
    }
};

// A row of a stage select page: Length stages side by side from column
// Start, with no gap between them.
struct CoreStageListRow
{
    uint8_t Start = 0;
    uint8_t Length = 0;

    bool operator==(const CoreStageListRow& other) const
    {
        return Start == other.Start && Length == other.Length;
    }
    bool operator!=(const CoreStageListRow& other) const
    {
        return !(*this == other);
    }
};

// A page's rows, top to bottom.
using CoreStageListPage = std::vector<CoreStageListRow>;

// A stage list: its stages and how the stage select lays them out. The
// grid is the same size on every page: as wide as the columns the rows use
// (Random's cell included) and as tall as the page with the most rows.
struct CoreStageList
{
    // In match order: page by page, each page's rows top to bottom, each row
    // left to right.
    std::vector<CoreStageListEntry> Stages;
    // 1 to the info's MaxPages pages of 1 to Rows rows; the rows' lengths add
    // up to the stages. Normalized, some row starts in column 0.
    std::vector<CoreStageListPage> Pages;
    // Random on every page, in the cell right after the last stage of the
    // page's bottom row.
    bool Random = true;

    bool empty() const
    {
        return Stages.empty();
    }
    bool operator==(const CoreStageList& other) const
    {
        return Stages == other.Stages && Pages == other.Pages && Random == other.Random;
    }
    bool operator!=(const CoreStageList& other) const
    {
        return !(*this == other);
    }
};

// A stage a list can have.
struct CoreStageListStage
{
    uint8_t Id = 0;
    // As the game's stage select prints it.
    std::string Name;
    // A base stage's group (CoreStageListInfo::Groups); empty for a variant.
    std::string Group;
    // A variant's base stage, or -1 for a base stage.
    int VariantOf = -1;
    // A variant's name on its base stage's card ("DL", "World 1-1"); empty for
    // a base stage.
    std::string Short;
    // Its kind (an id of CoreStageListInfo::Kinds), or empty. A base stage can
    // have one too: Dream Land is a Dream Land layout.
    std::string Kind;
    // What the stage has, so what an entry can turn off.
    bool Hazards = false;
    bool Movement = false;
};

// A heading stages are listed under, in the UI's language.
struct CoreStageListText
{
    std::string Id;
    std::string Label;
    std::string Description;
};

// A ready-made list with a name ("Dream Land only"), offered next to the
// host's saved lists.
struct CoreStageListPreset
{
    // [a-z0-9-], 1 to 32 characters, never starting with "user-" (a host's
    // saved list in a room).
    std::string Id;
    // In the UI's language when the pack has it, else English.
    std::string Label;
    std::string Description;
    std::string EnglishLabel;
    // Normalized, and no two presets have the same list.
    CoreStageList List;
};

struct CoreStageListInfo
{
    // The option the list is for.
    std::string OptionId;
    // At most this many stages, each once.
    int MaxStages = 0;
    // A grid is at most Columns x Rows; a page takes PageCells cells of the
    // table, of which it uses its grid's first columns x rows, row by row.
    int Columns = 0;
    int Rows = 0;
    int PageCells = 0;
    int MaxPages = 0;
    // The Random icon's id, which CoreReadStageListIcons gives its icon under,
    // and the id of a cell without a stage.
    uint8_t RandomStage = 0;
    uint8_t BlankCell = 0;
    // Shown, share codes start with CodePrefix + "-"; their checksum is
    // salted with CodeSalt, so a code for another game or version doesn't read.
    std::string CodePrefix;
    std::string CodeSalt;
    // In display order. Stages lists base stages first, each followed by its
    // variants, in the game's own order.
    std::vector<CoreStageListText> Groups;
    std::vector<CoreStageListText> Kinds;
    std::vector<CoreStageListStage> Stages;
    std::vector<CoreStageListPreset> Presets;

    const CoreStageListStage* stage(int id) const;
    const CoreStageListPreset* preset(const std::string& id) const;

    // How many stages a list has.
    int stageCount(const CoreStageList& list) const
    {
        return int(list.Stages.size());
    }
    // The cells a row takes: its stages, and Random's after the bottom row
    // of a page when the list has Random.
    static int rowCells(const CoreStageList& list, size_t page, size_t row)
    {
        const CoreStageListRow& r = list.Pages[page][row];
        return r.Length + (list.Random && row + 1 == list.Pages[page].size() ? 1 : 0);
    }
};

enum class CoreStageListProblem
{
    None,
    Empty,
    TooMany,
    UnknownStage,
    Repeated,
    // Rows that don't fit the stage select's pages, or don't hold the stages.
    BadLayout,
    // Codes only:
    NotACode,
    BadLength,
    BadVersion,
    BadChecksum,
};

// The stage list the packs offer for this ROM's option, in this language
// (like CoreGetGameOptions). False when the option takes no stage list. UI thread.
bool CoreGetStageList(const std::string& romMd5, const std::string& optionId,
                      const std::string& language, CoreStageListInfo& info);

// Checks a list against the rules (1 to MaxStages stages the info has, each
// once; 1 to MaxPages pages of 1 to Rows rows of at least one stage, holding
// the stages; every row, with Random's cell, within Columns and sharing a
// column with the row above it on its page), reduces each
// mode to what its stage has, and moves the whole grid left so that a row
// starts in column 0.
CoreStageListProblem CoreNormalizeStageList(const CoreStageListInfo& info, CoreStageList& list);

// The grid a normalized list has: columns and rows (0 x 0 for an empty one).
void CoreStageListGridSize(const CoreStageListInfo& info, const CoreStageList& list, int& columns, int& rows);

// How far the stage select moves a page of a normalized list so that its
// stages (Random's cell included) sit centred in the grid, in half cells,
// right and down: the free columns right of the page less those left of it,
// and the free rows under it. 0 and 0 for a page that fills the grid (or
// past the list).
void CoreStageListPageShift(const CoreStageListInfo& info, const CoreStageList& list, size_t page, int& halfColumns,
                            int& halfRows);

// Adds a stage on the given page, in its first row, top to bottom, that has
// room for one more: at its right end, or when that's past Columns (with
// Random's cell after a page's bottom row), at its left end. With no such
// row, it goes on a new row under the page's bottom row (column 0). When the
// page is full, it goes on the first page after it with room, the same way,
// else on a new page after the last, and with MaxPages pages, on the first
// page before it with room. False, and the list unchanged, when it holds
// MaxStages stages or the pages are full.
// Here and below, a row left not sharing a column with the row above it is
// moved over by the least amount that makes it, top to bottom.
bool CoreStageListAppend(const CoreStageListInfo& info, CoreStageList& list, const CoreStageListEntry& entry,
                         size_t page);

// Takes the stage at index off. The rest of its row stays where it is when
// the stage was at either end of it, and closes up (keeping its start) when
// it was in the middle; a row left empty goes, and so does a page left
// empty; Random's cell is made to fit again (CoreStageListSetRandom). A list
// left empty has Random on again, as a new one.
void CoreStageListRemove(const CoreStageListInfo& info, CoreStageList& list, size_t index);

// Moves the stage at index to column of the given row of the given page (as
// the list is laid out now; column -1 is left of column 0).
// A column with a stage of the row puts it in front of that stage, and with
// between, the column right of the row's last stage puts it after that one:
// on the stage's own row only the order changes and the row keeps its
// cells; another row grows to the right, moving left by as much as it would
// pass Columns (Random's cell included).
// Otherwise it goes in that cell: the cell left of a row's first stage or
// right of its last, the row growing by a cell on that side (a row of only
// this stage moves to column instead); a cell of the row under a page's
// bottom row (while the page has fewer than Rows), a new row; and a cell of
// row 0 of the page after the last (while there are fewer than MaxPages, and
// not for a stage alone on its page), a new page.
// Then the stage's old row closes up as with CoreStageListRemove, except
// that put in the cell right of its own row, the stages left of its old cell
// close up instead, so that it lands in the cell it's dropped on.
// False, and the list unchanged, when it would leave a gap in a row, the row
// it goes in not sharing a column with the rows next to it once the stage
// has left its old row, or the grid wouldn't fit (Random's cell included).
bool CoreStageListMove(const CoreStageListInfo& info, CoreStageList& list, size_t index, int page, int row, int column,
                       bool between = false);

// Adds a stage that isn't on the list, as CoreStageListMove would move one
// there. False, and the list unchanged, where a move couldn't go or the list
// holds MaxStages stages.
bool CoreStageListInsert(const CoreStageListInfo& info, CoreStageList& list, const CoreStageListEntry& entry, int page,
                         int row, int column, bool between = false);

// Swaps the stages at two indexes, each with its own mode; the grid stays.
// False, and the list unchanged, for an index past the list or both the same.
bool CoreStageListSwap(CoreStageList& list, size_t first, size_t second);

// Puts a stage that isn't on the list in the place of the one at index. False,
// and the list unchanged, for an index past the list or a stage already on it.
bool CoreStageListReplace(const CoreStageListInfo& info, CoreStageList& list, size_t index,
                          const CoreStageListEntry& entry);

// Turns Random on or off. On, a page's bottom row without room for its cell
// moves one column left, or when it starts in column 0 its last stage goes
// down to a new row (column 0), or with no room for a row, to a new page
// after it. False, and the list unchanged, when that needs more pages than
// MaxPages.
bool CoreStageListSetRandom(const CoreStageListInfo& info, CoreStageList& list, bool on);

// Centres every row of every page within the widest row's width (the
// grid's, unless rows that don't line up make it wider): a row's free cells
// (Random's cell counted on a page's bottom row) split evenly between its
// sides, an odd one on the right. False, and the list unchanged, when
// every row is centred already.
bool CoreStageListCenter(const CoreStageListInfo& info, CoreStageList& list);

// The share code for a list, normalized first, as a room carries it: bare
// base32 ("40C33FMGPTR30"). The same list always gives the same code. Empty for a
// list that breaks the rules.
std::string CoreEncodeStageList(const CoreStageListInfo& info, CoreStageList list);

// A code as it's shown: the prefix and groups of 4 ("STG-40C3-3FMG-PTR3-0").
std::string CoreFormatStageListCode(const CoreStageListInfo& info, const std::string& code);

// The list a share code holds, normalized. Case, spaces and hyphens don't
// matter, O reads as 0 and I or L as 1, and the prefix may be left out.
CoreStageListProblem CoreDecodeStageList(const CoreStageListInfo& info, const std::string& code,
                                         CoreStageList& list);

// An icon in 8-bit RGBA, rows top to bottom.
struct CoreStageIcon
{
    int Width = 0;
    int Height = 0;
    std::vector<uint8_t> Rgba;
};

// Reads the stage select's icons from the ROM file at rom (any format the
// emulator opens), by stage id, Random's under RandomStage. Nothing is
// shipped: they come from the player's own copy. A stage the pack gives a
// background for gets an icon made from it, or the game's own icon when the
// background can't be read. False, with CoreGetError() saying why, when the
// file can't be read or isn't the ROM the pack is for. Icons it can't decode
// are left out.
bool CoreReadStageListIcons(const std::filesystem::path& rom, const std::string& romMd5,
                            const std::string& optionId, std::map<int, CoreStageIcon>& icons);

#ifdef CORE_INTERNAL
// Where an option's list goes in the ROM, and where its icons are.
struct CoreStageListLayout
{
    // The stage select's table: PageCells x MaxPages cells.
    uint32_t TableOffset = 0;
    std::vector<uint8_t> TableExpect;
    // The page count, big-endian, as wide as its expect.
    uint32_t PagesOffset = 0;
    std::vector<uint8_t> PagesExpect;
    // A hazard mode byte per stage id.
    uint32_t ModesOffset = 0;
    std::vector<uint8_t> ModesExpect;
    // The grid block (CoreStageListGridBlockSize bytes).
    uint32_t GridOffset = 0;
    std::vector<uint8_t> GridExpect;
    // The page shift table: an x shift per page, then a y shift per page
    // (floats, MaxPages each).
    uint32_t ShiftsOffset = 0;
    std::vector<uint8_t> ShiftsExpect;

    // The game's file table (12-byte entries), the stage icon file, the
    // table of its sprites by stage id and Random's sprite (ROM offsets of
    // (file index << 24) | offset words), and where in the icon file the
    // pointers to other files' bases start (file index n >= 1).
    uint32_t FileTable = 0;
    uint32_t FileCount = 0;
    uint32_t IconFile = 0;
    uint32_t Sprites = 0;
    uint32_t RandomSprite = 0;
    uint32_t FileBases = 0;
    // Stages whose icon is made from their own background: the background's
    // file by stage id, and where its sprite is in each of those files.
    uint32_t BackgroundSprite = 0;
    std::map<int, uint32_t> Backgrounds;
};

constexpr size_t CoreStageListGridBlockSize = 60;

// The grid block for a grid of columns x rows (see the pack's README).
std::vector<uint8_t> CoreStageListGridBlock(int columns, int rows);

// The page shift table for a normalized list, for a table of pages pages:
// each page's CoreStageListPageShift in pixels of its grid (half the icon
// pitch per half cell, rounded down), x for every page and then y.
std::vector<uint8_t> CoreStageListShiftTable(const CoreStageListInfo& info, const CoreStageList& list, size_t pages);

// The four list patches for a normalized list, with their expect bytes.
std::vector<CoreGameOptionPatch> CoreStageListPatches(const CoreStageListInfo& info, const CoreStageListLayout& layout,
                                                      const CoreStageList& list);

// The icons out of a ROM image in .z64 order.
bool CoreDecodeStageListIcons(const std::vector<char>& rom, const CoreStageListInfo& info,
                              const CoreStageListLayout& layout, std::map<int, CoreStageIcon>& icons,
                              std::string& error);
#endif // CORE_INTERNAL

#endif // CORE_STAGELIST_HPP
