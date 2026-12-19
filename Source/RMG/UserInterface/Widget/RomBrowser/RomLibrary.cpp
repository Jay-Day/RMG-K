#include "RomLibrary.hpp"

#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QSaveFile>

#include <RMG-Core/Core.hpp>
#include <RMG-Core/Directories.hpp>

using namespace UserInterface::Widget;

namespace
{
QString normalized(const QString& md5)
{
    return md5.trimmed().toUpper();
}

// a recent game's file, whole, so one launched by a relative path matches
QString absolutePath(const QString& path)
{
    return path.isEmpty() ? QString() : QDir::cleanPath(QFileInfo(path).absoluteFilePath());
}

bool samePath(const QString& a, const QString& b)
{
#ifdef _WIN32
    return a.compare(b, Qt::CaseInsensitive) == 0;
#else
    return a == b;
#endif // _WIN32
}
} // namespace

RomLibrary* RomLibrary::Instance(void)
{
    static RomLibrary* instance = new RomLibrary();
    return instance;
}

RomLibrary::RomLibrary(void) : QObject(nullptr)
{
}

bool RomLibrary::IsFavorite(const QString& md5)
{
    this->load();
    return this->favorites.contains(normalized(md5));
}

void RomLibrary::SetFavorite(const QString& md5, bool favorite)
{
    this->load();
    const QString key = normalized(md5);
    if (key.isEmpty() || this->favorites.contains(key) == favorite)
    {
        return;
    }

    if (favorite)
    {
        this->favorites.insert(key);
    }
    else
    {
        this->favorites.remove(key);
    }

    this->save();
    emit this->Changed(key);
}

qint64 RomLibrary::LastPlayed(const QString& md5)
{
    this->load();
    return this->lastPlayed.value(normalized(md5), 0);
}

void RomLibrary::MarkPlayed(const QString& md5)
{
    this->load();
    const QString key = normalized(md5);
    if (key.isEmpty())
    {
        return;
    }

    this->lastPlayed.insert(key, QDateTime::currentSecsSinceEpoch());
    this->save();
    emit this->Changed(key);
}

QString RomLibrary::LastPlayedText(qint64 secondsSinceEpoch)
{
    // never played: nothing, so the dates stand out
    if (secondsSinceEpoch <= 0)
    {
        return QString();
    }

    const QDate date = QDateTime::fromSecsSinceEpoch(secondsSinceEpoch).date();
    const QDate today = QDate::currentDate();
    if (date == today)
    {
        return tr("Today");
    }
    if (date == today.addDays(-1))
    {
        return tr("Yesterday");
    }

    // "Nov 28" this year, "Nov 28, 2025" before it: the month's short name,
    // with the day before it where the locale writes dates that way
    const QLocale locale;
    const QString shortFormat = locale.dateFormat(QLocale::ShortFormat);
    const bool dayFirst = shortFormat.indexOf(QLatin1Char('d')) < shortFormat.indexOf(QLatin1Char('M'));
    QString format = dayFirst ? QStringLiteral("d MMM") : QStringLiteral("MMM d");
    if (date.year() != today.year())
    {
        format += dayFirst ? QStringLiteral(" yyyy") : QStringLiteral(", yyyy");
    }
    return locale.toString(date, format);
}

QString RomLibrary::LastPlayedToolTip(qint64 secondsSinceEpoch)
{
    if (secondsSinceEpoch <= 0)
    {
        return QString();
    }
    return QLocale().toString(QDateTime::fromSecsSinceEpoch(secondsSinceEpoch), QLocale::LongFormat);
}

QList<RomLibrary::RecentRom> RomLibrary::RecentRoms(void)
{
    this->load();
    const qsizetype count = this->recentRoms.size();
    this->recentRoms.removeIf([](const RecentRom& rom)
    {
        return !QFileInfo::exists(rom.file) || (!rom.disk.isEmpty() && !QFileInfo::exists(rom.disk));
    });
    if (this->recentRoms.size() != count)
    {
        this->save();
    }
    return this->recentRoms;
}

void RomLibrary::AddRecentRom(const QString& file, const QString& disk, const QString& goodName)
{
    this->load();
    RecentRom rom;
    rom.file = absolutePath(file);
    rom.disk = absolutePath(disk);
    if (rom.file.isEmpty())
    {
        return;
    }

    // as the ROM browser names it
    rom.name = goodName;
    if (rom.name.isEmpty() || rom.name.endsWith("(unknown rom)") || rom.name.endsWith("(unknown disk)"))
    {
        rom.name = QFileInfo(rom.file).fileName();
    }

    this->recentRoms.removeIf([&rom](const RecentRom& other)
    {
        return samePath(other.file, rom.file) && samePath(other.disk, rom.disk);
    });
    this->recentRoms.prepend(rom);
    while (this->recentRoms.size() > RecentRomLimit)
    {
        this->recentRoms.removeLast();
    }
    this->save();
}

void RomLibrary::ClearRecentRoms(void)
{
    this->load();
    if (this->recentRoms.isEmpty())
    {
        return;
    }
    this->recentRoms.clear();
    this->save();
}

QString RomLibrary::filePath(void) const
{
    QString path = QString::fromStdString(CoreGetUserDataDirectory().string());
    path += CORE_DIR_SEPERATOR_STR;
    path += "RomLibrary.json";
    return path;
}

void RomLibrary::load(void)
{
    if (this->loaded)
    {
        return;
    }
    this->loaded = true;

    QFile file(this->filePath());
    if (!file.open(QIODevice::ReadOnly))
    {
        return;
    }

    const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
    for (const QJsonValue& value : root.value("favorites").toArray())
    {
        const QString md5 = normalized(value.toString());
        if (!md5.isEmpty())
        {
            this->favorites.insert(md5);
        }
    }

    const QJsonObject played = root.value("lastPlayed").toObject();
    for (auto it = played.begin(); it != played.end(); ++it)
    {
        const qint64 seconds = static_cast<qint64>(it.value().toDouble());
        if (seconds > 0)
        {
            this->lastPlayed.insert(normalized(it.key()), seconds);
        }
    }

    for (const QJsonValue& value : root.value("recent").toArray())
    {
        const QJsonObject object = value.toObject();
        RecentRom rom;
        rom.file = object.value("file").toString();
        rom.disk = object.value("disk").toString();
        rom.name = object.value("name").toString();
        if (rom.file.isEmpty() || this->recentRoms.size() >= RecentRomLimit)
        {
            continue;
        }
        if (rom.name.isEmpty())
        {
            rom.name = QFileInfo(rom.file).fileName();
        }
        this->recentRoms.append(rom);
    }
}

void RomLibrary::save(void)
{
    if (CoreUserFilesReadOnly())
    {
        return;
    }

    QJsonArray favoriteList;
    QStringList sortedFavorites(this->favorites.begin(), this->favorites.end());
    sortedFavorites.sort();
    for (const QString& md5 : sortedFavorites)
    {
        favoriteList.append(md5);
    }

    QJsonObject played;
    for (auto it = this->lastPlayed.constBegin(); it != this->lastPlayed.constEnd(); ++it)
    {
        played.insert(it.key(), static_cast<double>(it.value()));
    }

    QJsonArray recentList;
    for (const RecentRom& rom : this->recentRoms)
    {
        QJsonObject object;
        object.insert("file", rom.file);
        if (!rom.disk.isEmpty())
        {
            object.insert("disk", rom.disk);
        }
        object.insert("name", rom.name);
        recentList.append(object);
    }

    QJsonObject root;
    root.insert("version", 1);
    root.insert("favorites", favoriteList);
    root.insert("lastPlayed", played);
    root.insert("recent", recentList);

    const QString path = this->filePath();
    QDir().mkpath(QFileInfo(path).absolutePath());

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly))
    {
        return;
    }
    file.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    file.commit();
}
