#ifdef NETPLAY

#include "GameSettingsDialog.hpp"

#include "CreateRoomDialog.hpp"
#include "LobbyTheme.hpp"
#include "LobbyWidgets.hpp"
#include "StageListDialog.hpp"

#include "Utilities/Translation.hpp"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QGridLayout>
#include <QHeaderView>
#include <QTreeView>
#include <QHBoxLayout>
#include <QIcon>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QScrollArea>
#include <QSet>
#include <QSettings>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QStyle>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

using namespace UserInterface::Dialog;

namespace
{
// Same options, in any order.
bool sameSet(const QStringList& a, const QStringList& b)
{
    return a.size() == b.size() && QSet<QString>(a.begin(), a.end()) == QSet<QString>(b.begin(), b.end());
}
bool remixOption(const CoreGameOptionInfo* option)
{
    return option && option->PackId == "smash-remix-2.0.1";
}

// The Japanese roster is part of the two visible choices, but travels as a
// separate option so guests and replays apply the existing roster patches.
void updateJapaneseRoster(const GameSettingsCatalog& catalog, QStringList& ids)
{
    if (!remixOption(catalog.option("j-variants")))
        return;
    ids.removeAll("j-variants");
    if (ids.contains("j-gameplay") && ids.contains("vanilla-css"))
        ids << "j-variants";
}
} // namespace

//
// GameSettingsChoice
//

QString GameSettingsChoice::data() const
{
    switch (Type)
    {
    case Kind::Preset:
        return QStringLiteral("preset:") + Id;
    case Kind::Saved:
        return QStringLiteral("saved:") + Id;
    case Kind::Custom:
        return QStringLiteral("custom");
    case Kind::Default:
        break;
    }
    return QStringLiteral("default");
}

QVariantMap GameSettingsChoice::settingsValues() const
{
    static const char* const kinds[] = { "default", "preset", "saved", "custom" };
    return {
        { QStringLiteral("GameSettings"), QString::fromLatin1(kinds[int(Type)]) },
        { QStringLiteral("GameSettingsPreset"), Type == Kind::Preset ? Id : QString() },
        { QStringLiteral("GameSettingsSaved"), Type == Kind::Saved ? Id : QString() },
        { QStringLiteral("GameOptions"), Options },
        { QStringLiteral("GameOptionLists"), GameSettingsCatalog::listsToJson(Lists) },
    };
}

//
// StageListChoice
//

QString StageListChoice::data() const
{
    switch (Type)
    {
    case Kind::Preset:
        return QStringLiteral("preset:") + Id;
    case Kind::Saved:
        return QStringLiteral("saved:") + Id;
    case Kind::Custom:
        return QStringLiteral("custom");
    case Kind::Off:
        break;
    }
    return QStringLiteral("off");
}

QString StageListChoice::presetId() const
{
    switch (Type)
    {
    case Kind::Preset:
        return Id;
    case Kind::Saved:
        // Like a saved set's: other clients tell it from a preset list by it.
        return QStringLiteral("user-") + Id;
    case Kind::Custom:
    case Kind::Off:
        break;
    }
    return QString();
}

//
// GameSettingsCatalog
//

GameSettingsCatalog GameSettingsCatalog::forRom(const QString& romMd5)
{
    GameSettingsCatalog catalog;
    if (romMd5.isEmpty())
        return catalog;
    catalog.RomMd5 = romMd5;
    const std::string md5 = romMd5.toStdString();
    catalog.Options = CoreGetGameOptions(md5, language());
    if (catalog.Options.empty())
        return catalog;
    catalog.Groups = CoreGetGameOptionGroups(md5, language());
    catalog.Presets = CoreGetGameOptionPresets(md5, language());
    return catalog;
}

const std::string& GameSettingsCatalog::language()
{
    static const std::string language = Translation::ResolvedLanguage().toStdString();
    return language;
}

const CoreGameOptionInfo* GameSettingsCatalog::option(const QString& id) const
{
    const std::string key = id.toStdString();
    for (const CoreGameOptionInfo& info : Options)
    {
        if (info.Id == key)
            return &info;
    }
    return nullptr;
}

const CoreGameOptionPresetInfo* GameSettingsCatalog::preset(const QString& id) const
{
    const std::string key = id.toStdString();
    for (const CoreGameOptionPresetInfo& info : Presets)
    {
        if (info.Id == key)
            return &info;
    }
    return nullptr;
}

const CoreGameOptionPresetInfo* GameSettingsCatalog::presetOrAlias(const QString& id) const
{
    if (const CoreGameOptionPresetInfo* info = preset(id))
        return info;
    const std::string key = id.toStdString();
    for (const CoreGameOptionPresetInfo& info : Presets)
    {
        if (std::find(info.Aliases.begin(), info.Aliases.end(), key) != info.Aliases.end())
            return &info;
    }
    return nullptr;
}

QStringList GameSettingsCatalog::extraOptionIds(const CoreGameOptionPresetInfo& preset, int players)
{
    QStringList ids;
    for (const CoreGameOptionPresetExtra& rule : preset.WithPlayers)
    {
        if (players < rule.MinPlayers)
            continue;
        for (const std::string& id : rule.Options)
            ids << QString::fromStdString(id);
    }
    return ids;
}

QStringList GameSettingsCatalog::matchOptions(const QStringList& on, const QString& presetId, int players) const
{
    const CoreGameOptionPresetInfo* info = presetId.isEmpty() ? nullptr : preset(presetId);
    if (!info || !sameSet(optionIds(*info), on))
        return on;
    const QStringList extra = extraOptionIds(*info, players);
    return extra.isEmpty() ? on : ordered(on + extra);
}

QStringList GameSettingsCatalog::blankSaveOptions(const QStringList& ids) const
{
    QStringList out;
    for (const QString& id : ids)
    {
        const CoreGameOptionInfo* info = option(id);
        if (info && info->NeedsBlankSave)
            out << id;
    }
    return out;
}

QString GameSettingsCatalog::withPlayersText(const CoreGameOptionPresetInfo& preset) const
{
    QStringList lines;
    const QString name = QString::fromStdString(preset.Label);
    for (const CoreGameOptionPresetExtra& rule : preset.WithPlayers)
    {
        // The pack's words for what the options do, else their names; hidden
        // ones are never named.
        QString what = QString::fromStdString(rule.Description);
        const bool described = !what.isEmpty();
        if (!described)
        {
            QStringList ids;
            for (const std::string& id : rule.Options)
                ids << QString::fromStdString(id);
            what = labels(visible(ids)).join(QStringLiteral(", "));
        }
        if (what.isEmpty())
            continue;
        // Rooms have at most 4 seats, so "4 or more" would read oddly.
        if (described)
            lines << (rule.MinPlayers >= 4
                          ? tr("With 4 players in the match, %1 %2.", "%2: what the preset does then").arg(name, what)
                          : tr("With %1 or more players in the match, %2 %3.", "%3: what the preset does then")
                                .arg(QString::number(rule.MinPlayers), name, what));
        else
            lines << (rule.MinPlayers >= 4 ? tr("With 4 players in the match, %1 also turns on %2.").arg(name, what)
                                           : tr("With %1 or more players in the match, %2 also turns on %3.")
                                                 .arg(QString::number(rule.MinPlayers), name, what));
    }
    return lines.join(QLatin1Char('\n'));
}

const CoreGameOptionPresetInfo* GameSettingsCatalog::presetFor(const QStringList& ids, const GameOptionLists& lists) const
{
    if (ids.isEmpty())
        return nullptr;
    QStringList sorted = ids;
    sorted.sort();
    sorted.removeDuplicates();
    const GameOptionLists wanted = listsFor(sorted, lists);
    for (const CoreGameOptionPresetInfo& info : Presets)
    {
        QStringList presetIds = optionIds(info);
        presetIds.sort();
        if (presetIds == sorted && presetLists(info) == wanted)
            return &info;
    }
    return nullptr;
}

GameOptionLists GameSettingsCatalog::presetLists(const CoreGameOptionPresetInfo& preset)
{
    GameOptionLists lists;
    for (const auto& [id, code] : preset.Lists)
        lists.insert(QString::fromStdString(id), QString::fromStdString(code));
    return lists;
}

bool GameSettingsCatalog::isHidden(const QString& id) const
{
    const CoreGameOptionInfo* info = option(id);
    return info && info->Hidden;
}

QStringList GameSettingsCatalog::visible(const QStringList& ids) const
{
    QStringList out;
    for (const QString& id : ids)
    {
        if (!isHidden(id))
            out << id;
    }
    return out;
}

QStringList GameSettingsCatalog::ordered(const QStringList& ids) const
{
    QStringList out;
    for (const CoreGameOptionInfo& info : Options)
    {
        const QString id = QString::fromStdString(info.Id);
        if (ids.contains(id))
            out << id;
    }
    return out;
}

QStringList GameSettingsCatalog::fromStored(const QStringList& ids, GameOptionLists* lists) const
{
    // The pack says what an old id is now: Vanilla only is Vanilla CSS,
    // Dream Land only the Stage list on its Dream Land only list with Skip
    // stage select.
    QStringList mapped;
    for (const QString& id : ids)
    {
        if (option(id))
        {
            mapped << id;
            continue;
        }
        const std::string key = id.toStdString();
        for (const CoreGameOptionInfo& info : Options)
        {
            for (const CoreGameOptionAlias& alias : info.Aliases)
            {
                if (alias.Id != key)
                    continue;
                const QString to = QString::fromStdString(info.Id);
                mapped << to;
                for (const std::string& with : alias.With)
                    mapped << QString::fromStdString(with);
                // A list already remembered for the option stays.
                if (lists && !alias.StageListPreset.empty() && lists->value(to).isEmpty())
                    lists->insert(to, stageListPresetCode(to, QString::fromStdString(alias.StageListPreset)));
            }
        }
    }
    if (remixOption(option("j-variants")) && mapped.contains("j-variants"))
        mapped << "j-gameplay"; // Old saved sets could pick J variants independently.
    if (remixOption(option("team-battle")))
        mapped.removeAll("team-battle");
    updateJapaneseRoster(*this, mapped);
    return ordered(mapped);
}

QString GameSettingsCatalog::problemWith(const QStringList& ids) const
{
    if (ids.size() > CoreGameOptionsMaxOptions)
        return tr("It has more than %1 options on.").arg(CoreGameOptionsMaxOptions);
    for (const QString& id : ids)
    {
        const CoreGameOptionInfo* info = option(id);
        if (!info)
            continue;
        for (const std::string& required : info->Requires)
        {
            const QString requiredId = QString::fromStdString(required);
            if (!ids.contains(requiredId))
                return tr("%1 needs %2, which is off.").arg(labels({ id }).value(0), labels({ requiredId }).value(0));
        }
        for (const std::string& conflict : info->Conflicts)
        {
            const QString conflictId = QString::fromStdString(conflict);
            if (ids.contains(conflictId))
                return tr("%1 and %2 can't be on together.").arg(labels({ id }).value(0), labels({ conflictId }).value(0));
        }
    }
    return QString();
}

QStringList GameSettingsCatalog::optionIds(const CoreGameOptionPresetInfo& preset)
{
    QStringList ids;
    for (const std::string& id : preset.Options)
        ids << QString::fromStdString(id);
    return ids;
}

QStringList GameSettingsCatalog::labels(const QStringList& ids) const
{
    QStringList out;
    for (const QString& id : ids)
    {
        const CoreGameOptionInfo* info = option(id);
        out << (info ? QString::fromStdString(info->Label) : id);
    }
    return out;
}

QStringList GameSettingsCatalog::labels(const QStringList& ids, const GameOptionLists& lists) const
{
    QStringList out = labels(ids);
    for (int i = 0; i < ids.size(); ++i)
    {
        const QString list = takesList(ids.at(i)) ? stageListText(ids.at(i), lists.value(ids.at(i))) : QString();
        if (!list.isEmpty())
            out[i] = QStringLiteral("%1 (%2)").arg(out.at(i), list);
    }
    return out;
}

bool GameSettingsCatalog::takesList(const QString& id) const
{
    const CoreGameOptionInfo* info = option(id);
    return info && info->StageList;
}

bool GameSettingsCatalog::stageList(const QString& id, CoreStageListInfo& info) const
{
    if (!takesList(id) || Options.empty())
        return false;
    // Any of the options knows the ROM: every one of them is for it.
    return CoreGetStageList(RomMd5.toStdString(), id.toStdString(), language(), info);
}

int GameSettingsCatalog::stageCount(const QString& id, const QString& code) const
{
    CoreStageListInfo info;
    return stageList(id, info) ? info.stageCount(stageListEntries(info, code)) : 0;
}

GameOptionLists GameSettingsCatalog::listsFor(const QStringList& ids, const GameOptionLists& lists) const
{
    GameOptionLists out;
    for (const QString& id : ids)
    {
        if (takesList(id) && !lists.value(id).isEmpty())
            out.insert(id, lists.value(id));
    }
    return out;
}

QString GameSettingsCatalog::listsProblem(const QStringList& ids, const GameOptionLists& lists) const
{
    for (const QString& id : ids)
    {
        if (!takesList(id))
            continue;
        const QString name = labels({ id }).value(0);
        if (lists.value(id).isEmpty())
            return tr("%1 has no stages picked.").arg(name);
        if (stageCount(id, lists.value(id)) == 0)
            return tr("%1's list can't be read by your game options pack.").arg(name);
    }
    return QString();
}

GameOptionLists GameSettingsCatalog::listsFromJson(const QString& json)
{
    GameOptionLists lists;
    const QJsonObject o = QJsonDocument::fromJson(json.toUtf8()).object();
    for (auto it = o.begin(); it != o.end(); ++it)
    {
        if (it.value().isString() && !it.value().toString().isEmpty())
            lists.insert(it.key(), it.value().toString());
    }
    return lists;
}

QString GameSettingsCatalog::listsToJson(const GameOptionLists& lists)
{
    if (lists.isEmpty())
        return QString();
    QJsonObject o;
    for (auto it = lists.cbegin(); it != lists.cend(); ++it)
        o[it.key()] = it.value();
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

QList<SavedStageList> GameSettingsCatalog::savedStageLists(const QString& id) const
{
    CoreStageListInfo info;
    return stageList(id, info) ? StageListDialog::savedLists(RomMd5, info) : QList<SavedStageList>();
}

QString GameSettingsCatalog::stageListPresetCode(const QString& id, const QString& presetId) const
{
    CoreStageListInfo info;
    const CoreStageListPreset* preset = stageList(id, info) ? info.preset(presetId.toStdString()) : nullptr;
    return preset ? QString::fromStdString(CoreEncodeStageList(info, preset->Stages)) : QString();
}

StageListChoice GameSettingsCatalog::stageListChoiceFor(const QString& id, const QString& code,
                                                        const QList<SavedStageList>& saved, const QString& savedHint) const
{
    StageListChoice choice;
    CoreStageListInfo info;
    const std::vector<CoreStageListEntry> entries = stageList(id, info) ? stageListEntries(info, code)
                                                                        : std::vector<CoreStageListEntry>();
    if (entries.empty())
        return choice;
    // Codes are canonical: the same list always has the same code.
    choice.Code = QString::fromStdString(CoreEncodeStageList(info, entries));
    for (const CoreStageListPreset& preset : info.Presets)
    {
        if (preset.Stages == entries)
        {
            choice.Type = StageListChoice::Kind::Preset;
            choice.Id = QString::fromStdString(preset.Id);
            return choice;
        }
    }
    const SavedStageList* match = nullptr;
    for (const SavedStageList& list : saved)
    {
        if ((!match || list.Id == savedHint) && stageListEntries(info, list.Code) == entries)
            match = &list;
    }
    choice.Type = match ? StageListChoice::Kind::Saved : StageListChoice::Kind::Custom;
    choice.Id = match ? match->Id : QString();
    return choice;
}

StageListChoice GameSettingsCatalog::stageListChoiceFromData(const QString& id, const QString& data,
                                                             const QList<SavedStageList>& saved) const
{
    StageListChoice choice;
    QString code;
    if (data.startsWith(QLatin1String("preset:")))
    {
        code = stageListPresetCode(id, data.mid(7));
    }
    else if (data.startsWith(QLatin1String("saved:")))
    {
        for (const SavedStageList& list : saved)
        {
            if (list.Id == data.mid(6))
                code = list.Code;
        }
    }
    if (code.isEmpty())
        return choice;
    choice = stageListChoiceFor(id, code, saved, data.startsWith(QLatin1String("saved:")) ? data.mid(6) : QString());
    return choice;
}

QString GameSettingsCatalog::stageListName(const QString& id, const StageListChoice& choice,
                                           const QList<SavedStageList>& saved) const
{
    if (choice.Type == StageListChoice::Kind::Preset)
    {
        CoreStageListInfo info;
        const CoreStageListPreset* preset = stageList(id, info) ? info.preset(choice.Id.toStdString()) : nullptr;
        return preset ? QString::fromStdString(preset->Label) : QString();
    }
    if (choice.Type == StageListChoice::Kind::Saved)
    {
        for (const SavedStageList& list : saved)
        {
            if (list.Id == choice.Id)
                return list.Name;
        }
    }
    return QString();
}

QString GameSettingsCatalog::stageListText(const QString& id, const QString& code) const
{
    const QList<SavedStageList> saved = savedStageLists(id);
    const StageListChoice choice = stageListChoiceFor(id, code, saved);
    if (choice.Type == StageListChoice::Kind::Off)
        return QString();
    const QString name = stageListName(id, choice, saved);
    return !name.isEmpty() ? name : stageCountText(stageCount(id, code));
}

QList<GameSettingsListItem> GameSettingsCatalog::stageListItems(const QString& id, const QList<SavedStageList>& saved,
                                                                const StageListChoice& current, int* currentIndex) const
{
    CoreStageListInfo info;
    stageList(id, info);
    QList<GameSettingsListItem> items;
    items.append({ tr("Off", "a stage list option that isn't on"), QStringLiteral("off"),
                   tr("The game's own stage select.") });
    for (const CoreStageListPreset& preset : info.Presets)
    {
        const QString tip = preset.Description.empty() ? stageListCountText(info, preset.Stages)
                                                       : QString::fromStdString(preset.Description);
        items.append({ QString::fromStdString(preset.Label), QStringLiteral("preset:") + QString::fromStdString(preset.Id), tip });
    }
    // The host's own, set apart from the pack's.
    if (!saved.isEmpty())
    {
        items.append({ QString(), QString(), QString(), false, true });
        for (const SavedStageList& list : saved)
            items.append({ list.Name, QStringLiteral("saved:") + list.Id,
                           tr("Your saved list: %1").arg(stageListCountText(info, stageListEntries(info, list.Code))) });
    }
    // A list made with Customize... that's none of the above, only while
    // it's the one picked.
    if (current.Type == StageListChoice::Kind::Custom)
    {
        const std::vector<CoreStageListEntry> entries = stageListEntries(info, current.Code);
        items.append({ QString(), QString(), QString(), false, true });
        items.append({ tr("Custom (%1)", "a stage list that isn't a preset or saved, with how many stages it has")
                           .arg(stageCountText(info.stageCount(entries))),
                       QStringLiteral("custom"), stageListCountText(info, entries) });
    }
    if (currentIndex)
    {
        const QString data = current.data();
        *currentIndex = 0;
        for (int i = 0; i < items.size(); ++i)
        {
            if (!items.at(i).Separator && items.at(i).Data == data)
                *currentIndex = i;
        }
    }
    return items;
}

QList<SavedGameSettings> GameSettingsCatalog::savedSets(const QString& romMd5) const
{
    QList<SavedGameSettings> sets;
    if (romMd5.isEmpty() || isEmpty())
        return sets;
    QSettings s("RMG-K", "n02");
    s.beginGroup(CreateRoomDialog::romSettingsGroup(romMd5));
    const QJsonArray list = QJsonDocument::fromJson(s.value("SavedGameSettings").toString().toUtf8()).array();
    s.endGroup();
    for (const QJsonValue& value : list)
    {
        const QJsonObject o = value.toObject();
        SavedGameSettings set;
        set.Id = o.value("id").toString();
        // Hand-edited entries the lobby wouldn't take are left out.
        static const QRegularExpression idPattern(QStringLiteral("^[0-9a-f]{8}$"));
        QString error;
        set.Name = cleanSavedName(o.value("name").toString(), &error);
        if (!idPattern.match(set.Id).hasMatch() || set.Name.isEmpty() || findSaved(sets, set.Id))
            continue;
        QStringList stored;
        for (const QJsonValue& id : o.value("options").toArray())
            stored << id.toString();
        GameOptionLists lists;
        const QJsonObject storedLists = o.value("lists").toObject();
        for (auto it = storedLists.begin(); it != storedLists.end(); ++it)
            lists.insert(it.key(), it.value().toString());
        // A set saved with an option that's a stage list now gets its list.
        set.Options = fromStored(stored, &lists);
        set.Lists = listsFor(set.Options, lists);
        set.Problem = set.Options.isEmpty() ? tr("None of its options are in your game options packs any more.")
                                            : problemWith(set.Options);
        if (set.Problem.isEmpty())
            set.Problem = listsProblem(set.Options, set.Lists);
        sets << set;
    }
    std::sort(sets.begin(), sets.end(), [](const SavedGameSettings& a, const SavedGameSettings& b) {
        const int byName = QString::localeAwareCompare(a.Name.toCaseFolded(), b.Name.toCaseFolded());
        return byName != 0 ? byName < 0 : a.Id < b.Id;
    });
    return sets;
}

void GameSettingsCatalog::storeSavedSets(const QString& romMd5, const QList<SavedGameSettings>& sets)
{
    QJsonArray list;
    for (const SavedGameSettings& set : sets)
    {
        QJsonObject o;
        o["id"] = set.Id;
        o["name"] = set.Name;
        o["options"] = QJsonArray::fromStringList(set.Options);
        if (!set.Lists.isEmpty())
        {
            QJsonObject lists;
            for (auto it = set.Lists.cbegin(); it != set.Lists.cend(); ++it)
                lists[it.key()] = it.value();
            o["lists"] = lists;
        }
        list.append(o);
    }
    QSettings s("RMG-K", "n02");
    s.beginGroup(CreateRoomDialog::romSettingsGroup(romMd5));
    if (list.isEmpty())
        s.remove("SavedGameSettings");
    else
        s.setValue("SavedGameSettings", QString::fromUtf8(QJsonDocument(list).toJson(QJsonDocument::Compact)));
    s.endGroup();
}

const SavedGameSettings* GameSettingsCatalog::findSaved(const QList<SavedGameSettings>& sets, const QString& id)
{
    for (const SavedGameSettings& set : sets)
    {
        if (set.Id == id)
            return &set;
    }
    return nullptr;
}

QString GameSettingsCatalog::cleanSavedName(const QString& text, QString* error)
{
    // The lobby's rules for a preset's label (it refuses the whole change
    // otherwise): 1 to 48 characters, trimmed, no control, line break or
    // direction characters.
    const QString name = text.trimmed();
    if (name.isEmpty())
    {
        *error = tr("Give these settings a name.");
        return QString();
    }
    const QList<uint> points = name.toUcs4();
    if (points.size() > MaxSavedNameLength)
    {
        *error = tr("A name can be up to %1 characters long.").arg(MaxSavedNameLength);
        return QString();
    }
    for (const uint c : points)
    {
        if (c < 0x20 || (c >= 0x7f && c <= 0x9f) || c == 0x2028 || c == 0x2029 || (c >= 0x202a && c <= 0x202e) ||
            (c >= 0x2066 && c <= 0x2069) || c == 0xfffd)
        {
            *error = tr("A name can't have line breaks or other control characters.");
            return QString();
        }
    }
    error->clear();
    return name;
}

QString GameSettingsCatalog::savedNameFor(const QString& text, QString* error) const
{
    const QString name = cleanSavedName(text, error);
    if (name.isEmpty())
        return name;
    // Not one of the list's own entries, which it would pass for.
    QStringList taken = { tr("Default"), QStringLiteral("Default"), tr("Custom"), QStringLiteral("Custom") };
    for (const CoreGameOptionPresetInfo& preset : Presets)
        taken << QString::fromStdString(preset.Label) << QString::fromStdString(preset.EnglishLabel);
    for (const QString& other : std::as_const(taken))
    {
        if (name.compare(other, Qt::CaseInsensitive) == 0)
        {
            *error = tr("\"%1\" is already one of the Game settings list's entries.").arg(other);
            return QString();
        }
    }
    error->clear();
    return name;
}

QString GameSettingsCatalog::newSavedId(const QList<SavedGameSettings>& sets)
{
    QString id;
    do
        id = QStringLiteral("%1").arg(QRandomGenerator::global()->generate(), 8, 16, QLatin1Char('0'));
    while (findSaved(sets, id));
    return id;
}

GameSettingsChoice GameSettingsCatalog::choiceFor(const QStringList& on, const GameOptionLists& lists,
                                                  const QList<SavedGameSettings>& saved, const QString& savedHint) const
{
    GameSettingsChoice choice;
    choice.Options = ordered(on);
    choice.Lists = listsFor(choice.Options, lists);
    if (choice.Options.isEmpty())
        return choice;
    // A preset with a stage list option has its own list too.
    if (const CoreGameOptionPresetInfo* info = presetFor(choice.Options, choice.Lists))
    {
        choice.Type = GameSettingsChoice::Kind::Preset;
        choice.Id = QString::fromStdString(info->Id);
        return choice;
    }
    const auto matches = [&](const SavedGameSettings& set) {
        return set.Problem.isEmpty() && sameSet(set.Options, choice.Options) && set.Lists == choice.Lists;
    };
    const SavedGameSettings* hinted = savedHint.isEmpty() ? nullptr : findSaved(saved, savedHint);
    const SavedGameSettings* match = hinted && matches(*hinted) ? hinted : nullptr;
    for (int i = 0; !match && i < saved.size(); ++i)
        match = matches(saved.at(i)) ? &saved.at(i) : nullptr;
    if (match)
    {
        choice.Type = GameSettingsChoice::Kind::Saved;
        choice.Id = match->Id;
        return choice;
    }
    choice.Type = GameSettingsChoice::Kind::Custom;
    return choice;
}

GameSettingsChoice GameSettingsCatalog::rememberedChoice(const QSettings& s, const QList<SavedGameSettings>& saved) const
{
    const QString kind = s.value("GameSettings").toString();
    if (kind == QLatin1String("default"))
        return {};
    if (kind == QLatin1String("saved"))
    {
        // Followed by its id through renames and edits; gone means Default.
        const SavedGameSettings* set = findSaved(saved, s.value("GameSettingsSaved").toString());
        return set && set->Problem.isEmpty() ? choiceFor(set->Options, set->Lists, saved, set->Id) : GameSettingsChoice();
    }
    if (kind == QLatin1String("preset"))
    {
        // By id, so it gets the options the pack gives it now. An id the pack
        // retired names the preset that took its place (1v1 Vanilla is
        // Vanilla Tournament now).
        if (const CoreGameOptionPresetInfo* info = presetOrAlias(s.value("GameSettingsPreset").toString()))
            return choiceFor(optionIds(*info), presetLists(*info), saved);
    }
    // Custom, or a room from before presets that only kept the options.
    GameOptionLists storedLists = listsFromJson(s.value("GameOptionLists").toString());
    const QStringList stored = fromStored(s.value("GameOptions").toStringList(), &storedLists);
    const GameOptionLists lists = listsFor(stored, storedLists);
    return problemWith(stored).isEmpty() && listsProblem(stored, lists).isEmpty() ? choiceFor(stored, lists, saved)
                                                                                  : GameSettingsChoice();
}

GameSettingsChoice GameSettingsCatalog::choiceFromData(const QString& data, const QList<SavedGameSettings>& saved,
                                                       const QStringList& custom, const GameOptionLists& customLists) const
{
    GameSettingsChoice choice;
    if (data.startsWith(QLatin1String("preset:")))
    {
        if (const CoreGameOptionPresetInfo* info = preset(data.mid(7)))
        {
            choice.Type = GameSettingsChoice::Kind::Preset;
            choice.Id = QString::fromStdString(info->Id);
            choice.Options = optionIds(*info);
            choice.Lists = presetLists(*info);
        }
    }
    else if (data.startsWith(QLatin1String("saved:")))
    {
        const SavedGameSettings* set = findSaved(saved, data.mid(6));
        if (set && set->Problem.isEmpty())
        {
            choice.Type = GameSettingsChoice::Kind::Saved;
            choice.Id = set->Id;
            choice.Options = set->Options;
            choice.Lists = set->Lists;
        }
    }
    else if (data == QLatin1String("custom") && !custom.isEmpty())
    {
        choice.Type = GameSettingsChoice::Kind::Custom;
        choice.Options = ordered(custom);
        choice.Lists = listsFor(choice.Options, customLists);
    }
    return choice;
}

QList<GameSettingsListItem> GameSettingsCatalog::listItems(const QList<SavedGameSettings>& saved,
                                                           const GameSettingsChoice& current, int limit,
                                                           int* currentIndex) const
{
    const QString tooMany = tr("This lobby server takes at most %1 game options.").arg(limit);
    // A stage list says its name, or how many stages it has, as the room's
    // tag does.
    const auto withStages = [this](const QString& text, const GameOptionLists& lists) {
        QString out = text;
        for (auto it = lists.cbegin(); it != lists.cend(); ++it)
        {
            const QString list = stageListText(it.key(), it.value());
            if (!list.isEmpty())
                out += QStringLiteral(" · ") + list;
        }
        return out;
    };
    QList<GameSettingsListItem> items;
    items.append({ tr("Default"), QStringLiteral("default"), QString() });
    for (const CoreGameOptionPresetInfo& info : Presets)
    {
        const bool fits = int(info.Options.size()) <= limit;
        items.append({ QString::fromStdString(info.Label), QStringLiteral("preset:") + QString::fromStdString(info.Id),
                       fits ? QString::fromStdString(info.Description) : tooMany, fits });
    }
    for (const SavedGameSettings& set : saved)
    {
        const bool fits = set.Options.size() <= limit;
        const QString tip = !set.Problem.isEmpty() ? tr("Can't be used: %1").arg(set.Problem)
                          : !fits ? tooMany
                                  : tr("Your saved settings: %1").arg(labels(visible(set.Options), set.Lists).join(QStringLiteral(", ")));
        items.append({ withStages(set.Name, set.Lists), QStringLiteral("saved:") + set.Id, tip, set.Problem.isEmpty() && fits });
    }
    // A set made with Customize... that's none of the above, only while it's
    // the one picked.
    if (current.Type == GameSettingsChoice::Kind::Custom)
    {
        // Hidden options aren't counted or named.
        const QStringList shown = visible(current.Options);
        items.append({ withStages(tr("Custom (%1)", "game settings that aren't a preset, with how many options are on")
                                      .arg(shown.size()), current.Lists),
                       QStringLiteral("custom"), labels(shown, current.Lists).join(QStringLiteral(", ")) });
    }
    if (currentIndex)
    {
        const QString data = current.data();
        *currentIndex = 0;
        for (int i = 0; i < items.size(); ++i)
        {
            if (!items.at(i).Separator && items.at(i).Data == data)
                *currentIndex = i;
        }
    }
    return items;
}

bool GameSettingsCatalog::fillList(QComboBox* combo, const QList<GameSettingsListItem>& items)
{
    auto* model = qobject_cast<QStandardItemModel*>(combo->model());
    bool same = model && items.size() == combo->count();
    for (int i = 0; same && i < items.size(); ++i)
    {
        const GameSettingsListItem& item = items.at(i);
        const bool separator = combo->itemData(i, Qt::AccessibleDescriptionRole).toString() == QLatin1String("separator");
        same = separator == item.Separator &&
            (separator || (combo->itemText(i) == item.Text && combo->itemData(i).toString() == item.Data &&
                           combo->itemData(i, Qt::ToolTipRole).toString() == item.Tip &&
                           model->item(i)->isEnabled() == item.Enabled));
    }
    if (same)
        return false;
    const QSignalBlocker blocker(combo);
    combo->clear();
    for (const GameSettingsListItem& item : items)
    {
        if (item.Separator)
        {
            combo->insertSeparator(combo->count());
            continue;
        }
        combo->addItem(item.Text, item.Data);
        const int index = combo->count() - 1;
        combo->setItemData(index, item.Tip, Qt::ToolTipRole);
        if (!item.Enabled && model)
            model->item(index)->setEnabled(false);
    }
    return true;
}

GameSettingsCombo::GameSettingsCombo(QWidget* parent)
    : LobbyComboBox(parent), m_list(new QTreeView(this))
{
    m_list->setHeaderHidden(true);
    m_list->setRootIsDecorated(false);
    m_list->setItemsExpandable(false);
    m_list->setAllColumnsShowFocus(true);
    m_list->setSelectionBehavior(QAbstractItemView::SelectRows);
    setView(m_list);
    // The item view draws the border. Suppress the extra native popup frame.
    auto* popup = qobject_cast<QFrame*>(m_list->window());
    if (popup && popup->windowType() == Qt::Popup)
    {
        popup->setObjectName("GameSettingsPopup");
        popup->setFrameShape(QFrame::NoFrame);
        popup->setWindowFlags(popup->windowFlags() | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint);
    }
    m_list->installEventFilter(this);
}

bool GameSettingsCombo::setItems(const QString& romMd5, const QList<GameSettingsListItem>& items)
{
    m_romMd5 = romMd5;
    if (!GameSettingsCatalog::fillList(this, items))
        return false;

    auto* rows = static_cast<QStandardItemModel*>(model());
    rows->setColumnCount(2);
    constexpr int buttonSize = 26;
    bool hasActions = false;
    for (int i = 0; i < count(); ++i)
    {
        const QString data = itemData(i).toString();
        const bool saved = data.startsWith(QLatin1String("saved:"));
        m_list->setFirstColumnSpanned(i, {}, !saved);
        if (!saved)
            continue;

        hasActions = true;
        const QString id = data.mid(6);
        auto* cell = new QStandardItem;
        cell->setFlags(Qt::ItemIsEnabled);
        cell->setSizeHint(QSize(buttonSize * 2 + 4, buttonSize));
        rows->setItem(i, 1, cell);
        auto* actions = new QWidget(m_list->viewport());
        auto* layout = new QHBoxLayout(actions);
        layout->setContentsMargins(0, 0, 2, 0);
        layout->setSpacing(2);
        const auto addButton = [&](const QString& icon, const QString& label, bool remove) {
            auto* button = new IconButton(icon, buttonSize, actions);
            button->setAccessibleName(label);
            button->setToolTip(label);
            if (remove)
                setToolTipWhenElided(button, [this, i]() {
                    return m_list->sizeHintForIndex(model()->index(i, 0)).width() > m_list->columnWidth(0);
                });
            button->setFocusPolicy(Qt::StrongFocus);
            layout->addWidget(button);
            connect(button, &QToolButton::clicked, this, [this, id, remove]() { manageSaved(id, remove); });
        };
        addButton(QStringLiteral("edit-line"), GameSettingsDialog::tr("Rename %1").arg(itemText(i)), false);
        addButton(QStringLiteral(":/icons/black/svg/delete-bin-line.svg"), GameSettingsDialog::tr("Delete %1").arg(itemText(i)), true);
        m_list->setIndexWidget(cell->index(), actions);
    }
    auto* header = m_list->header();
    header->setStretchLastSection(false);
    header->setSectionResizeMode(0, QHeaderView::Stretch);
    header->setSectionResizeMode(1, QHeaderView::Fixed);
    m_list->setColumnHidden(1, !hasActions);
    if (hasActions)
        m_list->setColumnWidth(1, buttonSize * 2 + 4);
    return true;
}

bool GameSettingsCombo::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == m_list && event->type() == QEvent::KeyPress)
    {
        const int key = static_cast<QKeyEvent*>(event)->key();
        const QString data = itemData(m_list->currentIndex().row()).toString();
        if ((key == Qt::Key_F2 || key == Qt::Key_Delete) && data.startsWith(QLatin1String("saved:")))
        {
            manageSaved(data.mid(6), key == Qt::Key_Delete);
            return true;
        }
    }
    return LobbyComboBox::eventFilter(watched, event);
}

void GameSettingsCombo::manageSaved(const QString& id, bool remove)
{
    hidePopup();
    const QString rom = m_romMd5;
    const auto catalog = GameSettingsCatalog::forRom(rom);
    const auto saved = catalog.savedSets(rom);
    const auto* set = GameSettingsCatalog::findSaved(saved, id);
    if (!set)
        return;

    auto* dialog = new QDialog(window());
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(remove ? GameSettingsDialog::tr("Delete %1").arg(set->Name)
                                  : GameSettingsDialog::tr("Rename %1").arg(set->Name));
    auto* layout = new QVBoxLayout(dialog);
    QLineEdit* name = nullptr;
    if (remove)
    {
        auto* question = new QLabel(GameSettingsDialog::tr("Delete \"%1\"?").arg(set->Name), dialog);
        question->setTextFormat(Qt::PlainText);
        layout->addWidget(question);
    }
    else
    {
        name = new QLineEdit(set->Name, dialog);
        name->setMaxLength(GameSettingsCatalog::MaxSavedNameLength);
        name->setMinimumWidth(240);
        name->setAccessibleName(GameSettingsDialog::tr("New name for %1").arg(set->Name));
        name->selectAll();
        layout->addWidget(name);
    }
    auto* error = new QLabel(dialog);
    error->setTextFormat(Qt::PlainText);
    error->setProperty("role", "bad");
    error->hide();
    layout->addWidget(error);
    auto* buttons = new QHBoxLayout;
    buttons->addStretch();
    auto* cancel = new LobbyButton(remove ? GameSettingsDialog::tr("Keep") : GameSettingsDialog::tr("Cancel"),
                                   LobbyButton::Kind::Ghost, dialog);
    auto* confirm = new LobbyButton(remove ? GameSettingsDialog::tr("Delete") : GameSettingsDialog::tr("Save"),
                                    remove ? LobbyButton::Kind::Danger : LobbyButton::Kind::Primary, dialog);
    buttons->addWidget(cancel);
    buttons->addWidget(confirm);
    layout->addLayout(buttons);
    connect(cancel, &QPushButton::clicked, dialog, &QDialog::reject);
    connect(confirm, &QPushButton::clicked, this, [this, dialog, name, error, rom, id, remove]() {
        const auto catalog = GameSettingsCatalog::forRom(rom);
        auto sets = catalog.savedSets(rom);
        auto it = std::find_if(sets.begin(), sets.end(), [&](const SavedGameSettings& s) { return s.Id == id; });
        if (it != sets.end())
        {
            if (remove)
                sets.erase(it);
            else
            {
                QString why;
                const QString value = catalog.savedNameFor(name->text(), &why);
                for (const auto& other : std::as_const(sets))
                {
                    if (other.Id != id && other.Name.compare(value, Qt::CaseInsensitive) == 0)
                        why = GameSettingsDialog::tr("You already have settings saved as \"%1\".").arg(other.Name);
                }
                if (value.isEmpty() || !why.isEmpty())
                {
                    error->setText(why);
                    error->show();
                    name->setFocus();
                    return;
                }
                it->Name = value;
            }
            GameSettingsCatalog::storeSavedSets(rom, sets);
        }
        dialog->accept();
        if (rom == m_romMd5)
            emit savedSetsChanged();
    });
    (remove ? cancel : confirm)->setDefault(true);
    if (name)
        name->setFocus();
    else
        cancel->setFocus();
    dialog->open();
}

//
// GameSettingsDialog
//

namespace
{
QLabel* headingLabel(const QString& text, QWidget* parent)
{
    auto* label = new QLabel(text.toUpper(), parent);
    QFont font = LobbyTheme::uiFont(10, QFont::DemiBold);
    font.setLetterSpacing(QFont::AbsoluteSpacing, 0.9);
    label->setFont(font);
    label->setProperty("role", "muted");
    return label;
}

QFrame* rule(QWidget* parent)
{
    auto* line = new QFrame(parent);
    line->setObjectName("FieldRule");
    return line;
}

QLabel* smallText(const QString& text, const char* role, QWidget* parent)
{
    auto* label = new QLabel(text, parent);
    label->setFont(LobbyTheme::uiFont(11));
    label->setProperty("role", role);
    label->setWordWrap(true);
    label->setTextFormat(Qt::PlainText);
    return label;
}

// A switch that shows a state without taking clicks, for the read-only view:
// disabled ones are drawn faded, which would hide what's on.
void makeReadOnly(QCheckBox* toggle)
{
    toggle->setAttribute(Qt::WA_TransparentForMouseEvents);
    toggle->setFocusPolicy(Qt::NoFocus);
    toggle->setCursor(Qt::ArrowCursor);
}

QString joinLabels(const QStringList& labels)
{
    return labels.join(QStringLiteral(", "));
}
} // namespace

GameSettingsDialog::GameSettingsDialog(const QString& gameName, GameSettingsCatalog catalog, const QStringList& on,
                                       const GameOptionLists& lists, bool editable, int limit, QWidget* parent)
    : QDialog(parent), m_catalog(std::move(catalog)), m_editable(editable),
      m_limit(std::clamp(limit, 1, CoreGameOptionsMaxOptions)), m_gameName(gameName)
{
    setWindowTitle(tr("Game Settings"));
    setWindowIcon(QIcon(":Resource/RMG.png"));
    setMinimumWidth(690);
    resize(820, 440);

    m_lists = lists;
    m_on = editable ? m_catalog.fromStored(on, &m_lists) : m_catalog.ordered(on);
    m_lists = m_catalog.listsFor(m_on, m_lists);
    for (const CoreGameOptionInfo& option : m_catalog.Options)
    {
        for (const std::string& required : option.Requires)
            m_neededBy[QString::fromStdString(required)] << QString::fromStdString(option.Id);
    }

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // The band: the game's tile, the title and the game's name.
    auto* header = new LobbyBand(this);
    auto* headerLay = new QHBoxLayout(header);
    headerLay->setContentsMargins(18, 12, 18, 12);
    headerLay->setSpacing(12);
    m_tile = new CartridgeTile(CartridgeTile::Size::Small, header);
    m_tile->setGame(gameName);
    headerLay->addWidget(m_tile);
    auto* titles = new QVBoxLayout;
    titles->setSpacing(1);
    auto* title = new QLabel(tr("Game Settings").toUpper(), header);
    title->setFont(LobbyTheme::pixelFont(15, 0.5));
    titles->addWidget(title);
    auto* gameLabel = new QLabel(gameName.isEmpty() ? QStringLiteral("—") : gameName, header);
    gameLabel->setFont(LobbyTheme::uiFont(11));
    gameLabel->setProperty("role", "muted");
    titles->addWidget(gameLabel);
    headerLay->addLayout(titles, 1);
    root->addWidget(header);
    root->addWidget(rule(this));

    auto* body = new QVBoxLayout;
    m_body = body;
    body->setContentsMargins(18, 14, 18, 10);
    body->setSpacing(10);
    auto* scroll = new QScrollArea(this);
    scroll->setObjectName("GameSettingsScroll");
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->viewport()->setAutoFillBackground(false);
    auto* content = new QWidget(scroll);
    auto* sections = new QVBoxLayout(content);
    sections->setContentsMargins(0, 4, 6, 4);
    sections->setSpacing(16);

    auto* selectors = new QGridLayout;
    selectors->setSpacing(10);
    selectors->setColumnStretch(2, 1);
    auto* grid = new QGridLayout;
    for (int column = 0; column < 3; ++column)
        grid->setColumnStretch(column, 1);
    grid->setSpacing(10);
    auto* optionsSection = new QVBoxLayout;
    optionsSection->setSpacing(selectors->spacing());
    optionsSection->addLayout(grid);
    sections->addLayout(optionsSection);
    for (const CoreGameOptionInfo& option : m_catalog.Options)
    {
        if (option.Hidden)
            continue;
        addOptionRow(selectors, grid, option);
    }
    if (selectors->count())
    {
        sections->insertLayout(0, selectors);
        if (grid->count())
            optionsSection->insertWidget(0, headingLabel(tr("Other settings"), content));
    }
    else
        delete selectors;

    m_otherBox = new QWidget(content);
    m_otherSection = new QVBoxLayout(m_otherBox);
    m_otherSection->setContentsMargins(0, 0, 0, 0);
    m_otherSection->addWidget(headingLabel(tr("Not in your game options packs"), m_otherBox));
    sections->addWidget(m_otherBox);
    m_otherBox->setVisible(false);
    sections->addStretch(1);
    scroll->setWidget(content);
    content->setAutoFillBackground(false); // setWidget turns it on
    body->addWidget(scroll, 1);

    m_note = smallText(QString(), "ink2", this);
    m_note->setObjectName("GameSettingsNote");
    m_note->setVisible(false);
    body->addWidget(m_note);
    m_error = smallText(QString(), "bad", this);
    m_error->setObjectName("GameSettingsError");
    m_error->setVisible(false);
    body->addWidget(m_error);
    root->addLayout(body, 1);
    root->addWidget(rule(this));

    auto* footer = new QHBoxLayout;
    m_footer = footer;
    footer->setContentsMargins(18, 11, 18, 15);
    footer->setSpacing(10);
    footer->addStretch(1);
    if (editable)
    {
        auto* cancel = new LobbyButton(tr("Cancel"), LobbyButton::Kind::Ghost, this);
        cancel->setObjectName("GameSettingsCancel");
        cancel->setButtonSize(LobbyButton::Size::Large);
        m_applyButton = new LobbyButton(tr("Apply"), LobbyButton::Kind::Primary, this);
        m_applyButton->setObjectName("GameSettingsApply");
        m_applyButton->setIconName(QStringLiteral("check-line"));
        m_applyButton->setButtonSize(LobbyButton::Size::Large);
        m_applyButton->setDefault(true);
        footer->addWidget(cancel);
        footer->addWidget(m_applyButton);
        connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
        connect(m_applyButton, &QPushButton::clicked, this, &GameSettingsDialog::apply);
        m_mainButton = m_applyButton;
    }
    else
    {
        auto* close = new LobbyButton(tr("Close"), LobbyButton::Kind::Primary, this);
        close->setObjectName("GameSettingsClose");
        close->setButtonSize(LobbyButton::Size::Large);
        close->setDefault(true);
        footer->addWidget(close);
        connect(close, &QPushButton::clicked, this, &QDialog::accept);
        m_mainButton = close;
    }
    root->addLayout(footer);

    refresh();
}

QButtonGroup* GameSettingsDialog::addSelectMode(QGridLayout* selectors, int row, const QString& heading, const QStringList& labels)
{
    selectors->addWidget(headingLabel(heading, selectors->parentWidget()), row, 0);
    auto* frame = new QFrame(selectors->parentWidget());
    frame->setObjectName("Seg");
    auto* layout = new QHBoxLayout(frame);
    layout->setContentsMargins(3, 3, 3, 3);
    layout->setSpacing(3);
    auto* group = new QButtonGroup(frame);
    for (const QString& label : labels)
    {
        auto* button = new QPushButton(label, frame);
        button->setCursor(m_editable ? Qt::PointingHandCursor : Qt::ArrowCursor);
        button->setProperty("seg", true);
        button->setCheckable(true);
        button->setAutoDefault(false);
        button->setFont(LobbyTheme::uiFont(12, QFont::DemiBold));
        button->setMinimumWidth(std::max(90, button->fontMetrics().horizontalAdvance(label) + 32));
        button->setEnabled(m_editable);
        group->addButton(button, int(group->buttons().size()));
        layout->addWidget(button);
    }
    selectors->addWidget(frame, row + 1, 0, Qt::AlignLeft | Qt::AlignVCenter);
    return group;
}

void GameSettingsDialog::addOptionRow(QGridLayout* selectors, QGridLayout* grid, const CoreGameOptionInfo& option)
{
    if (remixOption(&option) && option.Id == "vanilla-css")
    {
        m_characterMode = addSelectMode(selectors, 0, tr("Character select"), { tr("Vanilla"), tr("Remix") });
        m_characterMode->button(0)->setToolTip(QString::fromStdString(option.Description));
        connect(m_characterMode, &QButtonGroup::idClicked, this, [this](int mode) {
            toggle("vanilla-css", mode == 0);
        });
        return;
    }
    if (remixOption(&option) && option.Id == "vanilla-sss" && m_catalog.takesList("stage-list"))
    {
        m_stageMode = addSelectMode(selectors, 2, tr("Stages"), { tr("Remix"), tr("Vanilla"), tr("Custom") });
        connect(m_stageMode, &QButtonGroup::idClicked, this, [this](int mode) {
            if (mode == 0)
                toggle(m_on.contains("stage-list") ? "stage-list" : "vanilla-sss", false);
            else if (mode == 1)
                toggle("vanilla-sss", true);
            else
            {
                if (m_lists.value("stage-list").isEmpty())
                    m_lists.insert("stage-list", m_catalog.stageListPresetCode("stage-list", "competitive"));
                toggle("stage-list", true);
            }
        });
        return;
    }
    if (option.StageList && remixOption(&option) && option.Id == "stage-list" && m_catalog.option("vanilla-sss"))
    {
        selectors->addWidget(buildStageListRow(selectors->parentWidget(), option, false), 3, 1, Qt::AlignVCenter);
        return;
    }
    const int cell = grid->count();
    if (option.StageList)
    {
        grid->addWidget(buildStageListRow(grid->parentWidget(), option, true), cell / 3, cell % 3);
        return;
    }
    auto* panel = new QFrame(grid->parentWidget());
    auto* section = new QVBoxLayout(panel);
    section->setSpacing(7);
    grid->addWidget(panel, cell / 3, cell % 3);
    const QString id = QString::fromStdString(option.Id);
    section->parentWidget()->setObjectName("GameSettingPanel");
    section->setContentsMargins(12, 10, 12, 10);
    auto* optionSwitch = new QCheckBox(QString::fromStdString(option.Label), section->parentWidget());
    optionSwitch->setToolTip(QString::fromStdString(option.Description));
    section->parentWidget()->setToolTip(optionSwitch->toolTip());
    optionSwitch->setObjectName("GameOptionCheckBox");
    optionSwitch->setFont(LobbyTheme::uiFont(12, QFont::DemiBold));
    optionSwitch->setProperty("gameOptionId", id);
    optionSwitch->setAccessibleName(QString::fromStdString(option.Label));
    if (m_editable)
    {
        connect(optionSwitch, &QCheckBox::toggled, this, [this, id](bool checked) { toggle(id, checked); });
    }
    else
    {
        makeReadOnly(optionSwitch);
        // Accessibility can still flip it; it shows the room's state, so it goes back.
        connect(optionSwitch, &QCheckBox::toggled, this, &GameSettingsDialog::refresh);
    }
    section->addWidget(optionSwitch);
    m_rows.push_back({ id, optionSwitch, optionSwitch->toolTip() });
}

QWidget* GameSettingsDialog::buildStageListRow(QWidget* parent, const CoreGameOptionInfo& option, bool showHeading)
{
    const QString id = QString::fromStdString(option.Id);
    const QString label = QString::fromStdString(option.Label);
    auto* row = new QWidget(parent);
    row->setObjectName("GameSettingsStageListRow");
    auto* lay = new QVBoxLayout(row);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(3);

    StageRow stage;
    stage.Id = id;
    stage.Controls = row;
    auto* line = new QHBoxLayout;
    line->setContentsMargins(0, 0, 0, 0);
    line->setSpacing(8);
    stage.Combo = new LobbyComboBox(row);
    stage.Combo->setObjectName("GameSettingsStageListCombo");
    stage.Combo->setProperty("gameOptionId", id);
    stage.Combo->setMinimumHeight(28);
    stage.Combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    stage.Combo->setMinimumContentsLength(showHeading ? 6 : 18);
    stage.Combo->setAccessibleName(label);
    if (showHeading)
    {
        auto* title = headingLabel(label, row);
        title->setBuddy(stage.Combo);
        lay->addWidget(title);
    }
    line->addWidget(stage.Combo, 1);
    stage.Button = new LobbyButton(m_editable ? tr("Customize...") : tr("View..."), LobbyButton::Kind::Secondary, row);
    stage.Button->setObjectName("GameSettingsStagesButton");
    stage.Button->setIconName(m_editable ? QStringLiteral("edit-line") : QStringLiteral("eye-line"));
    stage.Button->setButtonSize(LobbyButton::Size::Small);
    stage.Button->setAccessibleName(m_editable ? tr("Customize %1").arg(label) : tr("View %1").arg(label));
    line->addWidget(stage.Button);
    lay->addLayout(line);

    if (m_editable)
        connect(stage.Combo, QOverload<int>::of(&QComboBox::activated), this, [this, id](int index) { pickStageList(id, index); });
    connect(stage.Button, &QPushButton::clicked, this, [this, id]() { openStageList(id); });
    m_stageRows.push_back(stage);
    return row;
}

QString GameSettingsDialog::roomListName(const QString& id) const
{
    const auto it = m_roomListNames.constFind(id);
    if (it == m_roomListNames.constEnd() || it->first.isEmpty())
        return QString();
    // One of this client's preset lists: its own label for it.
    if (!SavedGameSettings::isPresetId(it->first))
    {
        CoreStageListInfo info;
        if (m_catalog.stageList(id, info))
        {
            if (const CoreStageListPreset* preset = info.preset(it->first.toStdString()))
                return QString::fromStdString(preset->Label);
        }
    }
    return it->second;
}

void GameSettingsDialog::refreshStageRows()
{
    for (const StageRow& stage : m_stageRows)
    {
        const bool on = m_on.contains(stage.Id);
        CoreStageListInfo info;
        const bool known = m_catalog.stageList(stage.Id, info);
        const QString code = on ? m_lists.value(stage.Id) : QString();
        const std::vector<CoreStageListEntry> entries = known ? stageListEntries(info, code)
                                                              : std::vector<CoreStageListEntry>();
        // The list: every choice for the host, the room's for anyone else.
        const QList<SavedStageList> saved = known ? m_catalog.savedStageLists(stage.Id) : QList<SavedStageList>();
        const StageListChoice choice = m_catalog.stageListChoiceFor(stage.Id, code, saved);
        QList<GameSettingsListItem> items;
        int current = 0;
        if (m_editable)
        {
            items = m_catalog.stageListItems(stage.Id, saved, choice, &current);
        }
        else
        {
            // The host's name for it, else a preset list's with the same
            // stages, else how many it has.
            QString name = roomListName(stage.Id);
            if (name.isEmpty() && choice.Type == StageListChoice::Kind::Preset)
                name = m_catalog.stageListName(stage.Id, choice, saved);
            const QString text = !on ? tr("Off", "a stage list option that isn't on")
                               : !name.isEmpty() ? name
                               : entries.empty() ? tr("The host's list")
                                                 : tr("Custom (%1)", "a stage list that isn't a preset or saved, with how many stages it has")
                                                       .arg(stageCountText(info.stageCount(entries)));
            items.append({ text, QString(), QString() });
        }
        const bool modeControlsList = m_stageMode && stage.Id == QLatin1String("stage-list");
        if (modeControlsList)
        {
            if (m_editable && !items.isEmpty())
            {
                items.removeFirst(); // Remix and Vanilla are selected in the switch above.
                --current;
            }
            for (GameSettingsListItem& item : items)
                item.Tip.clear();
        }
        GameSettingsCatalog::fillList(stage.Combo, items);
        {
            const QSignalBlocker blocker(stage.Combo);
            stage.Combo->setCurrentIndex(current);
        }
        // The lobby server would drop a list; an option already on can still
        // go off.
        const bool blocked = !m_listsUnavailable.isEmpty() && !on;
        const bool active = !modeControlsList || on;
        stage.Controls->setVisible(active);
        stage.Combo->setEnabled(active && m_editable && known && !blocked);
        stage.Button->setEnabled(active && known && (m_editable ? m_listsUnavailable.isEmpty() : !entries.empty()));
    }
}

void GameSettingsDialog::pickStageList(const QString& id, int index)
{
    const StageRow* stage = nullptr;
    for (const StageRow& row : m_stageRows)
        stage = row.Id == id ? &row : stage;
    if (!stage || !m_editable)
        return;
    const QString data = stage->Combo->itemData(index).toString();
    m_error->setVisible(false);
    // "Custom (n stages)" is listed only while it's the choice: nothing to change.
    if (data == QLatin1String("custom"))
    {
        refresh();
        return;
    }
    if (data == QLatin1String("off"))
    {
        if (m_on.contains(id))
            toggle(id, false);
        else
            refresh();
        return;
    }
    const StageListChoice picked = m_catalog.stageListChoiceFromData(id, data, m_catalog.savedStageLists(id));
    if (picked.Type == StageListChoice::Kind::Off)
    {
        // Gone since the list was filled.
        refresh();
        return;
    }
    m_lists.insert(id, picked.Code);
    if (m_on.contains(id))
    {
        m_note->setVisible(false);
        refresh();
    }
    else
    {
        // On, with what that turns off.
        toggle(id, true);
    }
}

void GameSettingsDialog::openStageList(const QString& id)
{
    if (m_stageDialog)
        return;
    CoreStageListInfo info;
    if (!m_catalog.stageList(id, info))
        return;
    // The host picks up where the option was, even after turning it off here.
    const QString code = m_editable || m_on.contains(id) ? m_lists.value(id) : QString();
    auto* dialog = new StageListDialog(m_gameName, std::move(info), code, m_editable, m_catalog.RomMd5, m_romPath, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    if (!m_editable)
        dialog->setRoomListName(roomListName(id), SavedGameSettings::isPresetId(m_roomListNames.value(id).first));
    m_stageDialog = dialog;
    m_stageDialogId = id;
    // Lists saved, renamed or deleted there show in the list here, and in
    // the room's.
    connect(dialog, &StageListDialog::savedListsChanged, this, [this]() {
        refresh();
        emit savedSetsChanged();
    });
    connect(dialog, &QDialog::finished, this, [this, dialog, id](int result) {
        if (!m_editable || result != QDialog::Accepted)
        {
            refresh();
            return;
        }
        const QString made = dialog->code();
        m_error->setVisible(false);
        if (!made.isEmpty())
        {
            m_lists.insert(id, made);
            if (!m_on.contains(id))
            {
                toggle(id, true);
                return;
            }
            m_note->setVisible(false);
        }
        else if (m_on.contains(id))
        {
            // No stages: the option can't be on.
            m_lists.remove(id);
            m_on.removeAll(id);
            m_note->setText(tr("Turned %1 off: its list has no stages.").arg(labelOf(id)));
            m_note->setVisible(true);
        }
        refresh();
    });
    dialog->open();
}

QString GameSettingsDialog::labelOf(const QString& id) const
{
    const CoreGameOptionInfo* option = m_catalog.option(id);
    return option ? QString::fromStdString(option->Label) : id;
}

QStringList GameSettingsDialog::selectionAfterToggle(const QString& id, bool on) const
{
    QStringList next = m_on;

    // Takes id out, and everything that needs it, and what needs those.
    const auto removeWithDependents = [&](const QString& first) {
        QStringList queue = { first };
        for (int i = 0; i < queue.size(); ++i)
        {
            if (!next.removeOne(queue.at(i)))
                continue;
            for (const QString& dependent : m_neededBy.value(queue.at(i)))
            {
                if (!queue.contains(dependent))
                    queue << dependent;
            }
        }
    };

    if (on)
    {
        // It and what it needs, and what that needs.
        QStringList needed = { id };
        for (int i = 0; i < needed.size(); ++i)
        {
            if (const CoreGameOptionInfo* option = m_catalog.option(needed.at(i)))
            {
                for (const std::string& required : option->Requires)
                {
                    const QString requiredId = QString::fromStdString(required);
                    if (!needed.contains(requiredId))
                        needed << requiredId;
                }
            }
        }
        for (const QString& neededId : std::as_const(needed))
        {
            if (!next.contains(neededId))
                next << neededId;
        }
        // The pack never makes an option need two that conflict, so nothing
        // taken out here is one of those.
        for (const QString& neededId : std::as_const(needed))
        {
            if (const CoreGameOptionInfo* option = m_catalog.option(neededId))
            {
                for (const std::string& conflict : option->Conflicts)
                    removeWithDependents(QString::fromStdString(conflict));
            }
        }
    }
    else
    {
        removeWithDependents(id);
    }

    updateJapaneseRoster(m_catalog, next);
    return m_catalog.ordered(next);
}

void GameSettingsDialog::toggle(const QString& id, bool on)
{
    const QStringList next = selectionAfterToggle(id, on);
    m_error->setVisible(false);
    if (next.size() > m_limit)
    {
        m_note->setText(m_limitNote.isEmpty() ? tr("At most %1 game options can be on at once.").arg(m_limit) : m_limitNote);
        m_note->setVisible(true);
        refresh();
        return;
    }
    if (on && m_catalog.takesList(id) && !m_listsUnavailable.isEmpty())
    {
        m_note->setText(m_listsUnavailable);
        m_note->setVisible(true);
        refresh();
        return;
    }
    // A stage list option needs its stages: without a list it stays off, and
    // the editor opens to make one.
    if (on && m_catalog.takesList(id) && m_lists.value(id).isEmpty())
    {
        QTimer::singleShot(0, this, [this, id]() { openStageList(id); });
        refresh();
        return;
    }
    m_on = next;
    m_note->setVisible(false);
    refresh();
}

void GameSettingsDialog::refresh()
{
    const bool vanillaRoster = m_characterMode && m_on.contains("vanilla-css");
    for (const Row& row : m_rows)
    {
        const bool on = m_on.contains(row.Id);
        // Vanilla CSS already restricts random picks. Preserve the separate Remix preference.
        const bool implied = vanillaRoster && row.Id == QLatin1String("random-vanilla");
        {
            const QSignalBlocker blocker(row.CheckBox);
            row.CheckBox->setChecked(on || implied);
        }
        const bool fits = !m_editable || on || selectionAfterToggle(row.Id, true).size() <= m_limit;
        row.CheckBox->setEnabled(!implied && fits);
        const QString tip = implied ? tr("Vanilla character select limits random picks to the original 12.")
                          : fits ? row.Description : tr("At most %1 game options can be on at once.").arg(m_limit);
        row.CheckBox->setToolTip(tip);
        row.CheckBox->parentWidget()->setToolTip(tip);
    }
    if (m_characterMode)
        m_characterMode->button(vanillaRoster ? 0 : 1)->setChecked(true);
    if (m_stageMode)
    {
        const bool custom = m_on.contains("stage-list");
        m_stageMode->button(custom ? 2 : m_on.contains("vanilla-sss") ? 1 : 0)->setChecked(true);
        m_stageMode->button(2)->setEnabled(m_editable && (custom || m_listsUnavailable.isEmpty()));
    }
    refreshStageRows();

    // Only a set that isn't in the list already can be saved.
    if (m_saveAsButton)
    {
        const QString why = saveBlocker();
        m_saveAsButton->setEnabled(why.isEmpty());
        m_saveAsButton->setToolTip(!why.isEmpty() ? why
                                   : m_editable ? tr("Save these settings under a name of your own, to pick them "
                                                     "from the Game settings list next time.")
                                                : tr("Save these settings under a name of your own, to pick them "
                                                     "from the Game settings list when you host."));
        if (!m_saveBar->isHidden())
            checkSaveName();
    }
}

QString GameSettingsDialog::saveBlocker() const
{
    if (!m_editable)
    {
        // The room's set as it is: a part of it would be other rules.
        if (!m_otherLabels.isEmpty())
            return tr("Your game options packs don't have %1, so these settings can't be saved here.")
                .arg(joinLabels(m_otherLabels));
        if (m_on.isEmpty())
            return tr("No options are on, so there's nothing to save.");
        // Packs that differ from the host's may not allow the set.
        QString problem = m_catalog.problemWith(m_on);
        if (problem.isEmpty())
            problem = m_catalog.listsProblem(m_on, m_lists);
        if (!problem.isEmpty())
            return tr("Your game options packs don't allow these settings: %1").arg(problem);
    }
    if (m_on.isEmpty())
        return tr("Turn some options on to save them.");
    if (const QString problem = m_catalog.listsProblem(m_on, m_lists); !problem.isEmpty())
        return problem;
    if (const CoreGameOptionPresetInfo* preset = m_catalog.presetFor(m_on, m_lists))
        return tr("These are the %1 preset's settings.").arg(QString::fromStdString(preset->Label));
    if (const SavedGameSettings* saved = savedMatching(m_on, m_lists))
        return m_editable ? tr("These are saved as \"%1\".").arg(saved->Name)
                          : tr("You already have these saved as \"%1\".").arg(saved->Name);
    return QString();
}

void GameSettingsDialog::setCoverPath(const QString& coverPath)
{
    if (m_tile)
        m_tile->setGame(m_gameName, coverPath);
}

void GameSettingsDialog::setLimitNote(const QString& note)
{
    m_limitNote = note;
}

void GameSettingsDialog::setRomPath(const QString& romPath)
{
    m_romPath = romPath;
}

void GameSettingsDialog::setListsUnavailable(const QString& why)
{
    m_listsUnavailable = why;
    refresh();
}

void GameSettingsDialog::showRoomOptions(const QList<LobbyClient::LobbyGameOption>& on, const QString& presetLabel,
                                         bool savedByHost)
{
    QStringList ids, known, otherLabels;
    GameOptionLists lists;
    QMap<QString, QPair<QString, QString>> listNames;
    QList<LobbyClient::LobbyGameOption> unknown;
    for (const LobbyClient::LobbyGameOption& option : on)
    {
        ids << option.id;
        if (m_catalog.option(option.id))
        {
            known << option.id;
            if (!option.param.isEmpty())
                lists.insert(option.id, option.param);
            if (!option.paramPresetId.isEmpty())
                listNames.insert(option.id, { option.paramPresetId, option.paramPresetLabel });
        }
        else
        {
            unknown << option;
            otherLabels << option.label;
        }
    }
    lists = m_catalog.listsFor(known, lists);
    // The room's list is sent again for every room update; only a change
    // matters here.
    if (m_roomShown && ids == m_roomIds && otherLabels == m_otherLabels && presetLabel == m_roomPresetLabel &&
        savedByHost == m_roomSavedByHost && lists == m_lists && listNames == m_roomListNames)
        return;
    if (m_roomShown && m_saveBar)
    {
        // A name typed for the old settings isn't one for the new ones.
        const bool naming = !m_saveBar->isHidden();
        closeSaveBar();
        m_note->setText(tr("The host changed the game settings while you were naming them, so nothing was saved."));
        m_note->setVisible(naming);
        // Saved sets made elsewhere since count too.
        m_saved = m_catalog.savedSets(m_romMd5);
    }
    m_roomShown = true;
    m_roomIds = ids;
    m_otherLabels = otherLabels;
    m_roomPresetLabel = presetLabel;
    m_roomSavedByHost = savedByHost;
    m_roomListNames = listNames;
    m_on = m_catalog.ordered(known);
    m_lists = lists;
    // An open view of the host's list follows it, with its name.
    if (auto* view = qobject_cast<StageListDialog*>(m_stageDialog.data()))
    {
        view->setRoomListName(roomListName(m_stageDialogId),
                              SavedGameSettings::isPresetId(m_roomListNames.value(m_stageDialogId).first));
        view->showCode(m_lists.value(m_stageDialogId));
    }

    while (m_otherSection->count() > 1)
    {
        QLayoutItem* item = m_otherSection->takeAt(1);
        delete item->widget();
        delete item;
    }
    for (const LobbyClient::LobbyGameOption& option : std::as_const(unknown))
    {
        auto* otherSwitch = new QCheckBox(option.label, m_otherBox);
        otherSwitch->setObjectName("GameOptionCheckBox");
        otherSwitch->setProperty("gameOptionId", option.id);
        otherSwitch->setChecked(true);
        makeReadOnly(otherSwitch);
        connect(otherSwitch, &QCheckBox::toggled, otherSwitch, [otherSwitch]() {
            const QSignalBlocker blocker(otherSwitch);
            otherSwitch->setChecked(true);
        });
        m_otherSection->addWidget(otherSwitch);
    }
    m_otherBox->setVisible(!unknown.isEmpty());
    refresh();
}

void GameSettingsDialog::setApplyCheck(std::function<bool(const QStringList&, const GameOptionLists&, QString&)> check)
{
    m_check = std::move(check);
}

QStringList GameSettingsDialog::chosen() const
{
    return m_on;
}

GameOptionLists GameSettingsDialog::chosenLists() const
{
    return m_catalog.listsFor(m_on, m_lists);
}

void GameSettingsDialog::apply()
{
    QString error = m_catalog.listsProblem(chosen(), chosenLists());
    if (!error.isEmpty())
    {
        m_error->setText(error);
        m_error->setVisible(true);
        return;
    }
    if (m_check && !m_check(chosen(), chosenLists(), error))
    {
        m_error->setText(error);
        m_error->setVisible(true);
        return;
    }
    accept();
}

//
// Saved sets
//

namespace
{
void setLabelRole(QLabel* label, const char* role)
{
    if (label->property("role").toString() == QLatin1String(role))
        return;
    label->setProperty("role", role);
    label->style()->unpolish(label);
    label->style()->polish(label);
}

} // namespace

void GameSettingsDialog::enableSavedSets(const QString& romMd5)
{
    if (romMd5.isEmpty() || m_saveAsButton)
        return;
    m_romMd5 = romMd5;
    m_saved = m_catalog.savedSets(romMd5);

    // Save as: a name field under the switches' status, not a dialog of its own.
    m_saveBar = new QWidget(this);
    m_saveBar->setObjectName("GameSettingsSaveBar");
    auto* barLay = new QVBoxLayout(m_saveBar);
    barLay->setContentsMargins(0, 2, 0, 0);
    barLay->setSpacing(5);
    barLay->addWidget(headingLabel(tr("Save as"), m_saveBar));
    auto* fieldRow = new QHBoxLayout;
    fieldRow->setSpacing(8);
    m_saveName = new QLineEdit(m_saveBar);
    m_saveName->setObjectName("GameSettingsSaveName");
    m_saveName->setMaxLength(GameSettingsCatalog::MaxSavedNameLength);
    m_saveName->setMinimumHeight(30);
    m_saveName->setPlaceholderText(tr("A name, like Friday rules"));
    m_saveName->setAccessibleName(tr("Name for these settings"));
    fieldRow->addWidget(m_saveName, 1);
    m_saveConfirm = new LobbyButton(tr("Save"), LobbyButton::Kind::Primary, m_saveBar);
    m_saveConfirm->setObjectName("GameSettingsSaveConfirm");
    m_saveConfirm->setButtonSize(LobbyButton::Size::Small);
    fieldRow->addWidget(m_saveConfirm);
    auto* cancel = new LobbyButton(tr("Cancel"), LobbyButton::Kind::Ghost, m_saveBar);
    cancel->setObjectName("GameSettingsSaveCancel");
    cancel->setButtonSize(LobbyButton::Size::Small);
    fieldRow->addWidget(cancel);
    barLay->addLayout(fieldRow);
    m_saveMessage = smallText(QString(), "ink2", m_saveBar);
    m_saveMessage->setObjectName("GameSettingsSaveMessage");
    m_saveMessage->setVisible(false);
    barLay->addWidget(m_saveMessage);
    m_saveBar->setVisible(false);
    m_body->addWidget(m_saveBar);
    connect(m_saveName, &QLineEdit::textChanged, this, &GameSettingsDialog::checkSaveName);
    connect(m_saveConfirm, &QPushButton::clicked, this, &GameSettingsDialog::saveAs);
    connect(cancel, &QPushButton::clicked, this, &GameSettingsDialog::closeSaveBar);

    m_saveAsButton = new LobbyButton(tr("Save as..."), LobbyButton::Kind::Secondary, this);
    m_saveAsButton->setObjectName("GameSettingsSaveAs");
    m_saveAsButton->setIconName(QStringLiteral("add-line"));
    m_saveAsButton->setButtonSize(LobbyButton::Size::Large);
    m_footer->insertWidget(0, m_saveAsButton);
    connect(m_saveAsButton, &QPushButton::clicked, this, &GameSettingsDialog::openSaveBar);

    refresh();
}

const SavedGameSettings* GameSettingsDialog::savedMatching(const QStringList& ids, const GameOptionLists& lists) const
{
    if (ids.isEmpty())
        return nullptr;
    const GameOptionLists wanted = m_catalog.listsFor(ids, lists);
    for (const SavedGameSettings& set : m_saved)
    {
        if (set.Problem.isEmpty() && sameSet(set.Options, ids) && set.Lists == wanted)
            return &set;
    }
    return nullptr;
}

void GameSettingsDialog::openSaveBar()
{
    if (!m_saveBar)
        return;
    m_saveBar->setVisible(true);
    if (m_editable)
    {
        m_saveName->clear();
    }
    else
    {
        m_note->setVisible(false);
        // Saved sets made elsewhere since count too.
        m_saved = m_catalog.savedSets(m_romMd5);
        refresh();
        // The host's name for their saved set, to keep or type over.
        m_saveName->setText(m_roomSavedByHost ? m_roomPresetLabel : QString());
    }
    checkSaveName();
    setEnterButton(m_saveConfirm);
    m_saveName->setFocus();
    m_saveName->selectAll();
}

void GameSettingsDialog::closeSaveBar()
{
    if (!m_saveBar || m_saveBar->isHidden())
        return;
    m_saveBar->setVisible(false);
    m_saveName->clear();
    setEnterButton(m_mainButton);
}

void GameSettingsDialog::checkSaveName()
{
    const QString blocker = saveBlocker();
    QString error;
    const QString name = m_catalog.savedNameFor(m_saveName->text(), &error);
    const SavedGameSettings* existing = nullptr;
    for (const SavedGameSettings& set : std::as_const(m_saved))
    {
        if (!name.isEmpty() && set.Name.compare(name, Qt::CaseInsensitive) == 0)
            existing = &set;
    }

    QString message;
    bool bad = false;
    bool ok = false;
    if (!blocker.isEmpty())
    {
        message = blocker;
    }
    else if (m_saveName->text().trimmed().isEmpty())
    {
        // Nothing typed yet.
    }
    else if (name.isEmpty())
    {
        message = error;
        bad = true;
    }
    else if (existing)
    {
        message = tr("You already have settings saved as \"%1\". Replace them with these?").arg(existing->Name);
        ok = true;
    }
    else if (m_saved.size() >= GameSettingsCatalog::MaxSavedSets)
    {
        message = tr("You can keep up to %1 saved settings for a game. Delete one to save another.")
                      .arg(GameSettingsCatalog::MaxSavedSets);
        bad = true;
    }
    else
    {
        ok = true;
    }

    const bool replace = ok && existing;
    m_saveConfirm->setText(replace ? tr("Replace") : tr("Save"));
    m_saveConfirm->setKind(replace ? LobbyButton::Kind::Danger : LobbyButton::Kind::Primary);
    m_saveConfirm->setEnabled(ok);
    setLabelRole(m_saveMessage, bad ? "bad" : "ink2");
    m_saveMessage->setText(message);
    m_saveMessage->setVisible(!message.isEmpty());
}

void GameSettingsDialog::saveAs()
{
    QString error;
    const QString name = m_catalog.savedNameFor(m_saveName->text(), &error);
    if (name.isEmpty() || !saveBlocker().isEmpty())
        return;
    int existing = -1;
    for (int i = 0; i < m_saved.size(); ++i)
    {
        if (m_saved.at(i).Name.compare(name, Qt::CaseInsensitive) == 0)
            existing = i;
    }
    if (existing < 0 && m_saved.size() >= GameSettingsCatalog::MaxSavedSets)
        return;
    // A stage list goes with the set.
    const GameOptionLists lists = m_catalog.listsFor(m_on, m_lists);
    if (existing >= 0)
    {
        // Same id, so a room or a remembered choice using it follows.
        m_saved[existing].Name = name;
        m_saved[existing].Options = m_on;
        m_saved[existing].Lists = lists;
    }
    else
    {
        // A new id of this client's own, also for a copy of the host's saved set.
        m_saved.append({ GameSettingsCatalog::newSavedId(m_saved), name, m_on, QString(), lists });
    }
    closeSaveBar();
    storeSaved(existing >= 0 ? tr("Replaced \"%1\" with these settings.").arg(name)
               : m_editable  ? tr("Saved as \"%1\". It's in the Game settings list now.").arg(name)
                             : tr("Saved as \"%1\". It's in your Game settings list when you host.").arg(name));
}

void GameSettingsDialog::storeSaved(const QString& note)
{
    GameSettingsCatalog::storeSavedSets(m_romMd5, m_saved);
    // Read back, so the list is sorted and checked like everywhere else.
    m_saved = m_catalog.savedSets(m_romMd5);
    m_error->setVisible(false);
    m_note->setText(note);
    m_note->setVisible(!note.isEmpty());
    refresh();
    emit savedSetsChanged();
}

void GameSettingsDialog::setEnterButton(LobbyButton* button)
{
    if (button)
        button->setDefault(true);
}

void GameSettingsDialog::keyPressEvent(QKeyEvent* event)
{
    // Escape leaves a name being typed, not the dialog.
    if (event->key() == Qt::Key_Escape && m_saveBar && !m_saveBar->isHidden())
    {
        closeSaveBar();
        event->accept();
        return;
    }
    QDialog::keyPressEvent(event);
}

#endif // NETPLAY
