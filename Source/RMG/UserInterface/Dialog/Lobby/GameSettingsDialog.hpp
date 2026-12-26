#ifndef GAMESETTINGSDIALOG_HPP
#define GAMESETTINGSDIALOG_HPP

#ifdef NETPLAY

#include "LobbyClient.hpp"
#include "LobbyWidgets.hpp"
#include "StageListDialog.hpp"

#include "UserInterface/Widget/EditableComboBox.hpp"

#include <RMG-Core/GameOptions.hpp>
#include <RMG-Core/StageList.hpp>

#include <QCoreApplication>
#include <QDialog>
#include <QHash>
#include <QList>
#include <QMap>
#include <QPointer>
#include <QStringList>
#include <QVariantMap>

#include <functional>
#include <string>
#include <vector>

class QButtonGroup;
class QComboBox;
class QGridLayout;
class QHBoxLayout;
class QKeyEvent;
class QLabel;
class QLineEdit;
class QScrollArea;
class QSettings;
class QShowEvent;
class QVBoxLayout;

namespace UserInterface
{
namespace Dialog
{
class LobbyButton;
class GameOptionBox;
class StageListCombo;

// What the host picked for each option that takes a choice of its own
// (CoreGameOptionInfo::StageList): option id -> its list's share code.
using GameOptionLists = QMap<QString, QString>;

// A set of a game's options the host saved under a name of their own. Kept on
// this PC per ROM, in QSettings("RMG-K", "n02") under
// CreateRoomDialog::romSettingsGroup(), value "SavedGameSettings": a JSON list
// of { "id", "name", "options", "lists" } ("lists": { option id: code }).
struct SavedGameSettings
{
    // 8 lowercase hex digits, kept through renames and edits.
    QString Id;
    QString Name;
    // In pack order, without the ids the packs no longer offer.
    QStringList Options;
    // Why it can't be used now that the packs changed; empty when it can.
    QString Problem;
    // The stage list of a stage list option among Options.
    GameOptionLists Lists;

    // What a room using it sends as its preset id: other clients tell a
    // host's saved set from a pack's preset by the prefix.
    QString presetId() const { return QStringLiteral("user-") + Id; }
    static bool isPresetId(const QString& presetId) { return presetId.startsWith(QLatin1String("user-")); }
};

// What the host has picked: Default, a pack's preset, a saved set, or a set
// of options that's none of those.
struct GameSettingsChoice
{
    enum class Kind { Default, Preset, Saved, Custom };
    Kind Type = Kind::Default;
    // The preset's id, or the saved set's Id.
    QString Id;
    // The options it turns on, in pack order.
    QStringList Options;
    // Their stage lists.
    GameOptionLists Lists;

    // How a Game settings list's entry carries it: "default", "preset:<id>",
    // "saved:<id>" or "custom".
    QString data() const;
    // The values romSettingsGroup() remembers it by: "GameSettings" (default,
    // preset or saved), "GameSettingsPreset", "GameSettingsSaved",
    // "GameOptions" (the option ids) and "GameOptionLists" (a JSON object of
    // their stage lists). Custom is only "LastUnsavedGameOptions" and
    // "LastUnsavedGameOptionLists", beside the last named choice.
    QVariantMap settingsValues() const;
};

// What a stage list option has, the way GameSettingsChoice says it for the
// whole set: off, one of the pack's preset lists ("Dream Land only"), one of
// the lists saved on this PC, or a list that's none of those.
struct StageListChoice
{
    enum class Kind { Off, Preset, Saved, Custom };
    Kind Type = Kind::Off;
    // The preset list's id, or the saved list's Id.
    QString Id;
    // The list's share code; empty when off.
    QString Code;

    // How a stage list entry carries it: "off", "preset:<id>", "saved:<id>"
    // or "custom".
    QString data() const;
    // What a room carries as the list's name (LobbyGameOption::paramPresetId):
    // a preset list's id, or "user-" and a saved list's id; empty otherwise.
    QString presetId() const;
};

// One entry of a Game settings list.
struct GameSettingsListItem
{
    QString Text;
    QString Data;
    QString Tip;
    bool Enabled = true;
    bool Separator = false;
    // A stage list's name, when Text adds how many stages it has.
    QString Name = QString();
    // In a quieter colour.
    bool Muted = false;
};

// What this client's game options packs offer for one game: its options,
// the groups they're listed under and the presets, in the UI's language.
struct GameSettingsCatalog
{
    Q_DECLARE_TR_FUNCTIONS(UserInterface::Dialog::GameSettingsDialog)

  public:
    QString RomMd5;
    std::vector<CoreGameOptionInfo> Options;
    std::vector<CoreGameOptionGroupInfo> Groups;
    std::vector<CoreGameOptionPresetInfo> Presets;

    // At most this many saved sets per game, and this long a name: the lobby
    // takes preset labels of up to 48 characters.
    static constexpr int MaxSavedSets = 20;
    static constexpr int MaxSavedNameLength = 48;

    // Its options' and presets' Label are as players see them: markedName.
    static GameSettingsCatalog forRom(const QString& romMd5);
    // The packs' translations follow the language the UI was started in.
    static const std::string& language();
    // An option's or preset's name as players see it: one from a custom pack
    // (its id starts with "custom-") says so. A host's saved set ("user-")
    // isn't from a pack. For names from a room or a replay; forRom's are
    // marked already.
    static QString markedName(const QString& id, const QString& name);

    bool isEmpty() const { return Options.empty(); }
    bool isSmashRemix() const;
    const CoreGameOptionInfo* option(const QString& id) const;
    // The preset with this id: an offered one, else one that's only known
    // (CoreGameOptionPresetInfo::Withdrawn), for a room that's on it.
    const CoreGameOptionPresetInfo* preset(const QString& id) const;
    // Only an offered one: what can be picked.
    const CoreGameOptionPresetInfo* offeredPreset(const QString& id) const;
    // The preset a room with this preset id and these options is on, to name
    // it by: preset(), unless the lobby has a ruleset with that id. Then the
    // one with that id and exactly these options and lists (a ruleset changed
    // since the room picked it, or the pack's preset it replaces), else null:
    // a version this client never had goes by the room's own label.
    const CoreGameOptionPresetInfo* presetAsPicked(const QString& id, const QStringList& on,
                                                   const GameOptionLists& lists) const;
    // offeredPreset(), or the offered preset that had this id before (its
    // aliases). Only for choices remembered on this PC: a room's preset id
    // means what it says.
    const CoreGameOptionPresetInfo* presetOrAlias(const QString& id) const;
    // The offered preset that turns on exactly these options, in any order,
    // with the same stage lists, or null.
    const CoreGameOptionPresetInfo* presetFor(const QStringList& ids, const GameOptionLists& lists = {}) const;
    // The name of a room's stage list that carries a lobby ruleset's id as
    // its name (a list the ruleset gives by its code): the ruleset's, in this
    // client's language, when it has that ruleset with that list; else empty.
    QString rulesetListName(const QString& optionId, const QString& presetId, const QString& code) const;
    // A preset's stage lists (CoreGameOptionPresetInfo::Lists).
    static GameOptionLists presetLists(const CoreGameOptionPresetInfo& preset);

    // Hidden options (CoreGameOptionInfo::Hidden) are part of a set like any
    // other, but never listed, counted or named in the lobby.
    // Options the packs don't have count as shown.
    bool isHidden(const QString& id) const;
    QStringList visible(const QStringList& ids) const;
    // What a preset turns on as well in a match with this many players.
    static QStringList extraOptionIds(const CoreGameOptionPresetInfo& preset, int players);
    // What a match with this many players is played with, for a room with
    // these options (and lists) on and this preset id: when it's a pack's
    // preset or a lobby's ruleset (presetAsPicked) and the room has its
    // options, they and what it adds for that many players. Otherwise (saved
    // sets, custom options) the room's options.
    QStringList matchOptions(const QStringList& on, const QString& presetId, int players,
                             const GameOptionLists& lists = {}) const;
    // Of these options, the ones that need a blank save (NeedsBlankSave).
    QStringList blankSaveOptions(const QStringList& ids) const;
    // A line per preset.WithPlayers entry saying what it adds, or empty.
    QString withPlayersText(const CoreGameOptionPresetInfo& preset) const;
    // These ids in pack order, without the ones the packs don't offer.
    QStringList ordered(const QStringList& ids) const;
    // Ids as remembered on this PC (a saved set, the last room's settings):
    // an option's old id is that option now (CoreGameOptionInfo::Aliases),
    // with the options it brings, and lists, when given, gets the alias's
    // stage list for an option that takes one; then ordered().
    QStringList fromStored(const QStringList& ids, GameOptionLists* lists = nullptr) const;
    // Why this set can't be on, by the packs' rules (one an option needs is
    // missing, two can't be on together, too many): empty when it can.
    QString problemWith(const QStringList& ids) const;
    // A preset's option ids.
    static QStringList optionIds(const CoreGameOptionPresetInfo& preset);
    // The options' names, in this client's language.
    QStringList labels(const QStringList& ids) const;
    // The same, with each stage list's name or how many stages it has.
    QStringList labels(const QStringList& ids, const GameOptionLists& lists) const;

    // Stage lists: whether an option takes one, its list's stages (none when
    // the code isn't one this pack reads), the lists of the options among
    // ids that take one, and why those can't be used (one without stages, or
    // with a code this pack can't read): empty when they can.
    bool takesList(const QString& id) const;
    bool stageList(const QString& id, CoreStageListInfo& info) const;
    int stageCount(const QString& id, const QString& code) const;
    GameOptionLists listsFor(const QStringList& ids, const GameOptionLists& lists) const;
    QString listsProblem(const QStringList& ids, const GameOptionLists& lists) const;
    static GameOptionLists listsFromJson(const QString& json);
    static QString listsToJson(const GameOptionLists& lists);

    // A stage list option's lists by name, as Game settings has presets and
    // saved sets: the pack's preset lists, then the lists saved on this PC
    // (StageListDialog::savedLists).
    QList<SavedStageList> savedStageLists(const QString& id) const;
    // The code of the option's preset list with this id, or empty.
    QString stageListPresetCode(const QString& id, const QString& presetId) const;
    // What a code is as a choice: Off when empty, a preset list when one has
    // the same stages (they win), then a saved list (savedHint first), else
    // Custom.
    StageListChoice stageListChoiceFor(const QString& id, const QString& code, const QList<SavedStageList>& saved,
                                       const QString& savedHint = QString()) const;
    // The choice an entry's data names, or Off when there's no such list.
    StageListChoice stageListChoiceFromData(const QString& id, const QString& data,
                                            const QList<SavedStageList>& saved) const;
    // The list's name in this client's language: a preset list's label, a
    // saved list's name, or empty.
    QString stageListName(const QString& id, const StageListChoice& choice, const QList<SavedStageList>& saved) const;
    // The list's name, or how many stages it has ("12 stages") without one.
    QString stageListText(const QString& id, const QString& code) const;
    // A stage list option's list: Off, the preset lists and the saved lists
    // with how many stages each has ("My list (12)"), then "Custom (n
    // stages)" while current is custom (the Edit... button beside it makes
    // one). currentIndex: current's entry.
    QList<GameSettingsListItem> stageListItems(const QString& id, const QList<SavedStageList>& saved,
                                               const StageListChoice& current, int* currentIndex) const;

    // The sets saved for this game, by name, each checked against these options.
    QList<SavedGameSettings> savedSets(const QString& romMd5) const;
    static void storeSavedSets(const QString& romMd5, const QList<SavedGameSettings>& sets);
    static const SavedGameSettings* findSaved(const QList<SavedGameSettings>& sets, const QString& id);
    // A name for a saved set as the lobby takes it, trimmed; empty with why
    // in error when it can't be one. savedNameFor also keeps it from passing
    // for one of the list's own entries; a lobby's ruleset's name is free, so
    // a copy of one can keep it once the lobby takes it back.
    static QString cleanSavedName(const QString& text, QString* error);
    QString savedNameFor(const QString& text, QString* error) const;
    static QString newSavedId(const QList<SavedGameSettings>& sets);

    // What these options are as a choice: Default when none, a preset when
    // one matches (presets win), then a saved set with the same stage lists
    // (savedHint first), else Custom.
    GameSettingsChoice choiceFor(const QStringList& on, const GameOptionLists& lists,
                                 const QList<SavedGameSettings>& saved, const QString& savedHint = QString()) const;
    // The named choice remembered in s (already in the game's
    // romSettingsGroup()), never Custom. A saved set that's gone, or can't be
    // used any more, is Default.
    GameSettingsChoice rememberedChoice(QSettings& s, const QList<SavedGameSettings>& saved) const;
    // The last custom set made for this game: Default when there's none, or
    // it's a preset or a saved set now (then it's forgotten).
    GameSettingsChoice lastUnsaved(const QList<SavedGameSettings>& saved) const;
    // Remembers a custom choice as that; does nothing with any other.
    void storeLastUnsaved(const GameSettingsChoice& choice) const;
    // A custom choice remembered by an older version ("GameSettings" custom,
    // or only "GameOptions") becomes the last unsaved one, with Default as
    // the named choice; or the named choice it is now.
    void moveOldCustom(QSettings& s, const QList<SavedGameSettings>& saved) const;
    // The choice an entry's data names, or Default when there's no such preset
    // or saved set. custom: the options for "custom", with their lists.
    GameSettingsChoice choiceFromData(const QString& data, const QList<SavedGameSettings>& saved,
                                      const QStringList& custom, const GameOptionLists& customLists = {}) const;

    // The host's Game settings list: Default, the lobby's rulesets (set
    // apart by a line), the packs' presets, the saved sets, then "Custom
    // (n)" while current is custom (the Customize... button
    // beside the list makes one; n counts the options shown, not hidden
    // ones), then "Last unsaved (n)" ("unsaved") when unsaved is custom and
    // isn't current. Entries that need more than limit options are disabled.
    // currentIndex: current's entry.
    QList<GameSettingsListItem> listItems(const QList<SavedGameSettings>& saved, const GameSettingsChoice& current,
                                          const GameSettingsChoice& unsaved, int limit, int* currentIndex) const;
    // What a choice is, its stage list too: its tooltip. item: its entry.
    QString choiceTip(const GameSettingsChoice& choice, const GameSettingsListItem& item) const;
    // Puts items in combo, leaving it alone when it already has them (an open
    // list stays open). True when it changed.
    static bool fillList(QComboBox* combo, const QList<GameSettingsListItem>& items);
};

// A preset picker shared by Create Room and the host's room controls. Saved
// sets are renamed and deleted in their rows.
class GameSettingsCombo : public Widget::EditableComboBox
{
    Q_OBJECT
public:
    using EditableComboBox::EditableComboBox;
    // Ends a row's rename or delete when it changes the list.
    bool setItems(const QString& romMd5, const QList<GameSettingsListItem>& items);
    void showPopup() override;

protected:
    QString editableId(int index) const override;
    QString renameEntry(const QString& id, const QString& name) override;
    void deleteEntry(const QString& id) override;
    int maxNameLength() const override { return GameSettingsCatalog::MaxSavedNameLength; }

private:
    QString m_romMd5;
};

// The host's list of a game's options: a small form, a row's name on the left
// and its controls on the right, as tall as what it holds (it scrolls past a
// limit), with what the one hovered or focused does on a line at the bottom.
// Smash Remix's character select, stage select and region are the first rows,
// each a choice of one, with the stage list under Stage select while it's
// Custom; then a row per pack group, its check boxes one under the other. An
// option that takes a stage list has a list of named lists and an Edit...
// button. Hidden options aren't shown, and the view leaves those that are on
// as they are (the room's rule, a preset's or an alias's), unless an option
// turned on here can't be on with one.
// Read-only, it shows a guest (or the host during a match) what's on, and
// lets them save it as their own.
class GameSettingsDialog : public QDialog
{
    Q_OBJECT

  public:
    // limit: how many options can be on at once here. on: the options on
    // now, lists: their stage lists.
    GameSettingsDialog(const QString& gameName, GameSettingsCatalog catalog, const QStringList& on,
                       const GameOptionLists& lists, bool editable, int limit, QWidget* parent = nullptr);

    // The ROM stage lists read their icons from (none: names only).
    void setRomPath(const QString& romPath);
    // Options that take a stage list can't be turned on: the lobby server
    // would drop the list (why: the reason shown).
    void setListsUnavailable(const QString& why);
    // Why the limit is lower than this client's own (an older lobby server):
    // shown where it stops an option from going on.
    void setLimitNote(const QString& note);
    // Read-only: what the room has now, including options this client's
    // packs don't know (shown with the host's label). savedByHost: the preset
    // is the host's own saved set, not one of the packs'. Called again as the
    // room changes; a name being typed for the old settings is dropped.
    void showRoomOptions(const QList<LobbyClient::LobbyGameOption>& on, const QString& presetLabel,
                         bool savedByHost = false);
    // Checks the set on Apply; on failure the reason shows and the dialog
    // stays open.
    void setApplyCheck(std::function<bool(const QStringList& ids, const GameOptionLists& lists, QString& error)> check);
    // Editable: lets the host save the switches under a name, and over the
    // saved set it was opened on (openedId, when several are the same).
    // Read-only: only Save as, which copies the room's set into this client's
    // own saved sets, named like the host's saved set when it is one.
    void enableSavedSets(const QString& romMd5, const QString& openedId = QString());
    // Reads the presets again, after the lobby's rulesets changed; the
    // switches and a name being typed stay as they are.
    void refreshPresets();

    // The options picked, in pack order, and their stage lists.
    QStringList chosen() const;
    GameOptionLists chosenLists() const;

  signals:
    // A saved set or a saved stage list was added, replaced, renamed or
    // deleted.
    void savedSetsChanged();

  protected:
    void keyPressEvent(QKeyEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;
    void showEvent(QShowEvent* event) override;

  private:
    struct Row
    {
        QString Id;
        GameOptionBox* Box = nullptr;
        QString Description;
    };
    // An option that takes a stage list: the list of named lists (Off, the
    // preset lists, saved lists, the host's own), the button that opens the
    // editor (or the host's list, read-only).
    struct StageRow
    {
        QString Id;
        StageListCombo* Combo = nullptr;
        LobbyButton* Button = nullptr;
    };

    // Smash Remix's rows at the top, in this order whatever the pack's.
    enum Selector { CharacterSelect, StageSelect, StageListRow, RegionProfile, SelectorCount };
    struct SelectorRow
    {
        QString Label;
        QWidget* Field = nullptr;
    };

    // An option that's a choice of one at the top rather than a box: false
    // for any other. Its row goes in m_selectors.
    bool addSelector(QWidget* parent, const CoreGameOptionInfo& option);
    // choices: each one's label and help. The segmented control, as wide as
    // the form's field column, is the row's field.
    QButtonGroup* addSelectMode(QWidget* parent, Selector row, const QString& label,
                                const QList<std::pair<QString, QString>>& choices);
    // A group's options, when it has any: a row with the group's name (none:
    // across both columns) and its boxes.
    void addSection(QWidget* parent, const std::string& group, const QString& heading,
                    const std::vector<const CoreGameOptionInfo*>& options);
    // A row of the form: its name on the left (top: lined up with the first
    // of several boxes, else with the middle of the field), the field right.
    QLabel* addFormRow(QWidget* parent, const QString& label, QWidget* field, bool top);
    // The left column as wide as its longest name up to a limit, longer ones
    // on more lines.
    void fitFormLabels();
    // The dialog as tall as the form (up to where it scrolls) when it's shown
    // and when a row comes or goes. Once the player sized it themselves, it
    // only grows by a row that came, as far as the form needs. Later: after
    // the layouts caught up.
    void fitToContent();
    void queueFit();
    QWidget* buildOptionBox(QWidget* parent, const CoreGameOptionInfo& option);
    QWidget* buildStageListRow(QWidget* parent, const CoreGameOptionInfo& option);
    StageRow& addStageRow(QWidget* parent, const CoreGameOptionInfo& option);
    void refreshStageRows();
    // An entry of a stage list option's list was picked.
    void pickStageList(const QString& id, int index);
    // The editor on the option's list (when it's off, the list it had last
    // here), or the host's list, read-only.
    void openStageList(const QString& id);
    // Read-only: the room's list's name for a stage list option, in this
    // client's language when it's one of its pack's preset lists; empty for
    // none.
    QString roomListName(const QString& id) const;
    // Turns one option on or off, with what it needs or what needs it.
    void toggle(const QString& id, bool on);
    void refresh();
    void apply();
    // The line at the bottom: what went wrong, else the help of what's hovered
    // or has the keyboard's focus (disabled too), else the last note.
    void setHelp(QWidget* widget, const QString& text);
    void setNote(const QString& text);
    void setError(const QString& text);
    void showHelp();
    QString limitText() const;
    // The option's name in this client's language.
    QString labelOf(const QString& id) const;
    QStringList selectionAfterToggle(const QString& id, bool on) const;

    // Save the current options under a name.
    void openSaveBar();
    void closeSaveBar();
    void checkSaveName();
    // Why the switches can't be saved as they are (none on, already in the
    // list, or read-only: options this client's packs don't have); empty
    // when they can.
    QString saveBlocker() const;
    void saveAs();
    // Save: over the saved set that's open, when the switches differ from it.
    void save();
    void replaceSaved(int index, const QString& name);
    // That set's index in m_saved, or -1 when there's nothing to save over.
    int changedSaved() const;
    void storeSaved(const QString& note);
    // The button Enter presses: the open edit's, else Apply.
    void setEnterButton(LobbyButton* button);
    const SavedGameSettings* savedMatching(const QStringList& ids, const GameOptionLists& lists) const;

    GameSettingsCatalog m_catalog;
    bool m_editable = false;
    int m_limit = CoreGameOptionsMaxOptions;
    QStringList m_on;
    GameOptionLists m_lists;
    std::vector<Row> m_rows;
    std::vector<StageRow> m_stageRows;
    QString m_romPath;
    QString m_listsUnavailable;
    QPointer<QDialog> m_stageDialog;
    QString m_stageDialogId;
    // ids -> options that need it (the reverse of Requires)
    QHash<QString, QStringList> m_neededBy;
    std::function<bool(const QStringList&, const GameOptionLists&, QString&)> m_check;

    // Names on the left, fields on the right; m_formRows rows so far.
    QGridLayout* m_form = nullptr;
    int m_formRows = 0;
    // The left column's names, sized together by fitFormLabels.
    QList<QLabel*> m_formLabels;
    QScrollArea* m_scroll = nullptr;
    SelectorRow m_selectors[SelectorCount];
    // The stage list's row under Stage select, shown while it's Custom.
    QLabel* m_stageListLabel = nullptr;
    QButtonGroup* m_characterMode = nullptr;
    QButtonGroup* m_regionMode = nullptr;
    QButtonGroup* m_stageMode = nullptr;
    QString m_gameName;
    // Read-only: the row of options this client's packs don't have.
    QLabel* m_otherLabel = nullptr;
    QWidget* m_otherBox = nullptr;
    QVBoxLayout* m_otherList = nullptr;
    QWidget* m_strip = nullptr;
    // The height fitToContent gave the dialog last (0 before it's shown), and
    // the height it wanted then.
    int m_fittedHeight = 0;
    int m_fittedWanted = 0;
    bool m_fitQueued = false;
    QLabel* m_help = nullptr;
    QPointer<QWidget> m_hovered;
    QPointer<QWidget> m_focused;
    QString m_note;
    QString m_error;
    QString m_limitNote;
    LobbyButton* m_applyButton = nullptr;
    // Apply, or Close in the read-only view: what Enter presses otherwise.
    LobbyButton* m_mainButton = nullptr;

    // Read-only: what showRoomOptions was last given. Every option id in the
    // room's order, the labels of those this client's packs don't have, and
    // the room's preset name.
    bool m_roomShown = false;
    QStringList m_roomIds;
    QStringList m_otherLabels;
    QString m_roomPresetLabel;
    bool m_roomSavedByHost = false;
    // Stage list option id -> the room's name for its list (id, label).
    QMap<QString, QPair<QString, QString>> m_roomListNames;

    QString m_romMd5;
    QList<SavedGameSettings> m_saved;
    // The saved set the switches came from, or were last saved as.
    QString m_openedId;
    LobbyButton* m_saveAsButton = nullptr;
    LobbyButton* m_saveButton = nullptr;
    QWidget* m_saveBar = nullptr;
    QLineEdit* m_saveName = nullptr;
    LobbyButton* m_saveConfirm = nullptr;
    QLabel* m_saveMessage = nullptr;
    QHBoxLayout* m_footer = nullptr;
};

} // namespace Dialog
} // namespace UserInterface

#endif // NETPLAY
#endif // GAMESETTINGSDIALOG_HPP
