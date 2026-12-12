#ifndef STAGELISTDIALOG_HPP
#define STAGELISTDIALOG_HPP

#ifdef NETPLAY

#include <RMG-Core/StageList.hpp>

#include <QDialog>
#include <QHash>
#include <QImage>
#include <QList>
#include <QString>

#include <functional>
#include <vector>

class QCheckBox;
class QComboBox;
class QHBoxLayout;
class QKeyEvent;
class QLabel;
class QLineEdit;
class QPushButton;
class QScrollArea;
class QShowEvent;
class QTimer;
class QVBoxLayout;

namespace UserInterface
{
namespace Dialog
{
class LobbyButton;

// The list a share code holds, or an empty one when code is empty or this
// game's stage list can't read it.
CoreStageList stageListFor(const CoreStageListInfo& info, const QString& code);

// The stage select's icons, by stage id, read once per session from the
// player's own ROM at romPath. Empty when it can't be read: the editor then
// shows names only.
const QHash<int, QImage>& stageListIcons(const QString& romMd5, const QString& optionId, const QString& romPath);

// "1 stage", "12 stages".
QString stageCountText(int stages);
// "My list (12)": a list's name with how many stages it has.
QString stageListNameText(const QString& name, int stages);
// "12 stages on 1 page" and the like, for a list.
QString stageListCountText(const CoreStageListInfo& info, const CoreStageList& list);

// A stage list kept under a name, per game, in QSettings("RMG-K", "n02")
// under CreateRoomDialog::romSettingsGroup(), value "SavedStageLists": a JSON
// list of { "id", "name", "code" }.
struct SavedStageList
{
    // 8 lowercase hex digits, kept through renames.
    QString Id;
    QString Name;
    QString Code;
};

// A row of a list's first icons, for the Custom view.
class StageStrip : public QWidget
{
  public:
    explicit StageStrip(QWidget* parent = nullptr);
    void setStages(const QHash<int, QImage>& icons, const std::vector<CoreStageListEntry>& entries);

    QSize sizeHint() const override;

  protected:
    void paintEvent(QPaintEvent* event) override;

  private:
    QList<QImage> m_icons;
    int m_more = 0;
};

// The stage list editor: the game's stages as cards with the stage select's
// own icons, the list in match order, a hazards and a movement switch per
// stage that has them, a preview of each page of the stage select's grid
// whose icons drag into place (the rows and the grid's size follow), a
// Random switch, the pack's preset lists and the saved ones to start from,
// and share codes. Read-only it shows the host's list, which a guest can copy
// as a code or keep as their own.
class StageListDialog : public QDialog
{
    Q_OBJECT

  public:
    // info: the game's list (CoreGetStageList). code: the list to start
    // from, empty for none. romPath: the ROM the icons come from (empty:
    // names only).
    StageListDialog(const QString& gameName, CoreStageListInfo info, const QString& code, bool editable,
                    const QString& romMd5, const QString& romPath, QWidget* parent = nullptr);
    ~StageListDialog() override;

    // The list's share code as a room carries it (bare); empty for an empty
    // list.
    QString code() const;
    // The same as it's shown: the prefix and groups of 4.
    QString shownCode() const;
    // Read-only: the room's list now.
    void showCode(const QString& code);
    // Read-only: the room's name for the list (empty for none), and whether
    // it's one the host saved, which Save as offers to keep.
    void setRoomListName(const QString& name, bool savedByHost);

    static QList<SavedStageList> savedLists(const QString& romMd5, const CoreStageListInfo& info);
    static void storeSavedLists(const QString& romMd5, const QList<SavedStageList>& lists);
    // text as a saved list's name; empty, and why in error, when it can't be one.
    static QString savedNameFor(const CoreStageListInfo& info, const QString& text, QString* error);
    static constexpr int MaxSavedLists = 30;
    static constexpr int MaxSavedNameLength = 48;

  signals:
    void savedListsChanged();

  protected:
    void keyPressEvent(QKeyEvent* event) override;
    void showEvent(QShowEvent* event) override;
    // A click into the code selects it, and one elsewhere lets go of what's
    // selected.
    bool eventFilter(QObject* watched, QEvent* event) override;

  private:
    class Card;
    class Row;
    class ListView;
    class Preview;
    class TrashOverlay;

    QWidget* buildBrowsePanel();
    QWidget* buildListPanel();
    void buildTopBar(QVBoxLayout* body);

    bool inList(int stage) const;
    int indexOf(int stage) const;
    // Adds a stage on the page shown, or where there's room when it's full
    // (CoreStageListAppend), or takes it out when it's on the list.
    void toggleStage(int stage);
    void setMode(int index, uint8_t mode);
    // Moves a stage along the list: the rows keep their places and lengths.
    void move(int from, int to);
    // Moves a stage on a page of the preview (CoreStageListMove).
    void moveTo(int from, int page, int row, int column, bool between = false);
    // A drop on the preview: the stage at index from moves there, or with
    // from -1, stage (from a card) is added there (CoreStageListInsert).
    void dropAt(int from, int stage, int page, int row, int column, bool between);
    // A drop on the stage at index with: the stage at from swaps with it, or
    // with from -1, stage (from a card) takes its place.
    void swapWith(int from, int stage, int with);
    // Centres the rows (CoreStageListCenter).
    void center();
    // Drags stage from a card's picture or chip (source) to the preview.
    void dragFromCard(QWidget* source, int stage);
    void removeAt(int index);
    void setRandom(bool on);
    // The page a stage is on.
    int pageOf(int index) const;
    // Why the list can't take another stage, or empty.
    QString fullText() const;
    // The selected stage in the list and preview, or -1 for none.
    void setCurrent(int index);
    // While an entry is dragged (-1: none), so both views show it lifted.
    void setDragging(int index);
    // While the stage at index, or stage from a card that isn't on the list,
    // is dragged (both -1: none); trash shows the bin over the cards.
    void setDragged(int index, int stage, bool trash);
    // Replaces the whole list, with an undo for what it was. openedId: the
    // saved list it is now, or is still an edit of (empty: none).
    void replaceList(const CoreStageList& list, const QString& note, const QString& openedId);
    void setAll(uint8_t clear, uint8_t set);
    void undo();
    void changed();
    void refreshCards();
    void rebuildRows();
    void refreshStatus();
    void applyFilter();
    int adjacentStage(int index, int step) const;
    Row* rowForEntry(int index) const;
    Row* rowHolding(const QWidget* widget) const;
    // The mouse was pressed on target, at pos here.
    void pressedOn(QWidget* target, const QPoint& pos);
    void focusRow(int index, int part);
    void showPage(int page);

    void fillStartCombo();
    void startFrom(int index);
    void usePastedCode();
    QString problemText(CoreStageListProblem problem) const;

    void openSaveBar();
    void closeSaveBar();
    void checkSaveName();
    // Why the list can't be saved as it is (empty, one of the preset lists,
    // or saved already); empty when it can.
    QString saveBlocker() const;
    void saveAs();
    // Save: over the saved list that's open, when the list differs from it.
    void save();
    void replaceSaved(int index, const QString& name);
    // Stores the saved lists and shows them as they are now.
    void storeSaved(const QString& note);
    // That list's index in m_saved, or -1 when there's nothing to save over.
    int changedSaved() const;
    void refreshSavedActions();
    const SavedStageList* savedMatching() const;
    const CoreStageListPreset* presetMatching() const;

    void showNote(const QString& text, bool undoable, bool bad = false);

    CoreStageListInfo m_info;
    bool m_editable;
    QString m_romMd5;
    QHash<int, QImage> m_icons;
    CoreStageList m_list;
    CoreStageList m_undo;
    bool m_canUndo = false;
    QList<SavedStageList> m_saved;
    // The saved list this one came from, or was last saved as, and the undo's.
    QString m_openedId;
    QString m_undoOpenedId;
    QString m_filter;
    int m_filterKind = 0;
    int m_page = 0;
    int m_current = -1;
    int m_dragging = -1;
    int m_draggingStage = -1;

    QList<Card*> m_cards;
    // The browse panel's group headings (or just line breaks).
    QList<QWidget*> m_groupLines;
    QLabel* m_noMatch = nullptr;
    QLineEdit* m_search = nullptr;
    QList<QPushButton*> m_filterButtons;

    TrashOverlay* m_trash = nullptr;
    Preview* m_preview = nullptr;
    QLabel* m_layoutHeading = nullptr;
    QCheckBox* m_randomSwitch = nullptr;
    // "Page 1 of 2" over the preview, whose side arrows turn the pages.
    QLabel* m_pageLabel = nullptr;
    LobbyButton* m_center = nullptr;
    QScrollArea* m_listScroll = nullptr;
    ListView* m_listView = nullptr;
    QWidget* m_empty = nullptr;
    QList<Row*> m_rows;
    // Under the list: turns hazards or movement off on every stage that has
    // them, or back on once they all are.
    struct BulkSwitch
    {
        uint8_t Bit = 0;
        QString OffText;
        QString OnText;
        LobbyButton* Button = nullptr;
        bool Off = false; // on every stage that has it
    };
    BulkSwitch m_hazards;
    BulkSwitch m_movement;
    LobbyButton* m_clear = nullptr;

    QComboBox* m_startCombo = nullptr;
    QLabel* m_savedAs = nullptr;
    LobbyButton* m_copyButton = nullptr;
    LobbyButton* m_applyCode = nullptr;
    QLineEdit* m_codeEdit = nullptr;
    bool m_selectCode = false; // the click that gave it the focus
    QLabel* m_codeError = nullptr;
    QWidget* m_noteBar = nullptr;
    QLabel* m_note = nullptr;
    LobbyButton* m_undoButton = nullptr;

    QWidget* m_saveBar = nullptr;
    QLineEdit* m_saveName = nullptr;
    LobbyButton* m_saveConfirm = nullptr;
    QLabel* m_saveMessage = nullptr;
    LobbyButton* m_saveAsButton = nullptr;
    LobbyButton* m_saveButton = nullptr;
    // Read-only: the room's name for the list.
    QString m_roomListName;
    bool m_roomSavedByHost = false;
    LobbyButton* m_doneButton = nullptr;
    LobbyButton* m_mainButton = nullptr;
};

} // namespace Dialog
} // namespace UserInterface

#endif // NETPLAY
#endif // STAGELISTDIALOG_HPP
