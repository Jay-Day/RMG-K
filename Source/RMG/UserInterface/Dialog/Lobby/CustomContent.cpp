/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 3.
 */
#ifdef NETPLAY

#include "CustomContent.hpp"
#include "GameSettingsDialog.hpp"

#include <QByteArray>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QtEndian>

#include <algorithm>

using namespace UserInterface::Dialog;

namespace
{
const QString kMorePrefix = QStringLiteral("gs-more-");
const QString kPatchPrefix = QStringLiteral("patch:");
// The lobby server takes labels of up to 48 characters.
constexpr int kMaxNameLength = 48;

// "gs-<lines>-<hash>" or "gs-more-<count>-<hash>".
QRegularExpressionMatch matchCodeEntry(const QString& id)
{
    static const QRegularExpression pattern(
        QRegularExpression::anchoredPattern(QStringLiteral("gs-(more-)?([1-9][0-9]{0,6})-[0-9a-f]{16}")));
    return pattern.match(id);
}

// What a code does, as bytes: each line's address and value. Empty when it
// can't run.
QByteArray codeBytes(const CoreCheat& cheat)
{
    std::vector<CoreCheatCode> lines;
    if (!CoreGetNetplayCheatCodes(cheat, lines))
        return {};
    QByteArray bytes;
    bytes.reserve(qsizetype(lines.size()) * 8);
    for (const CoreCheatCode& line : lines)
    {
        const quint32 words[2] = { qToBigEndian(quint32(line.Address)), qToBigEndian(quint32(line.Value)) };
        bytes.append(reinterpret_cast<const char*>(words), sizeof(words));
    }
    return bytes;
}

QString hashText(const QByteArray& bytes)
{
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).left(8).toHex());
}

QString codeKey(const QByteArray& bytes)
{
    return QStringLiteral("gs-%1-%2").arg(bytes.size() / 8).arg(hashText(bytes));
}

// The codes RMG-K ships for this ROM, one entry per option choice.
QSet<QByteArray> shippedCodes(const QString& romFile)
{
    struct Entry
    {
        QDateTime modified;
        qint64 size = 0;
        QSet<QByteArray> codes;
    };
    static QHash<QString, Entry> cache;

    const QFileInfo info(romFile);
    const auto known = cache.constFind(romFile);
    if (known != cache.constEnd() && known->modified == info.lastModified() && known->size == info.size())
        return known->codes;

    std::vector<CoreCheat> cheats;
    if (romFile.isEmpty() || !CoreGetBundledCheats(romFile.toStdU32String(), cheats))
        return {};

    Entry entry{ info.lastModified(), info.size(), {} };
    for (CoreCheat& cheat : cheats)
    {
        const std::vector<CoreCheatOption> options = std::move(cheat.CheatOptions);
        cheat.CheatOptions.clear();
        entry.codes.insert(codeBytes(cheat));
        for (const CoreCheatOption& option : options)
        {
            cheat.CheatOptions = { option };
            entry.codes.insert(codeBytes(cheat));
        }
    }
    entry.codes.remove(QByteArray());
    cache.insert(romFile, entry);
    return entry.codes;
}

// The codes that none of these keys stands for.
QList<CustomContent::Code> codesWithoutKey(const QList<CustomContent::Code>& codes, const QSet<QString>& keys)
{
    qsizetype known = 0;
    while (known < codes.size() && keys.contains(codes.at(known).Key))
        known++;
    // The rest may be together, under one key.
    for (const QString& key : keys)
    {
        if (!key.startsWith(kMorePrefix))
            continue;
        const qsizetype count = key.mid(kMorePrefix.size()).section(QLatin1Char('-'), 0, 0).toLongLong();
        if (count > 0 && count >= codes.size() - known && count <= codes.size() &&
            CustomContent::moreKey(codes.last(count)) == key)
            return {};
    }
    QList<CustomContent::Code> without = codes;
    without.removeIf([&keys](const CustomContent::Code& code) { return keys.contains(code.Key); });
    return without;
}
} // namespace

QString CustomContent::moreKey(const QList<Code>& codes)
{
    QByteArray keys;
    for (const Code& code : codes)
        keys += code.Key.toLatin1() + '\n';
    return kMorePrefix + QStringLiteral("%1-%2").arg(codes.size()).arg(hashText(keys));
}

QList<CustomContent::Code> CustomContent::customCodes(const QString& romFile, const std::vector<CoreCheat>& cheats)
{
    const QSet<QByteArray> shipped = shippedCodes(romFile);
    QSet<QString> seen;
    QList<Code> codes;
    for (const CoreCheat& cheat : cheats)
    {
        const QByteArray bytes = codeBytes(cheat);
        if (bytes.isEmpty() || shipped.contains(bytes))
            continue;
        const QString key = codeKey(bytes);
        if (seen.contains(key))
            continue;
        seen.insert(key);
        codes.append({ key, QString::fromStdString(cheat.Name) });
    }
    return codes;
}

void CustomContent::removeCustomCodes(const QString& romFile, std::vector<CoreCheat>& cheats)
{
    const QSet<QByteArray> shipped = shippedCodes(romFile);
    const auto isCustom = [&shipped](const CoreCheat& cheat) {
        const QByteArray bytes = codeBytes(cheat);
        return !bytes.isEmpty() && !shipped.contains(bytes);
    };
    cheats.erase(std::remove_if(cheats.begin(), cheats.end(), isCustom), cheats.end());
}

QString CustomContent::patchKey(const QString& optionId, const QString& param)
{
    return kPatchPrefix + optionId + QLatin1Char(':') + param;
}

bool CustomContent::isCustomOption(const QString& optionId)
{
    return optionId.startsWith(QLatin1String("custom-"));
}

QString CustomContent::cleanName(const QString& text, int maxLength)
{
    QString name;
    int length = 0;
    int marks = 0;
    bool space = false;
    for (const uint c : text.toUcs4())
    {
        switch (QChar::category(c))
        {
        case QChar::Other_Control:
        case QChar::Separator_Line:
        case QChar::Separator_Paragraph:
        case QChar::Separator_Space:
            space = !name.isEmpty();
            continue;
        case QChar::Other_Format:
        case QChar::Other_Surrogate:
        case QChar::Other_PrivateUse:
        case QChar::Other_NotAssigned:
            continue;
        case QChar::Mark_NonSpacing:
        case QChar::Mark_Enclosing:
            // Stacked accents would run into the lines above and below.
            if (++marks > 2)
                continue;
            break;
        default:
            marks = 0;
            break;
        }
        if (c == QChar::ReplacementCharacter)
            continue;
        if (length + (space ? 2 : 1) > maxLength)
            break;
        if (space)
        {
            name += QLatin1Char(' ');
            length++;
            space = false;
        }
        name += QChar::fromUcs4(c);
        length++;
    }
    return name;
}

QList<LobbyClient::LobbyGameOption> CustomContent::codeEntries(const QList<Code>& codes, int places, bool plainNames)
{
    QList<LobbyClient::LobbyGameOption> entries;
    if (places <= 0)
        return entries;
    const qsizetype single = codes.size() <= places ? codes.size() : places - 1;
    for (qsizetype i = 0; i < single; i++)
    {
        QString name = plainNames ? QString() : cleanName(codes.at(i).Name, kMaxNameLength);
        if (name.isEmpty())
            name = QStringLiteral("Custom code %1").arg(i + 1);
        entries.append({ codes.at(i).Key, name });
    }
    if (single < codes.size())
        entries.append({ moreKey(codes.mid(single)), QStringLiteral("%1 custom codes").arg(codes.size() - single) });
    return entries;
}

bool CustomContent::isCodeEntry(const QString& id)
{
    return matchCodeEntry(id).hasMatch();
}

QList<CustomContent::Item> CustomContent::customItems(const QString& romMd5, const QString& romFile,
                                                      const QList<LobbyClient::LobbyGameOption>& options,
                                                      const QString& presetId,
                                                      const QList<LobbyClient::LobbyGameOption>& codes)
{
    QList<Item> items;
    if (!codes.isEmpty())
    {
        QSet<QString> shipped;
        for (const QByteArray& bytes : shippedCodes(romFile))
            shipped.insert(codeKey(bytes));
        for (const auto& code : codes)
        {
            const QRegularExpressionMatch match = matchCodeEntry(code.id);
            if (!match.hasMatch() || shipped.contains(code.id))
                continue;
            Item item;
            item.Key = code.id;
            const int count = match.captured(2).toInt();
            if (match.capturedLength(1) > 0)
            {
                item.More = count;
                item.Name = (count == 1
                    ? QCoreApplication::translate("UserInterface::Dialog::CustomContent", "%1 more code")
                    : QCoreApplication::translate("UserInterface::Dialog::CustomContent", "%1 more codes")).arg(count);
            }
            else
            {
                item.Lines = count;
                item.Name = cleanName(code.label, kMaxNameLength);
                if (item.Name.isEmpty())
                    item.Name = QCoreApplication::translate("UserInterface::Dialog::CustomContent", "Code without a name");
            }
            items.append(item);
        }
    }

    if (options.isEmpty())
        return items;
    const std::vector<CoreGameOptionInfo> known = CoreGetGameOptions(romMd5.toStdString(), GameSettingsCatalog::language());
    const auto findKnown = [&known](const QString& id) {
        return std::find_if(known.begin(), known.end(), [&id](const CoreGameOptionInfo& info) {
            return QString::fromStdString(info.Id) == id;
        });
    };
    const auto add = [&](const QString& id, const QString& param, const QString& label) {
        if (!isCustomOption(id))
            return;
        const auto own = findKnown(id);
        Item item;
        item.Key = patchKey(id, param);
        item.Name = cleanName(own != known.end() ? QString::fromStdString(own->Label) : label, kMaxNameLength);
        if (item.Name.isEmpty())
            item.Name = id;
        item.Patch = true;
        items.append(item);
    };
    QStringList on;
    for (const auto& option : options)
    {
        on << option.id;
        add(option.id, option.param, option.label);
    }
    // A preset can add options for more players, which the room doesn't list.
    for (const QString& id : GameSettingsCatalog::forRom(romMd5).matchOptions(on, presetId, 4))
    {
        if (!on.contains(id))
            add(id, QString(), id);
    }
    return items;
}

QList<CustomContent::Item> CustomContent::sentItems(const QString& romMd5, const QString& romFile,
                                                    const std::vector<CoreCheat>& cheats,
                                                    const CoreNetplayGameOptions& gameOptions,
                                                    const QSet<QString>& known)
{
    QList<LobbyClient::LobbyGameOption> options;
    for (const CoreNetplayGameOption& option : gameOptions.Options)
        options.append({ QString::fromStdString(option.Id), QString::fromStdString(option.Label),
                         QString::fromStdString(option.Param) });
    const QList<Code> codes = codesWithoutKey(customCodes(romFile, cheats), known);
    QList<Item> items = customItems(romMd5, romFile, options, QString(), codeEntries(codes, int(codes.size()), false));
    items.removeIf([&known](const Item& item) { return known.contains(item.Key); });
    return items;
}

void CustomContent::measurePatches(const QString& romMd5, const QString& romFile, QList<Item>& items)
{
    for (Item& item : items)
    {
        if (!item.Patch)
            continue;
        const QString id = item.Key.mid(kPatchPrefix.size()).section(QLatin1Char(':'), 0, 0);
        const std::string param = item.Key.mid(kPatchPrefix.size() + id.size() + 1).toStdString();
        std::map<std::string, std::string> lists;
        if (!param.empty())
            lists[id.toStdString()] = param;
        CoreNetplayGameOptions resolved;
        if (CoreResolveGameOptions(romFile.toStdU32String(), romMd5.toStdString(), { id.toStdString() }, lists, resolved))
            item.Bytes = qint64(resolved.TotalPatchBytes());
    }
}

bool CustomContent::isAccepted(const QString& romFile, const std::vector<CoreCheat>& cheats,
                               const CoreNetplayGameOptions& gameOptions, const QSet<QString>& accepted)
{
    // Patches never come from the host, only an option's id: a shipped id
    // gives this client's shipped patches.
    for (const CoreNetplayGameOption& option : gameOptions.Options)
    {
        const QString id = QString::fromStdString(option.Id);
        if (isCustomOption(id) && !accepted.contains(patchKey(id, QString::fromStdString(option.Param))))
            return false;
    }

    return codesWithoutKey(customCodes(romFile, cheats), accepted).isEmpty();
}

#endif // NETPLAY
