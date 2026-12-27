#include "LobbyPingMemory.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

using namespace UserInterface::Dialog;

namespace
{
// Far more than 500 entries take; anything bigger isn't this file.
constexpr qint64 kMaxFileBytes = 4 * 1024 * 1024;
constexpr int kFileVersion = 1;
} // namespace

LobbyPingMemory::LobbyPingMemory(const QString& filePath, bool readOnly)
    : m_filePath(filePath), m_readOnly(readOnly)
{
}

std::string LobbyPingMemory::keyFor(const QString& username)
{
    return username.trimmed().toCaseFolded().toStdString();
}

void LobbyPingMemory::load()
{
    m_entries.clear();
    m_dirty = false;
    if (m_filePath.isEmpty())
        return;

    QFile file(m_filePath);
    if (!file.open(QIODevice::ReadOnly) || file.size() > kMaxFileBytes)
        return;
    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(file.read(kMaxFileBytes), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject())
        return;

    const QJsonObject players = document.object().value(QStringLiteral("players")).toObject();
    for (auto it = players.constBegin(); it != players.constEnd(); ++it)
    {
        const QJsonObject entry = it.value().toObject();
        const double atMs = entry.value(QStringLiteral("at")).toDouble();
        LobbyPing::RememberedPing ping;
        ping.ms = entry.value(QStringLiteral("ms")).toInt();
        ping.country = entry.value(QStringLiteral("country")).toString().toStdString();
        // Any real time stamp is far below 2^53.
        if (ping.ms <= 0 || ping.ms > 65535 || !(atMs > 0 && atMs < 9.0e15))
            continue;
        ping.atMs = static_cast<std::int64_t>(atMs);
        m_entries.put(keyFor(it.key()), std::move(ping));
    }
    m_entries.prune(QDateTime::currentMSecsSinceEpoch());
}

bool LobbyPingMemory::save()
{
    if (m_readOnly || !m_dirty || m_filePath.isEmpty())
        return true;

    m_entries.prune(QDateTime::currentMSecsSinceEpoch());
    QJsonObject players;
    for (const auto& [key, ping] : m_entries.entries())
    {
        QJsonObject entry;
        entry.insert(QStringLiteral("ms"), ping.ms);
        entry.insert(QStringLiteral("country"), QString::fromStdString(ping.country));
        entry.insert(QStringLiteral("at"), static_cast<double>(ping.atMs));
        players.insert(QString::fromStdString(key), entry);
    }
    QJsonObject root;
    root.insert(QStringLiteral("version"), kFileVersion);
    root.insert(QStringLiteral("players"), players);

    QDir().mkpath(QFileInfo(m_filePath).absolutePath());
    QSaveFile file(m_filePath);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    file.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
    if (!file.commit())
        return false;
    m_dirty = false;
    return true;
}

int LobbyPingMemory::recall(const QString& username, const QString& country, qint64 nowMs) const
{
    return m_entries.recall(keyFor(username), country.toStdString(), nowMs);
}

void LobbyPingMemory::remember(const QString& username, const QString& country, int ms, qint64 nowMs, bool smooth)
{
    const std::string key = keyFor(username);
    if (key.empty() || ms <= 0)
        return;
    m_entries.remember(key, ms, country.toStdString(), nowMs, smooth);
    m_dirty = true;
}
