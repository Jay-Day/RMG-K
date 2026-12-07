#ifndef NETPLAYSAVEDIALOGS_HPP
#define NETPLAYSAVEDIALOGS_HPP

#ifdef NETPLAY

#include <RMG-Core/NetplaySave.hpp>

#include <QDialog>
#include <QStringList>

#include <optional>
#include <vector>

class QLabel;
class QLineEdit;
class QListWidget;

namespace UserInterface
{
namespace Dialog
{
class CartridgeTile;
class LobbyButton;
class ToggleSwitch;

// The save a room's next match starts from, as the host picked it. Every
// match starts from Data; only the last match and a kept file move it on.
struct NetplaySaveChoice
{
    CoreNetplaySaveData Data;
    // Shown to the room.
    QString Label;
    // The file it came from, empty for the offline save and the last match's.
    QString File;
    // The list entry it was picked as: "blank", "offline", "file" or "last".
    QString Source;
    // "Where the last match left off": after each match, Data becomes the
    // save as that match ended, so the next one carries on from it.
    bool FromLastMatch = false;
    // The game's saves are written back to File (a netplay save the host
    // kept) as the match goes, so the file always holds the latest progress
    // and the next match starts from it too.
    bool KeepFileUpdated = false;
};

// "EEPROM 4K", "SRAM", "FlashRAM": the kinds data holds.
QStringList netplaySaveKindLabels(const CoreNetplaySaveData& data);
// "SRAM · 32 KB".
QString netplaySaveSummary(const CoreNetplaySaveData& data);
// 16 hex digits naming these exact bytes, so the room can tell saves apart.
QString netplaySaveHash(const CoreNetplaySaveData& data);

// The host picks the save the room's next match starts from: a blank save,
// their offline save for the game, where the last match left off, a netplay
// save they kept, or any save file. Each entry says what the matches start
// from with it, so the list alone tells what the next one will.
class StartingSaveDialog : public QDialog
{
    Q_OBJECT

  public:
    // lastMatch: the save as this room's last match with save data ended,
    // when there was one.
    StartingSaveDialog(const QString& romFile, const QString& romMd5, const QString& gameName,
                       const std::optional<NetplaySaveChoice>& current,
                       const std::optional<CoreNetplaySaveData>& lastMatch, QWidget* parent = nullptr);

    void setCoverPath(const QString& coverPath);
    NetplaySaveChoice choice(void) const;
    // That save picked again for a new room of the same game, read afresh,
    // without the dialog. source is a choice's Source; "last" can't be (a new
    // room has no last match). None when it can't be picked now: the file is
    // gone, unreadable or made with another ROM, or there's no offline save.
    static std::optional<NetplaySaveChoice> pickAgain(const QString& source, const QString& file,
                                                      bool keepFileUpdated,
                                                      const QString& romFile, const QString& romMd5);

  private:
    struct Entry
    {
        QString Title;
        QString Detail;
        QString File;
        CoreNetplaySaveData Data;
        CoreNetplaySaveInfo Info;
        bool Native = false;    // a plain emulator save file: no record of its game
        bool OtherRom = false;  // a .rmgsave made with a different ROM
        bool Blank = false;     // a new cartridge: nothing saved yet
        bool Offline = false;   // the host's offline save for the game
        bool LastMatch = false; // where this room's last match left off
    };

    void addEntry(Entry entry, bool select);
    void browse(void);
    void showDetails(void);
    // The picked entry is a netplay save file the match can write back to.
    bool canKeepFile(int row) const;

    QString m_romMd5;
    QString m_gameName;
    std::vector<Entry> m_entries;
    CartridgeTile* m_tile = nullptr;
    QListWidget* m_list = nullptr;
    QLabel* m_details = nullptr;
    ToggleSwitch* m_keepFileCheck = nullptr;
    // What the host last chose for the box, kept while it's hidden.
    bool m_keepFileWanted = true;
    LobbyButton* m_useButton = nullptr;
};

// Save As for the match's save: a name and folder, and whether to keep the
// file updated each time the game saves.
class SaveNetplaySaveDialog : public QDialog
{
    Q_OBJECT

  public:
    SaveNetplaySaveDialog(const QString& gameName, const QString& currentFile, bool keepUpdated,
                          QWidget* parent = nullptr);

    void setCoverPath(const QString& coverPath);
    // Before the first match: the file is only picked now, to be kept
    // updated from the match's start.
    void setBeforeMatch(void);
    QString filePath(void) const;
    bool keepUpdated(void) const;

  protected:
    void accept(void) override;

  private:
    QString m_gameName;
    CartridgeTile* m_tile = nullptr;
    QLabel* m_intro = nullptr;
    QLineEdit* m_name = nullptr;
    QLineEdit* m_folder = nullptr;
    ToggleSwitch* m_keepCheck = nullptr;
    LobbyButton* m_saveButton = nullptr;
};

} // namespace Dialog
} // namespace UserInterface

#endif // NETPLAY
#endif // NETPLAYSAVEDIALOGS_HPP
