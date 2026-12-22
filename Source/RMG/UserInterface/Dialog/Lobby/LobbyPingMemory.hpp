#ifndef LOBBYPINGMEMORY_HPP
#define LOBBYPINGMEMORY_HPP

#include "LobbyPingPrediction.hpp"

#include <QString>

namespace UserInterface
{
namespace Dialog
{

// The last real ping measured to each player, kept in a small JSON file so
// the next session can predict from it (LobbyPing::RememberedPings). Players
// are known by their case-folded username: the lobby's user ids only last a
// session. Holds no addresses.
class LobbyPingMemory
{
public:
    // readOnly keeps everything in memory and never writes the file.
    explicit LobbyPingMemory(const QString& filePath, bool readOnly = false);

    // Reads the file. A missing or unreadable one leaves the memory empty.
    void load();
    // Writes the file if anything changed since the last write. False when
    // writing failed.
    bool save();

    // The remembered ms for this player while it's usable, else 0.
    int recall(const QString& username, const QString& country, qint64 nowMs) const;
    // See LobbyPing::RememberedPings::remember.
    void remember(const QString& username, const QString& country, int ms, qint64 nowMs, bool smooth);

    bool dirty() const { return m_dirty; }
    const LobbyPing::RememberedPings& entries() const { return m_entries; }

private:
    static std::string keyFor(const QString& username);

    QString m_filePath;
    bool m_readOnly = false;
    bool m_dirty = false;
    LobbyPing::RememberedPings m_entries;
};

} // namespace Dialog
} // namespace UserInterface

#endif // LOBBYPINGMEMORY_HPP
