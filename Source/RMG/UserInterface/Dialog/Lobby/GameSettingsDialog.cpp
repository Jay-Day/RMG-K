#ifdef NETPLAY

#include "GameSettingsDialog.hpp"

#include "CreateRoomDialog.hpp"
#include "LobbyTheme.hpp"
#include "LobbyWidgets.hpp"
#include "StageListDialog.hpp"

#include "Utilities/Translation.hpp"

#include <QAbstractItemView>
#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QFocusEvent>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QIcon>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPushButton>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSet>
#include <QSettings>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QStyle>
#include <QStyleOptionButton>
#include <QStylePainter>
#include <QTextLayout>
#include <QTextOption>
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
    if (Type == Kind::Custom)
        return {
            { QStringLiteral("LastUnsavedGameOptions"), Options },
            { QStringLiteral("LastUnsavedGameOptionLists"), GameSettingsCatalog::listsToJson(Lists) },
        };
    static const char* const kinds[] = { "default", "preset", "saved" };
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
    // Named the way every list, line and message shows them.
    const auto mark = [](const std::string& id, std::string& label) {
        label = markedName(QString::fromStdString(id), QString::fromStdString(label)).toStdString();
    };
    for (CoreGameOptionInfo& info : catalog.Options)
        mark(info.Id, info.Label);
    for (CoreGameOptionPresetInfo& info : catalog.Presets)
        mark(info.Id, info.Label);
    return catalog;
}

const std::string& GameSettingsCatalog::language()
{
    static const std::string language = Translation::ResolvedLanguage().toStdString();
    return language;
}

QString GameSettingsCatalog::markedName(const QString& id, const QString& name)
{
    if (!id.startsWith(QLatin1String("custom-")))
        return name;
    return tr("%1 (custom pack)", "a game option or preset from a game options pack a player made").arg(name);
}

bool GameSettingsCatalog::isSmashRemix() const
{
    return remixOption(option("vanilla-css"));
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
    // The withdrawn ones come last.
    const std::string key = id.toStdString();
    for (const CoreGameOptionPresetInfo& info : Presets)
    {
        if (info.Id == key)
            return &info;
    }
    return nullptr;
}

const CoreGameOptionPresetInfo* GameSettingsCatalog::offeredPreset(const QString& id) const
{
    const CoreGameOptionPresetInfo* info = preset(id);
    return info && !info->Withdrawn ? info : nullptr;
}

const CoreGameOptionPresetInfo* GameSettingsCatalog::presetAsPicked(const QString& id, const QStringList& on,
                                                                    const GameOptionLists& lists) const
{
    const std::string key = id.toStdString();
    const bool lobbys = std::any_of(Presets.begin(), Presets.end(),
                                    [&key](const CoreGameOptionPresetInfo& info) { return info.Id == key && info.Server; });
    if (!lobbys)
        return preset(id);
    const GameOptionLists wanted = listsFor(on, lists);
    for (const CoreGameOptionPresetInfo& info : Presets)
    {
        if (info.Id == key && sameSet(optionIds(info), on) && presetLists(info) == wanted)
            return &info;
    }
    return nullptr;
}

const CoreGameOptionPresetInfo* GameSettingsCatalog::presetOrAlias(const QString& id) const
{
    if (const CoreGameOptionPresetInfo* info = offeredPreset(id))
        return info;
    const std::string key = id.toStdString();
    for (const CoreGameOptionPresetInfo& info : Presets)
    {
        if (!info.Withdrawn && std::find(info.Aliases.begin(), info.Aliases.end(), key) != info.Aliases.end())
            return &info;
    }
    return nullptr;
}

QString GameSettingsCatalog::rulesetListName(const QString& optionId, const QString& presetId, const QString& code) const
{
    const std::string key = presetId.toStdString();
    for (const CoreGameOptionPresetInfo& info : Presets)
    {
        const auto list = info.Lists.find(optionId.toStdString());
        if (info.Server && info.Id == key && list != info.Lists.end() && QString::fromStdString(list->second) == code)
            return QString::fromStdString(info.Label);
    }
    return QString();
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

QStringList GameSettingsCatalog::matchOptions(const QStringList& on, const QString& presetId, int players,
                                              const GameOptionLists& lists) const
{
    // The one the room has the options of: the lobby may have changed its
    // ruleset since, or taken it back, and a pack's preset it replaced is
    // still known.
    const CoreGameOptionPresetInfo* info = presetId.isEmpty() ? nullptr : presetAsPicked(presetId, on, lists);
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
        if (info.Withdrawn)
            continue;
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
    return stageList(id, info) ? info.stageCount(stageListFor(info, code)) : 0;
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
    return preset ? QString::fromStdString(CoreEncodeStageList(info, preset->List)) : QString();
}

StageListChoice GameSettingsCatalog::stageListChoiceFor(const QString& id, const QString& code,
                                                        const QList<SavedStageList>& saved, const QString& savedHint) const
{
    StageListChoice choice;
    CoreStageListInfo info;
    const CoreStageList entries = stageList(id, info) ? stageListFor(info, code) : CoreStageList();
    if (entries.empty())
        return choice;
    // Codes are canonical: the same list always has the same code.
    choice.Code = QString::fromStdString(CoreEncodeStageList(info, entries));
    for (const CoreStageListPreset& preset : info.Presets)
    {
        if (preset.List == entries)
        {
            choice.Type = StageListChoice::Kind::Preset;
            choice.Id = QString::fromStdString(preset.Id);
            return choice;
        }
    }
    const SavedStageList* match = nullptr;
    for (const SavedStageList& list : saved)
    {
        if ((!match || list.Id == savedHint) && stageListFor(info, list.Code) == entries)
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
        const QString tip = preset.Description.empty() ? stageListCountText(info, preset.List)
                                                       : QString::fromStdString(preset.Description);
        items.append({ stageListNameText(QString::fromStdString(preset.Label), info.stageCount(preset.List)),
                       QStringLiteral("preset:") + QString::fromStdString(preset.Id), tip });
    }
    // The host's own, set apart from the pack's.
    if (!saved.isEmpty())
    {
        items.append({ QString(), QString(), QString(), false, true });
        for (const SavedStageList& list : saved)
        {
            const CoreStageList entries = stageListFor(info, list.Code);
            items.append({ stageListNameText(list.Name, info.stageCount(entries)), QStringLiteral("saved:") + list.Id,
                           stageListCountText(info, entries), true, false, list.Name });
        }
    }
    // A list made with Edit... that's none of the above, only while
    // it's the one picked.
    if (current.Type == StageListChoice::Kind::Custom)
    {
        const CoreStageList entries = stageListFor(info, current.Code);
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
    // A lobby's ruleset comes and goes: a copy of it may keep its name. A
    // pack's preset it hides or replaces is still one of the list's.
    for (const CoreGameOptionPresetInfo& preset : Presets)
    {
        if (!preset.Server)
            taken << QString::fromStdString(preset.Label) << QString::fromStdString(preset.EnglishLabel);
    }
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

// A remembered set's options and lists as a choice; Default when the packs
// can't use it any more.
static GameSettingsChoice storedChoice(const GameSettingsCatalog& catalog, const QStringList& options, const QString& listsJson,
                                       const QList<SavedGameSettings>& saved)
{
    GameOptionLists storedLists = GameSettingsCatalog::listsFromJson(listsJson);
    const QStringList stored = catalog.fromStored(options, &storedLists);
    const GameOptionLists lists = catalog.listsFor(stored, storedLists);
    return catalog.problemWith(stored).isEmpty() && catalog.listsProblem(stored, lists).isEmpty()
        ? catalog.choiceFor(stored, lists, saved) : GameSettingsChoice();
}

void GameSettingsCatalog::moveOldCustom(QSettings& s, const QList<SavedGameSettings>& saved) const
{
    const QString kind = s.value("GameSettings").toString();
    const QStringList options = s.value("GameOptions").toStringList();
    if (isEmpty() || (kind != QLatin1String("custom") && (!kind.isEmpty() || options.isEmpty())))
        return;
    const QString lists = s.value("GameOptionLists").toString();
    GameSettingsChoice named = storedChoice(*this, options, lists, saved);
    if (named.Type == GameSettingsChoice::Kind::Custom || named.Type == GameSettingsChoice::Kind::Default)
    {
        // As stored: options this PC's packs don't have may come back.
        s.setValue("LastUnsavedGameOptions", options);
        s.setValue("LastUnsavedGameOptionLists", lists);
        named = {};
    }
    const QVariantMap values = named.settingsValues();
    for (auto it = values.cbegin(); it != values.cend(); ++it)
        s.setValue(it.key(), it.value());
}

GameSettingsChoice GameSettingsCatalog::lastUnsaved(const QList<SavedGameSettings>& saved) const
{
    if (isEmpty())
        return {};
    QSettings s("RMG-K", "n02");
    s.beginGroup(CreateRoomDialog::romSettingsGroup(RomMd5));
    moveOldCustom(s, saved);
    const GameSettingsChoice choice = storedChoice(*this, s.value("LastUnsavedGameOptions").toStringList(),
                                                   s.value("LastUnsavedGameOptionLists").toString(), saved);
    if (choice.Type == GameSettingsChoice::Kind::Custom)
        return choice;
    // It's a preset or a saved set now. A lobby's ruleset may go again, so
    // the set is kept for then.
    const CoreGameOptionPresetInfo* info = choice.Type == GameSettingsChoice::Kind::Preset ? offeredPreset(choice.Id) : nullptr;
    if (choice.Type != GameSettingsChoice::Kind::Default && !(info && info->Server))
    {
        s.remove("LastUnsavedGameOptions");
        s.remove("LastUnsavedGameOptionLists");
    }
    return {};
}

void GameSettingsCatalog::storeLastUnsaved(const GameSettingsChoice& choice) const
{
    if (choice.Type != GameSettingsChoice::Kind::Custom)
        return;
    QSettings s("RMG-K", "n02");
    s.beginGroup(CreateRoomDialog::romSettingsGroup(RomMd5));
    const QVariantMap values = choice.settingsValues();
    for (auto it = values.cbegin(); it != values.cend(); ++it)
        s.setValue(it.key(), it.value());
}

GameSettingsChoice GameSettingsCatalog::rememberedChoice(QSettings& s, const QList<SavedGameSettings>& saved) const
{
    moveOldCustom(s, saved);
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
    // A preset that's gone: what has its options now, else Default.
    const GameSettingsChoice choice = storedChoice(*this, s.value("GameOptions").toStringList(),
                                                   s.value("GameOptionLists").toString(), saved);
    return choice.Type == GameSettingsChoice::Kind::Custom ? GameSettingsChoice() : choice;
}

GameSettingsChoice GameSettingsCatalog::choiceFromData(const QString& data, const QList<SavedGameSettings>& saved,
                                                       const QStringList& custom, const GameOptionLists& customLists) const
{
    GameSettingsChoice choice;
    if (data.startsWith(QLatin1String("preset:")))
    {
        if (const CoreGameOptionPresetInfo* info = offeredPreset(data.mid(7)))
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
                                                           const GameSettingsChoice& current,
                                                           const GameSettingsChoice& unsaved, int limit,
                                                           int* currentIndex) const
{
    const QString tooMany = tr("This lobby server takes at most %1 game options.").arg(limit);
    QList<GameSettingsListItem> items;
    items.append({ tr("Default"), QStringLiteral("default"), QString() });
    // The lobby's rulesets come first, and a line sets them apart from what
    // this client has of its own.
    bool afterRulesets = false;
    for (const CoreGameOptionPresetInfo& info : Presets)
    {
        if (info.Withdrawn)
            continue;
        if (afterRulesets && !info.Server)
            items.append({ QString(), QString(), QString(), true, true });
        afterRulesets = info.Server;
        const bool fits = int(info.Options.size()) <= limit;
        items.append({ QString::fromStdString(info.Label), QStringLiteral("preset:") + QString::fromStdString(info.Id),
                       fits ? QString::fromStdString(info.Description) : tooMany, fits });
    }
    if (afterRulesets && !saved.isEmpty())
        items.append({ QString(), QString(), QString(), true, true });
    for (const SavedGameSettings& set : saved)
    {
        const bool fits = set.Options.size() <= limit;
        const QString tip = !set.Problem.isEmpty() ? tr("Can't be used: %1").arg(set.Problem)
                          : !fits ? tooMany
                                  : labels(visible(set.Options), set.Lists).join(QStringLiteral(", "));
        items.append({ set.Name, QStringLiteral("saved:") + set.Id, tip, set.Problem.isEmpty() && fits });
    }
    // A set made with Customize... that's none of the above, only while it's
    // the one picked.
    if (current.Type == GameSettingsChoice::Kind::Custom)
    {
        // Hidden options aren't counted or named.
        const QStringList shown = visible(current.Options);
        items.append({ tr("Custom (%1)", "game settings that aren't a preset, with how many options are on").arg(shown.size()),
                       QStringLiteral("custom"), labels(shown, current.Lists).join(QStringLiteral(", ")) });
    }
    if (unsaved.Type == GameSettingsChoice::Kind::Custom &&
        (current.Type != GameSettingsChoice::Kind::Custom || !sameSet(unsaved.Options, current.Options) ||
         unsaved.Lists != current.Lists))
    {
        const QStringList shown = visible(unsaved.Options);
        const bool fits = unsaved.Options.size() <= limit;
        items.append({ QString(), QString(), QString(), true, true });
        GameSettingsListItem item{ tr("Last unsaved (%1)", "the last game settings made but not saved, with how many options are on")
                                       .arg(shown.size()),
                                   QStringLiteral("unsaved"),
                                   fits ? labels(shown, unsaved.Lists).join(QStringLiteral(", ")) : tooMany, fits };
        item.Muted = true;
        items.append(item);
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

QString GameSettingsCatalog::choiceTip(const GameSettingsChoice& choice, const GameSettingsListItem& item) const
{
    switch (choice.Type)
    {
    case GameSettingsChoice::Kind::Preset:
        return QStringLiteral("%1: %2\n%3").arg(item.Text, item.Tip,
                                                labels(visible(choice.Options), choice.Lists).join(QStringLiteral(", ")));
    case GameSettingsChoice::Kind::Saved:
        return item.Tip;
    case GameSettingsChoice::Kind::Custom:
        return QStringLiteral("%1: %2").arg(item.Text, item.Tip);
    case GameSettingsChoice::Kind::Default:
        break;
    }
    return tr("The game plays unchanged.");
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
        if (item.Muted)
            combo->setItemData(index, true, Widget::EditableComboBox::MutedRole);
        if (!item.Enabled && model)
            model->item(index)->setEnabled(false);
    }
    return true;
}

//
// GameSettingsCombo
//

// A saved entry's id: they're listed as "saved:<id>".
static QString savedEntryId(const QComboBox* combo, int index)
{
    const QString data = combo->itemData(index).toString();
    return data.startsWith(QLatin1String("saved:")) ? data.mid(6) : QString();
}

bool GameSettingsCombo::setItems(const QString& romMd5, const QList<GameSettingsListItem>& items)
{
    m_romMd5 = romMd5;
    return refill([&]() { return GameSettingsCatalog::fillList(this, items); });
}

void GameSettingsCombo::showPopup()
{
    EditableComboBox::showPopup();
    fitLobbyPopup(this);
}

QString GameSettingsCombo::editableId(int index) const
{
    return savedEntryId(this, index);
}

QString GameSettingsCombo::renameEntry(const QString& id, const QString& name)
{
    const auto catalog = GameSettingsCatalog::forRom(m_romMd5);
    auto sets = catalog.savedSets(m_romMd5);
    QString why;
    const QString value = catalog.savedNameFor(name, &why);
    for (const auto& other : std::as_const(sets))
    {
        if (other.Id != id && other.Name.compare(value, Qt::CaseInsensitive) == 0)
            why = GameSettingsDialog::tr("You already have settings saved as \"%1\".").arg(other.Name);
    }
    if (!why.isEmpty())
        return why;
    for (auto& set : sets)
    {
        if (set.Id == id)
            set.Name = value;
    }
    GameSettingsCatalog::storeSavedSets(m_romMd5, sets);
    return QString();
}

void GameSettingsCombo::deleteEntry(const QString& id)
{
    auto sets = GameSettingsCatalog::forRom(m_romMd5).savedSets(m_romMd5);
    sets.removeIf([&id](const SavedGameSettings& set) { return set.Id == id; });
    GameSettingsCatalog::storeSavedSets(m_romMd5, sets);
}

// A stage list option's list. The player's saved lists are renamed and deleted
// in their rows.
class UserInterface::Dialog::StageListCombo : public Widget::EditableComboBox
{
  public:
    StageListCombo(const QString& romMd5, const CoreStageListInfo& info, QWidget* parent)
        : EditableComboBox(parent), m_romMd5(romMd5), m_info(info)
    {
    }

    void setItems(const QList<GameSettingsListItem>& items)
    {
        m_items = items; // refilling asks for their names
        refill([&]() { return GameSettingsCatalog::fillList(this, items); });
    }

    void showPopup() override
    {
        EditableComboBox::showPopup();
        fitLobbyPopup(this);
    }

  protected:
    QString editableId(int index) const override { return savedEntryId(this, index); }

    QString nameOf(int index) const override
    {
        const QString name = m_items.value(index).Name;
        return name.isEmpty() ? itemText(index) : name;
    }

    QString renameEntry(const QString& id, const QString& name) override
    {
        auto lists = StageListDialog::savedLists(m_romMd5, m_info);
        QString why;
        const QString value = StageListDialog::savedNameFor(m_info, name, &why);
        for (const SavedStageList& other : std::as_const(lists))
        {
            if (other.Id != id && other.Name.compare(value, Qt::CaseInsensitive) == 0)
                why = GameSettingsDialog::tr("You already have a list saved as \"%1\".").arg(other.Name);
        }
        if (!why.isEmpty())
            return why;
        for (SavedStageList& list : lists)
        {
            if (list.Id == id)
                list.Name = value;
        }
        StageListDialog::storeSavedLists(m_romMd5, lists);
        return QString();
    }

    void deleteEntry(const QString& id) override
    {
        auto lists = StageListDialog::savedLists(m_romMd5, m_info);
        lists.removeIf([&id](const SavedStageList& list) { return list.Id == id; });
        StageListDialog::storeSavedLists(m_romMd5, lists);
    }

    int maxNameLength() const override { return StageListDialog::MaxSavedNameLength; }

  private:
    QString m_romMd5;
    CoreStageListInfo m_info;
    QList<GameSettingsListItem> m_items;
};

//
// GameSettingsDialog
//

namespace
{
// Between the check boxes stacked in a group, and how tall each one is.
constexpr int kOptionSpacing = 4;
constexpr int kOptionHeight = 24;
// The form: the names' column is as wide as the longest name up to
// kLabelMaxWidth (longer ones take more lines), then the fields'.
constexpr int kLabelMaxWidth = 140;
constexpr int kFormColumnGap = 14;
constexpr int kFormRowGap = 10;
// The dialog opens this wide (wider when the form or the footer needs it, up
// to kMaxDialogWidth), and as tall as the form up to kMaxFormHeight of it;
// past that it scrolls.
constexpr int kDialogWidth = 520;
constexpr int kMaxDialogWidth = 680;
constexpr int kMaxFormHeight = 480;

// A scroll area that asks for the size of what it holds, up to
// kMaxFormHeight tall, so the dialog fits the form until it has to scroll.
class FormScrollArea : public QScrollArea
{
  public:
    using QScrollArea::QScrollArea;

    QSize sizeHint() const override
    {
        if (!widget())
            return QScrollArea::sizeHint();
        const QSize content = widget()->sizeHint();
        const int frame = 2 * frameWidth();
        const bool scrolls = content.height() + frame > kMaxFormHeight;
        return QSize(content.width() + frame + (scrolls ? verticalScrollBar()->sizeHint().width() : 0),
                     std::min(content.height() + frame, kMaxFormHeight));
    }

    QSize minimumSizeHint() const override
    {
        if (!widget())
            return QScrollArea::minimumSizeHint();
        // As narrow as the form goes with the scroll bar beside it, and a
        // few rows tall.
        const int frame = 2 * frameWidth();
        return QSize(widget()->minimumSizeHint().width() + frame + verticalScrollBar()->sizeHint().width(),
                     std::min(widget()->sizeHint().height(), 120) + frame);
    }
};

// A row's name in the form's left column, or a stage list's above its list.
QLabel* formLabel(const QString& text, QWidget* parent)
{
    auto* label = new QLabel(text, parent);
    label->setObjectName("GameSettingsFormLabel");
    label->setFont(LobbyTheme::uiFont(13));
    label->setProperty("role", "ink2");
    label->setTextFormat(Qt::PlainText);
    return label;
}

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

void setLabelRole(QLabel* label, const char* role)
{
    if (label->property("role").toString() == QLatin1String(role))
        return;
    label->setProperty("role", role);
    label->style()->unpolish(label);
    label->style()->polish(label);
}

QString joinLabels(const QStringList& labels)
{
    return labels.join(QStringLiteral(", "));
}

// The help at the bottom: an "i" and the text, centered together along the
// bottom edge. Longer text wraps upward from there, each line centered.
class HelpLabel : public QLabel
{
  public:
    explicit HelpLabel(QWidget* parent)
        : QLabel(parent)
    {
        setTextFormat(Qt::PlainText);
        // Text of any length, in the room there is.
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    }

  protected:
    void paintEvent(QPaintEvent*) override
    {
        if (text().isEmpty())
            return;
        QFont font = this->font();
        QTextLayout layout(QString(text()).replace(QLatin1Char('\n'), QChar(QChar::LineSeparator)), font);
        QTextOption option;
        option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        layout.setTextOption(option);
        int textHeight = arrange(layout);
        // A pack can describe an option at any length.
        while (textHeight > height() && font.pixelSize() > 10)
        {
            font.setPixelSize(font.pixelSize() - 1);
            layout.setFont(font);
            textHeight = arrange(layout);
        }

        const LobbyTheme::Tokens& t = LobbyTheme::tokens();
        const QColor ink = property("role").toString() == QLatin1String("bad") ? t.bad : t.ink2;
        QPainter painter(this);
        painter.setPen(ink);
        const int top = std::max(0, height() - textHeight);
        layout.draw(&painter, QPointF(0, top));
        // Beside the first line, on the middle of its capitals.
        const QTextLine first = layout.lineAt(0);
        const qreal middle = top + first.y() + first.ascent() - QFontMetricsF(font).capHeight() / 2.0;
        painter.drawPixmap(LobbyTheme::snapToDevice(painter, QPointF(first.x() - kIcon - kGap, middle - kIcon / 2.0)),
                           LobbyTheme::icon(QStringLiteral("information-line"), ink, kIcon, devicePixelRatioF()));
    }

  private:
    // Returns the height of the lines.
    int arrange(QTextLayout& layout) const
    {
        qreal y = 0;
        layout.beginLayout();
        for (QTextLine line = layout.createLine(); line.isValid(); line = layout.createLine())
        {
            const int icon = line.lineNumber() == 0 ? kIcon + kGap : 0;
            line.setLineWidth(std::max(1, width() - icon));
            line.setPosition(QPointF(icon + qRound((width() - icon - line.naturalTextWidth()) / 2.0), y));
            y += line.height();
        }
        layout.endLayout();
        return qRound(y);
    }

    static constexpr int kIcon = 16;
    static constexpr int kGap = 5;
};
} // namespace

// An option: a check box with its name to the right, drawn by the app's style
// sheet like the check boxes in Settings. Read-only, it shows which without
// taking clicks, and without fading as a disabled one does. A name too long
// for its column is cut short.
class UserInterface::Dialog::GameOptionBox : public QCheckBox
{
  public:
    GameOptionBox(const QString& id, const QString& label, bool readOnly, QWidget* parent)
        : QCheckBox(label, parent), m_readOnly(readOnly)
    {
        setObjectName("GameOptionBox");
        setProperty("gameOptionId", id);
        setAccessibleName(label);
        setFont(LobbyTheme::uiFont(13));
        // Only as wide as the box and its name, so the pointer lights it
        // only over what a click turns on and off.
        setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
        if (!readOnly)
            setCursor(Qt::PointingHandCursor);
    }

    QSize sizeHint() const override
    {
        const QSize hint = QCheckBox::sizeHint();
        return QSize(hint.width(), std::max(hint.height(), kOptionHeight));
    }
    QSize minimumSizeHint() const override { return QSize(std::min(100, sizeHint().width()), sizeHint().height()); }

  protected:
    bool hitButton(const QPoint& pos) const override
    {
        return !m_readOnly && (sizePolicy().horizontalPolicy() == QSizePolicy::Expanding
            ? rect().contains(pos) : QCheckBox::hitButton(pos));
    }

    void nextCheckState() override
    {
        if (!m_readOnly)
            QCheckBox::nextCheckState();
    }

    void paintEvent(QPaintEvent*) override
    {
        QStylePainter painter(this);
        QStyleOptionButton option;
        initStyleOption(&option);
        if (m_readOnly)
            option.state &= ~QStyle::State_MouseOver;
        const QRect label = style()->subElementRect(QStyle::SE_CheckBoxContents, &option, this);
        option.text = fontMetrics().elidedText(text(), Qt::ElideRight, label.width());
        painter.drawControl(QStyle::CE_CheckBox, option);
    }

  private:
    bool m_readOnly;
};

GameSettingsDialog::GameSettingsDialog(const QString& gameName, GameSettingsCatalog catalog, const QStringList& on,
                                       const GameOptionLists& lists, bool editable, int limit, QWidget* parent)
    : QDialog(parent), m_catalog(std::move(catalog)), m_editable(editable),
      m_limit(std::clamp(limit, 1, CoreGameOptionsMaxOptions)), m_gameName(gameName)
{
    setWindowTitle(tr("Game Settings"));
    setWindowIcon(QIcon(":Resource/RMG.png"));
    // Its size comes from what it holds when it's shown (showEvent).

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

    // The band: a gear, the title and the game's name.
    auto* header = new LobbyBand(this);
    auto* headerLay = new QHBoxLayout(header);
    headerLay->setContentsMargins(18, 12, 18, 12);
    headerLay->setSpacing(12);
    headerLay->addWidget(new IconLabel(QStringLiteral("settings-3-line"), LobbyTheme::Role::Accent, 28, header));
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
    body->setContentsMargins(18, 14, 8, 6); // the scroll bar in the margin
    body->setSpacing(6);
    auto* scroll = new FormScrollArea(this);
    m_scroll = scroll;
    scroll->setObjectName("GameSettingsScroll");
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->viewport()->setAutoFillBackground(false);
    auto* content = new QWidget(scroll);
    auto* sections = new QVBoxLayout(content);
    sections->setContentsMargins(0, 4, 10, 4);
    sections->setSpacing(0);

    // The pack supplies the options. Smash Remix groups them below its selectors.
    m_form = new QGridLayout;
    m_form->setHorizontalSpacing(kFormColumnGap);
    m_form->setVerticalSpacing(kFormRowGap);
    m_form->setColumnStretch(1, 1);
    sections->addLayout(m_form);
    std::vector<const CoreGameOptionInfo*> options;
    for (const CoreGameOptionInfo& option : m_catalog.Options)
    {
        if (!option.Hidden && !addSelector(content, option))
            options.push_back(&option);
    }
    for (int row = 0; row < SelectorCount; ++row)
    {
        auto* field = m_selectors[row].Field;
        if (!field)
            continue;
        if (row == StageListRow)
        {
            // Switching Custom on or off must not move the options or footer.
            auto policy = field->sizePolicy();
            policy.setRetainSizeWhenHidden(true);
            field->setSizePolicy(policy);
            m_form->addWidget(field, m_formRows++, 1);
        }
        else
            addFormRow(content, m_selectors[row].Label, field, false);
    }
    // The choices of one set apart from the boxes. Every option left is in
    // a group's row or in Other's.
    if (m_formRows > 0 && !options.empty())
        m_form->addWidget(rule(content), m_formRows++, 0, 1, 2);
    if (m_catalog.isSmashRemix() && !options.empty())
    {
        m_optionColumns = new QWidget(content);
        m_optionColumns->setObjectName("GameSettingsColumns");
        auto* groups = new QBoxLayout(QBoxLayout::LeftToRight, m_optionColumns);
        groups->setContentsMargins(0, 4, 0, 0);
        groups->setSpacing(20);
        m_form->addWidget(m_optionColumns, m_formRows++, 0, 1, 2);
    }
    for (const CoreGameOptionGroupInfo& group : m_catalog.Groups)
        addSection(content, group.Id, QString::fromStdString(group.Label), options);
    addSection(content, std::string(), m_formRows ? tr("Other", "game options without a group") : QString(), options);

    // Read-only: options the room has that this client's packs don't.
    m_otherBox = new QWidget(content);
    m_otherBox->setObjectName("GameSettingsGroup");
    m_otherList = new QVBoxLayout(m_otherBox);
    m_otherList->setContentsMargins(0, 0, 0, 0);
    m_otherList->setSpacing(kOptionSpacing);
    m_otherLabel = addFormRow(content, tr("Not in your game options packs"), m_otherBox, true);
    m_otherLabel->setVisible(false);
    m_otherBox->setVisible(false);
    fitFormLabels();
    sections->addStretch(1);
    scroll->setWidget(content);
    content->setAutoFillBackground(false); // setWidget turns it on
    body->addWidget(scroll, 1);

    // Room for three lines of help, or the Save as bar in their place.
    m_strip = new QWidget(this);
    m_strip->setFixedHeight(60);
    auto* stripLay = new QVBoxLayout(m_strip);
    stripLay->setContentsMargins(0, 0, 10, 0);
    m_help = new HelpLabel(m_strip);
    m_help->setObjectName("GameSettingsHelp");
    m_help->setFont(LobbyTheme::uiFont(14));
    stripLay->addWidget(m_help);
    body->addWidget(m_strip);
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

QButtonGroup* GameSettingsDialog::addSelectMode(QWidget* parent, Selector row, const QString& label,
                                                const QList<std::pair<QString, QString>>& choices)
{
    auto* frame = new SegmentedControl(parent);
    auto* group = frame->group();
    for (const auto& [label, help] : choices)
    {
        auto* button = frame->addButton(label, int(group->buttons().size()));
        if (!m_editable)
            button->setCursor(Qt::ArrowCursor);
        button->setMinimumWidth(button->fontMetrics().horizontalAdvance(label) + 14);
        button->setEnabled(m_editable);
        setHelp(button, help);
    }
    m_selectors[row] = { label, frame };
    return group;
}

bool GameSettingsDialog::addSelector(QWidget* parent, const CoreGameOptionInfo& option)
{
    if (!remixOption(&option))
        return false;
    if (option.Id == "vanilla-css")
    {
        m_characterMode = addSelectMode(parent, CharacterSelect, tr("Character select"), {
            { tr("Remix"), tr("Default: Smash Remix's full character select screen.") },
            { tr("Vanilla"), tr("The original 12 characters on the original character select screen.") },
        });
        connect(m_characterMode, &QButtonGroup::idClicked, this, [this](int mode) { toggle("vanilla-css", mode == 1); });
        return true;
    }
    if (option.Id == "j-gameplay")
    {
        m_regionMode = addSelectMode(parent, RegionProfile, tr("Region profile"), {
            { tr("North America"), tr("Default: The North American version Smash Remix is built on.") },
            { tr("Japan"), tr("Japanese version gameplay using Remix's built in regional settings and variants.") },
        });
        connect(m_regionMode, &QButtonGroup::idClicked, this, [this](int mode) { toggle("j-gameplay", mode == 1); });
        return true;
    }
    if (option.Id == "vanilla-sss" && m_catalog.takesList("stage-list"))
    {
        m_stageMode = addSelectMode(parent, StageSelect, tr("Stage select"), {
            { tr("Remix"), tr("Default: Smash Remix's full stage select screen.") },
            { tr("Vanilla"), tr("The original 9 stages on the original stage select screen.") },
            { tr("Custom"), tr("Your own stage list and stage select screen - any way you want it!") },
        });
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
        return true;
    }
    if (option.Id == "stage-list" && option.StageList && m_catalog.option("vanilla-sss"))
    {
        // Its own row under Stage select: the list, and its button as wide
        // as its words.
        auto* field = new QWidget(parent);
        field->setObjectName("GameSettingsStageListRow");
        const StageRow& stage = addStageRow(field, option);
        stage.Combo->setFixedHeight(34); // the button's
        stage.Button->setButtonSize(LobbyButton::Size::Medium);
        stage.Button->setSidePadding(6); // the rest of the width is the list's
        auto* line = new QHBoxLayout(field);
        line->setContentsMargins(0, 0, 0, 0);
        line->setSpacing(6);
        line->addWidget(stage.Combo, 1);
        line->addWidget(stage.Button);
        m_selectors[StageListRow] = { QString::fromStdString(option.Label), field };
        return true;
    }
    return false;
}

void GameSettingsDialog::addSection(QWidget* parent, const std::string& group, const QString& heading,
                                    const std::vector<const CoreGameOptionInfo*>& options)
{
    QWidget* section = nullptr;
    QVBoxLayout* column = nullptr;
    for (const CoreGameOptionInfo* option : options)
    {
        if (option->Group != group)
            continue;
        if (!section)
        {
            section = new QWidget(parent);
            section->setObjectName("GameSettingsGroup");
            column = new QVBoxLayout(section);
            column->setContentsMargins(0, 0, 0, 0);
            if (m_optionColumns)
            {
                column->setSpacing(1);
                auto* title = new QLabel(heading, section);
                title->setFont(LobbyTheme::uiFont(13, QFont::DemiBold));
                title->setContentsMargins(8, 0, 0, 4);
                column->addWidget(title);
                static_cast<QBoxLayout*>(m_optionColumns->layout())->addWidget(section, 1, Qt::AlignTop);
            }
            else
            {
                column->setSpacing(kOptionSpacing);
                addFormRow(parent, heading, section, true);
            }
        }
        if (option->StageList)
            column->addWidget(buildStageListRow(section, *option));
        else
            column->addWidget(buildOptionBox(section, *option), 0, m_optionColumns ? Qt::Alignment() : Qt::AlignLeft);
    }
}

QLabel* GameSettingsDialog::addFormRow(QWidget* parent, const QString& label, QWidget* field, bool top)
{
    const int row = m_formRows++;
    if (label.isEmpty())
    {
        // Nothing to name it by (a pack without groups): across the form.
        m_form->addWidget(field, row, 0, 1, 2);
        return nullptr;
    }
    QLabel* name = formLabel(label, parent);
    // Beside a column of boxes, on the first one's line.
    if (top)
        name->setProperty("firstLine", true);
    m_form->addWidget(name, row, 0, top ? Qt::AlignLeft | Qt::AlignTop : Qt::AlignLeft | Qt::AlignVCenter);
    m_form->addWidget(field, row, 1);
    m_formLabels << name;
    return name;
}

void GameSettingsDialog::fitFormLabels()
{
    // Sized with the font the style sheets give them.
    int widest = 0;
    for (QLabel* label : std::as_const(m_formLabels))
    {
        // The guest's row of options this client lacks never shows for the
        // host; it doesn't widen the host's column.
        if (label == m_otherLabel && m_editable)
            continue;
        label->ensurePolished();
        widest = std::max(widest, label->fontMetrics().horizontalAdvance(label->text()));
    }
    const int width = m_optionColumns ? std::clamp(widest + 1, 116, kLabelMaxWidth)
                                   : widest > 0 ? std::min(widest + 1, kLabelMaxWidth) : kLabelMaxWidth;
    for (QLabel* label : std::as_const(m_formLabels))
    {
        label->setWordWrap(true);
        // A fixed size of its own: the form doesn't have to work out
        // heights for widths, so the dialog's fits it exactly.
        QSizePolicy policy = label->sizePolicy();
        policy.setHeightForWidth(false);
        label->setSizePolicy(policy);
        const int top = label->property("firstLine").toBool()
            ? std::max(0, (kOptionHeight - label->fontMetrics().height()) / 2) : 0;
        label->setContentsMargins(0, top, 0, 0);
        label->setFixedSize(width, label->heightForWidth(width));
    }
}

void GameSettingsDialog::queueFit()
{
    if (m_fitQueued || m_fittedHeight == 0)
        return;
    m_fitQueued = true;
    QTimer::singleShot(0, this, [this]() {
        m_fitQueued = false;
        fitToContent();
    });
}

void GameSettingsDialog::fitToContent()
{
    // What the form asks for now, with the rows that came or went: a layout
    // keeps its sizes until told, and nested ones aren't told by theirs.
    const std::function<void(QLayout*)> forget = [&forget](QLayout* layout) {
        for (int i = 0; i < layout->count(); ++i)
        {
            if (QLayout* inner = layout->itemAt(i)->layout())
                forget(inner);
        }
        layout->invalidate();
    };
    if (QLayout* form = m_scroll->widget() ? m_scroll->widget()->layout() : nullptr)
        forget(form);
    m_scroll->updateGeometry();
    forget(layout());
    const QRect screen = (parentWidget() ? parentWidget()->screen() : this->screen())->availableGeometry();
    const QSize hint = sizeHint();
    const int least = minimumSizeHint().height();
    const int wanted = std::clamp(hint.height(), least, std::max(least, screen.height() * 9 / 10));
    if (m_fittedHeight == 0)
    {
        // First shown: as wide as it opens, wider for a long name up to a
        // point (past it the name is cut short), and as tall as its form.
        const int width = std::clamp(hint.width(), m_optionColumns ? 600 : kDialogWidth, kMaxDialogWidth);
        resize(std::min(width, screen.width()), wanted);
        m_fittedHeight = height();
        m_fittedWanted = wanted;
        return;
    }
    const int grew = wanted - m_fittedWanted;
    m_fittedWanted = wanted;
    if (height() == m_fittedHeight)
    {
        // As it was fitted: it fits again, taller or shorter.
        resize(width(), wanted);
    }
    else if (grew > 0 && height() < wanted)
    {
        // Sized by the player: taller by what came, as far as it needs.
        resize(width(), std::min(wanted, height() + grew));
    }
    if (height() == wanted)
        m_fittedHeight = height();
}

void GameSettingsDialog::showEvent(QShowEvent* event)
{
    // Before QDialog's, which centers it on its parent at this size.
    if (m_fittedHeight == 0)
    {
        // Measure the two-column layout before responding to the scroll
        // area's provisional (often much narrower) size during construction.
        fitToContent();
        if (m_optionColumns)
        {
            m_optionColumns->installEventFilter(this);
            fitOptionColumns();
        }
    }
    QDialog::showEvent(event);
}

QWidget* GameSettingsDialog::buildOptionBox(QWidget* parent, const CoreGameOptionInfo& option)
{
    const QString id = QString::fromStdString(option.Id);
    auto* box = new GameOptionBox(id, QString::fromStdString(option.Label), !m_editable, parent);
    if (m_optionColumns)
        box->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    if (m_editable)
        connect(box, &QCheckBox::toggled, this, [this, id](bool checked) { toggle(id, checked); });
    else // Accessibility can still flip it; it shows the room's state, so it goes back.
        connect(box, &QCheckBox::toggled, this, &GameSettingsDialog::refresh);
    m_rows.push_back({ id, box, QString::fromStdString(option.Description) });
    return box;
}

void GameSettingsDialog::setHelp(QWidget* widget, const QString& text)
{
    widget->setProperty("help", text);
    widget->installEventFilter(this);
}

void GameSettingsDialog::fitOptionColumns()
{
    auto* groups = static_cast<QBoxLayout*>(m_optionColumns->layout());
    const bool stack = m_optionColumns->width() < 2 * 230 + 20;
    groups->setDirection(stack ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
    groups->setSpacing(stack ? 12 : 20);
}

bool GameSettingsDialog::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == m_optionColumns)
    {
        if (event->type() == QEvent::Resize)
            fitOptionColumns();
        return QDialog::eventFilter(watched, event);
    }
    auto* widget = qobject_cast<QWidget*>(watched);
    switch (event->type())
    {
    case QEvent::Enter:
        m_hovered = widget;
        showHelp();
        break;
    case QEvent::Leave:
        if (m_hovered == widget)
            m_hovered = nullptr;
        showHelp();
        break;
    case QEvent::FocusIn:
    {
        const Qt::FocusReason reason = static_cast<QFocusEvent*>(event)->reason();
        if (reason == Qt::TabFocusReason || reason == Qt::BacktabFocusReason || reason == Qt::ShortcutFocusReason)
            m_focused = widget;
        showHelp();
        break;
    }
    case QEvent::FocusOut:
        if (m_focused == widget)
            m_focused = nullptr;
        showHelp();
        break;
    default:
        break;
    }
    return QDialog::eventFilter(watched, event);
}

void GameSettingsDialog::setNote(const QString& text)
{
    m_note = text;
    showHelp();
}

void GameSettingsDialog::setError(const QString& text)
{
    m_error = text;
    if (!text.isEmpty())
        closeSaveBar(); // It's where the error shows.
    showHelp();
}

void GameSettingsDialog::showHelp()
{
    const auto help = [](const QWidget* widget) { return widget ? widget->property("help").toString() : QString(); };
    QString text = m_error;
    for (const QString& next : { help(m_hovered), help(m_focused), m_note })
    {
        if (text.isEmpty())
            text = next;
    }
    setLabelRole(m_help, m_error.isEmpty() ? "ink2" : "bad");
    m_help->setText(text);
}

QString GameSettingsDialog::limitText() const
{
    return m_limitNote.isEmpty() ? tr("At most %1 game options can be on at once.").arg(m_limit) : m_limitNote;
}

QWidget* GameSettingsDialog::buildStageListRow(QWidget* parent, const CoreGameOptionInfo& option)
{
    auto* row = new QWidget(parent);
    row->setObjectName("GameSettingsStageListRow");
    auto* lay = new QVBoxLayout(row);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(3);
    const StageRow& stage = addStageRow(row, option);
    auto* title = formLabel(QString::fromStdString(option.Label), row);
    title->setBuddy(stage.Combo);
    lay->addWidget(title);
    auto* line = new QHBoxLayout;
    line->setContentsMargins(0, 0, 0, 0);
    line->setSpacing(8);
    line->addWidget(stage.Combo, 1);
    line->addWidget(stage.Button);
    lay->addLayout(line);
    return row;
}

GameSettingsDialog::StageRow& GameSettingsDialog::addStageRow(QWidget* parent, const CoreGameOptionInfo& option)
{
    const QString id = QString::fromStdString(option.Id);
    const QString label = QString::fromStdString(option.Label);
    StageRow stage;
    stage.Id = id;
    CoreStageListInfo info;
    m_catalog.stageList(id, info);
    stage.Combo = new StageListCombo(m_catalog.RomMd5, info, parent);
    stage.Combo->setObjectName("GameSettingsStageListCombo");
    stage.Combo->setProperty("gameOptionId", id);
    stage.Combo->setMinimumHeight(28);
    stage.Combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    stage.Combo->setMinimumContentsLength(6);
    stage.Combo->view()->setMinimumWidth(280); // a name beside its buttons
    stage.Combo->setAccessibleName(label);
    stage.Button = new LobbyButton(m_editable ? tr("Edit...") : tr("View..."), LobbyButton::Kind::Secondary, parent);
    stage.Button->setObjectName("GameSettingsStagesButton");
    stage.Button->setIconName(m_editable ? QStringLiteral("edit-line") : QStringLiteral("eye-line"));
    stage.Button->setButtonSize(LobbyButton::Size::Small);
    stage.Button->setAccessibleName(m_editable ? tr("Edit %1").arg(label) : tr("View %1").arg(label));
    if (m_editable)
        connect(stage.Combo, QOverload<int>::of(&QComboBox::activated), this, [this, id](int index) { pickStageList(id, index); });
    // Saved lists renamed and deleted in it show in the room's too.
    connect(stage.Combo, &StageListCombo::entriesChanged, this, [this]() {
        refresh();
        emit savedSetsChanged();
    });
    connect(stage.Button, &QPushButton::clicked, this, [this, id]() { openStageList(id); });
    m_stageRows.push_back(stage);
    return m_stageRows.back();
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
        // A lobby's ruleset's list, by the ruleset's name.
        if (const QString name = m_catalog.rulesetListName(id, it->first, m_lists.value(id)); !name.isEmpty())
            return name;
    }
    return it->second;
}

void GameSettingsDialog::refreshStageRows()
{
    for (const StageRow& stage : m_stageRows)
    {
        const bool on = m_on.contains(stage.Id);
        // Stage select turns this one on and off.
        const bool underMode = m_stageMode && stage.Id == QLatin1String("stage-list");
        CoreStageListInfo info;
        const bool known = m_catalog.stageList(stage.Id, info);
        const bool active = !underMode || on;
        const QString code = on ? m_lists.value(stage.Id) : QString();
        const CoreStageList entries = known ? stageListFor(info, code) : CoreStageList();
        // The list: every choice for the host, the room's for anyone else.
        const QList<SavedStageList> saved = known ? m_catalog.savedStageLists(stage.Id) : QList<SavedStageList>();
        const StageListChoice choice = m_catalog.stageListChoiceFor(stage.Id, code, saved);
        QList<GameSettingsListItem> items;
        int current = 0;
        if (m_editable && active)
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
                               : !name.isEmpty() ? (entries.empty() ? name : stageListNameText(name, info.stageCount(entries)))
                               : entries.empty() ? tr("The host's list")
                                                 : tr("Custom (%1)", "a stage list that isn't a preset or saved, with how many stages it has")
                                                       .arg(stageCountText(info.stageCount(entries)));
            items.append({ text, QString(), QString() });
        }
        // The lobby server would drop a list; an option already on can still
        // go off.
        const bool blocked = !m_listsUnavailable.isEmpty() && !on;
        if (underMode)
        {
            if (m_editable && on && !items.isEmpty())
            {
                items.removeFirst(); // Off: Remix and Vanilla are picked above.
                --current;
            }
            for (GameSettingsListItem& item : items)
                item.Tip.clear();
        }
        stage.Combo->setItems(items);
        {
            const QSignalBlocker blocker(stage.Combo);
            stage.Combo->setCurrentIndex(current);
        }
        if (const bool roomList = !m_editable && on; stage.Combo->property("roomList").toBool() != roomList)
        {
            stage.Combo->setProperty("roomList", roomList);
            stage.Combo->style()->unpolish(stage.Combo);
            stage.Combo->style()->polish(stage.Combo);
        }
        stage.Combo->setEnabled(active && m_editable && known && !blocked);
        stage.Button->setEnabled(active && known && (m_editable ? m_listsUnavailable.isEmpty() : !entries.empty()));
        setHelp(stage.Combo, blocked ? m_listsUnavailable : QString());
        setHelp(stage.Button, m_listsUnavailable);
        if (underMode && m_selectors[StageListRow].Field)
            m_selectors[StageListRow].Field->setVisible(on);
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
    setError(QString());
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
        setNote(QString());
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
    // Lists saved there show in the list here, and in the room's.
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
        setError(QString());
        if (!made.isEmpty())
        {
            m_lists.insert(id, made);
            if (!m_on.contains(id))
            {
                toggle(id, true);
                return;
            }
            setNote(QString());
        }
        else if (m_on.contains(id))
        {
            // No stages: the option can't be on.
            m_lists.remove(id);
            m_on.removeAll(id);
            setNote(tr("Turned %1 off: its list has no stages.").arg(labelOf(id)));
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
    setError(QString());
    // Why it didn't change goes before the help of what was just clicked.
    if (next.size() > m_limit)
    {
        setError(limitText());
        refresh();
        return;
    }
    if (on && m_catalog.takesList(id) && !m_listsUnavailable.isEmpty())
    {
        setError(m_listsUnavailable);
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
    setNote(QString());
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
            const QSignalBlocker blocker(row.Box);
            row.Box->setChecked(on || implied);
        }
        const bool fits = !m_editable || on || selectionAfterToggle(row.Id, true).size() <= m_limit;
        row.Box->setEnabled(!implied && fits);
        setHelp(row.Box, implied ? tr("Vanilla character select limits random picks to the original 12.")
                         : fits ? row.Description : limitText());
    }
    if (m_characterMode)
        m_characterMode->button(vanillaRoster ? 1 : 0)->setChecked(true);
    if (m_regionMode)
        m_regionMode->button(m_on.contains("j-gameplay") ? 1 : 0)->setChecked(true);
    if (m_stageMode)
    {
        const bool custom = m_on.contains("stage-list");
        const bool blocked = m_editable && !custom && !m_listsUnavailable.isEmpty();
        m_stageMode->button(custom ? 2 : m_on.contains("vanilla-sss") ? 1 : 0)->setChecked(true);
        m_stageMode->button(2)->setEnabled(m_editable && !blocked);
        if (blocked)
            setHelp(m_stageMode->button(2), m_listsUnavailable);
    }
    refreshStageRows();

    // Only a set that isn't in the list already can be saved.
    if (m_saveAsButton)
    {
        const QString why = saveBlocker();
        m_saveAsButton->setEnabled(why.isEmpty());
        m_saveAsButton->setToolTip(why);
        // Enter and Space shouldn't go on to Cancel once it's gone.
        const bool changed = changedSaved() >= 0;
        if (!changed && m_saveButton->hasFocus())
            m_mainButton->setFocus();
        m_saveButton->setVisible(changed);
        m_saveButton->setEnabled(why.isEmpty());
        m_saveButton->setToolTip(why);
        if (!m_saveBar->isHidden())
            checkSaveName();
    }
    showHelp();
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
    // A lobby's ruleset can be kept as a copy: the lobby may take it back.
    if (const CoreGameOptionPresetInfo* preset = m_catalog.presetFor(m_on, m_lists); preset && !preset->Server)
        return tr("These are the %1 preset's settings.").arg(QString::fromStdString(preset->Label));
    if (const SavedGameSettings* saved = savedMatching(m_on, m_lists))
        return m_editable ? tr("These are saved as \"%1\".").arg(saved->Name)
                          : tr("You already have these saved as \"%1\".").arg(saved->Name);
    return QString();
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
            otherLabels << GameSettingsCatalog::markedName(option.id, option.label);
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
        setNote(naming ? tr("The host changed the game settings while you were naming them, so nothing was saved.") : QString());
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

    while (m_otherList->count() > 0)
    {
        QLayoutItem* item = m_otherList->takeAt(0);
        delete item->widget();
        delete item;
    }
    // One under the other, like a group's.
    for (int i = 0; i < unknown.size(); ++i)
    {
        auto* box = new GameOptionBox(unknown.at(i).id, otherLabels.at(i), true, m_otherBox);
        box->setChecked(true);
        connect(box, &QCheckBox::toggled, box, [box]() {
            const QSignalBlocker blocker(box);
            box->setChecked(true);
        });
        m_otherList->addWidget(box, 0, Qt::AlignLeft);
    }
    m_otherBox->setVisible(!unknown.isEmpty());
    m_otherLabel->setVisible(!unknown.isEmpty());
    queueFit();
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
    if (!error.isEmpty() || (m_check && !m_check(chosen(), chosenLists(), error)))
    {
        setError(error);
        return;
    }
    accept();
}

//
// Saved sets
//

void GameSettingsDialog::enableSavedSets(const QString& romMd5, const QString& openedId)
{
    if (romMd5.isEmpty() || m_saveAsButton)
        return;
    m_romMd5 = romMd5;
    m_saved = m_catalog.savedSets(romMd5);
    const GameSettingsChoice opened = m_catalog.choiceFor(m_on, m_lists, m_saved, openedId);
    if (opened.Type == GameSettingsChoice::Kind::Saved)
        m_openedId = opened.Id;

    // Save as: a name field in place of the help, not a dialog of its own.
    m_saveBar = new QWidget(m_strip);
    m_saveBar->setObjectName("GameSettingsSaveBar");
    auto* barLay = new QVBoxLayout(m_saveBar);
    barLay->setContentsMargins(0, 0, 0, 0);
    barLay->setSpacing(4);
    auto* fieldRow = new QHBoxLayout;
    fieldRow->setSpacing(8);
    fieldRow->addWidget(headingLabel(tr("Save as"), m_saveBar));
    m_saveName = new QLineEdit(m_saveBar);
    m_saveName->setObjectName("GameSettingsSaveName");
    m_saveName->setMaxLength(GameSettingsCatalog::MaxSavedNameLength);
    m_saveName->setMinimumHeight(30);
    m_saveName->setPlaceholderText(tr("Ruleset name"));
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
    barLay->addWidget(m_saveMessage, 1);
    m_saveBar->setVisible(false);
    m_strip->layout()->addWidget(m_saveBar);
    connect(m_saveName, &QLineEdit::textChanged, this, &GameSettingsDialog::checkSaveName);
    connect(m_saveConfirm, &QPushButton::clicked, this, &GameSettingsDialog::saveAs);
    connect(cancel, &QPushButton::clicked, this, &GameSettingsDialog::closeSaveBar);

    m_saveAsButton = new LobbyButton(tr("Save as..."), LobbyButton::Kind::Secondary, this);
    m_saveAsButton->setObjectName("GameSettingsSaveAs");
    m_saveAsButton->setIconName(QStringLiteral("add-line"));
    m_saveAsButton->setButtonSize(LobbyButton::Size::Large);
    m_footer->insertWidget(0, m_saveAsButton);
    connect(m_saveAsButton, &QPushButton::clicked, this, &GameSettingsDialog::openSaveBar);

    m_saveButton = new LobbyButton(tr("Save"), LobbyButton::Kind::Secondary, this);
    m_saveButton->setObjectName("GameSettingsSave");
    m_saveButton->setIconName(QStringLiteral(":/icons/white/svg/save-3-line.svg"));
    m_saveButton->setButtonSize(LobbyButton::Size::Large);
    m_footer->insertWidget(1, m_saveButton);
    connect(m_saveButton, &QPushButton::clicked, this, &GameSettingsDialog::save);

    refresh();
}

void GameSettingsDialog::refreshPresets()
{
    if (m_catalog.RomMd5.isEmpty())
        return;
    // Only the presets come from the lobby: the options, and so the switches,
    // stay as they are.
    m_catalog.Presets = GameSettingsCatalog::forRom(m_catalog.RomMd5).Presets;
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
    setError(QString());
    m_help->setVisible(false);
    m_saveBar->setVisible(true);
    // A lobby's ruleset's name, to keep or type over.
    const CoreGameOptionPresetInfo* ruleset = m_catalog.presetFor(m_on, m_lists);
    const QString rulesetName = ruleset && ruleset->Server ? QString::fromStdString(ruleset->Label) : QString();
    if (m_editable)
    {
        m_saveName->setText(rulesetName);
    }
    else
    {
        setNote(QString());
        // Saved sets made elsewhere since count too.
        m_saved = m_catalog.savedSets(m_romMd5);
        refresh();
        // The host's name for their saved set, to keep or type over.
        m_saveName->setText(m_roomSavedByHost ? m_roomPresetLabel : rulesetName);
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
    m_help->setVisible(true);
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
    if (existing >= 0)
    {
        replaceSaved(existing, name);
        return;
    }
    // A new id of this client's own, also for a copy of the host's saved set.
    // A stage list goes with the set.
    m_openedId = GameSettingsCatalog::newSavedId(m_saved);
    m_saved.append({ m_openedId, name, m_on, QString(), m_catalog.listsFor(m_on, m_lists) });
    closeSaveBar();
    storeSaved(m_editable ? tr("Saved as \"%1\". It's in the Game settings list now.").arg(name)
                          : tr("Saved as \"%1\". It's in your Game settings list when you host.").arg(name));
}

void GameSettingsDialog::save()
{
    const int index = changedSaved();
    if (index >= 0 && saveBlocker().isEmpty())
        replaceSaved(index, m_saved.at(index).Name);
}

void GameSettingsDialog::replaceSaved(int index, const QString& name)
{
    // Same id, so a room or a remembered choice using it follows.
    m_saved[index].Name = name;
    m_saved[index].Options = m_on;
    m_saved[index].Lists = m_catalog.listsFor(m_on, m_lists);
    m_openedId = m_saved.at(index).Id;
    closeSaveBar();
    storeSaved(tr("Replaced \"%1\" with these settings.").arg(name));
}

int GameSettingsDialog::changedSaved() const
{
    if (!m_editable || m_openedId.isEmpty())
        return -1;
    for (int i = 0; i < m_saved.size(); ++i)
    {
        const SavedGameSettings& set = m_saved.at(i);
        if (set.Id == m_openedId)
            return sameSet(set.Options, m_on) && set.Lists == m_catalog.listsFor(m_on, m_lists) ? -1 : i;
    }
    return -1;
}

void GameSettingsDialog::storeSaved(const QString& note)
{
    GameSettingsCatalog::storeSavedSets(m_romMd5, m_saved);
    // Read back, so the list is sorted and checked like everywhere else.
    m_saved = m_catalog.savedSets(m_romMd5);
    m_catalog.lastUnsaved(m_saved); // dropped when these are it
    setError(QString());
    setNote(note);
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
