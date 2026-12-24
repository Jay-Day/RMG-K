/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 3.
 */
#ifdef NETPLAY

#include "CustomContent.hpp"

#include <QByteArray>
#include <QCryptographicHash>
#include <QDateTime>
#include <QFileInfo>
#include <QHash>
#include <QtEndian>

#include <algorithm>

using namespace UserInterface::Dialog;

namespace
{
const QString kMorePrefix = QStringLiteral("gs-more-");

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
    std::erase_if(cheats, [&shipped](const CoreCheat& cheat) {
        const QByteArray bytes = codeBytes(cheat);
        return !bytes.isEmpty() && !shipped.contains(bytes);
    });
}

QString CustomContent::patchKey(const QString& optionId, const QString& param)
{
    return QStringLiteral("patch:%1:%2").arg(optionId, param);
}

bool CustomContent::isCustomOption(const QString& optionId)
{
    return optionId.startsWith(QLatin1String("custom-"));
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

    const QList<Code> codes = customCodes(romFile, cheats);
    qsizetype known = 0;
    while (known < codes.size() && accepted.contains(codes.at(known).Key))
        known++;
    if (known == codes.size())
        return true;
    // The rest may have been accepted together, under one key.
    for (const QString& key : accepted)
    {
        if (!key.startsWith(kMorePrefix))
            continue;
        const qsizetype count = key.mid(kMorePrefix.size()).section(QLatin1Char('-'), 0, 0).toLongLong();
        if (count > 0 && count >= codes.size() - known && count <= codes.size() && moreKey(codes.last(count)) == key)
            return true;
    }
    return false;
}

#endif // NETPLAY
