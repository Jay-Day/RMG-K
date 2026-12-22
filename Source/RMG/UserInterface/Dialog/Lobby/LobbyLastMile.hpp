#ifndef LOBBYLASTMILE_HPP
#define LOBBYLASTMILE_HPP

#include "LobbyPingPrediction.hpp"

#include <QByteArray>
#include <QHash>
#include <QHostAddress>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>

class QTimer;
class QUdpSocket;

namespace UserInterface
{
namespace Dialog
{

// Measures this PC's last mile: STUN binding requests to the anycast
// endpoints the lobby lists, whose nearest node is close to every player, so
// the round trip is mostly the player's own access link (fiber, DSL, Wi-Fi).
// A round when started and then every 10 minutes; a few requests per
// endpoint, each timed against its own transaction id. Lives on the UI
// thread and never blocks it: names resolve with QHostInfo, replies arrive
// through the event loop.
class LobbyLastMile : public QObject
{
    Q_OBJECT

public:
    explicit LobbyLastMile(QObject* parent = nullptr);

    // Starts over with these "host:port" endpoints: anything else is skipped
    // and at most four are used. With none, nothing is probed.
    void start(const QStringList& endpoints);
    // Stops probing and forgets the last mile.
    void stop();

    // This PC's last mile in ms, 0 when unknown.
    int lastMileMs() const;

signals:
    // The last mile changed, after a round.
    void lastMileChanged(int ms);

private:
    struct Endpoint
    {
        QString host;
        quint16 port = 0;
    };
    struct Request
    {
        QHostAddress address;
        quint16 port = 0;
        qint64 sentUs = 0; // monotonic
    };

    void startRound();
    void sendRequest(quint64 round, const QHostAddress& address, quint16 port);
    void finishRound(quint64 round);
    void onReadyRead();

    QList<Endpoint> m_endpoints;
    QUdpSocket* m_socket = nullptr;
    QTimer* m_roundTimer = nullptr;
    // Requests of the round in progress, by transaction id.
    QHash<QByteArray, Request> m_requests;
    // Numbers rounds, so a lookup or send scheduled for an old one does nothing.
    quint64 m_round = 0;
    bool m_roundOpen = false;
    int m_roundBestMs = 0;
    LobbyPing::LastMileTracker m_tracker;
    int m_announcedMs = 0;
};

} // namespace Dialog
} // namespace UserInterface

#endif // LOBBYLASTMILE_HPP
