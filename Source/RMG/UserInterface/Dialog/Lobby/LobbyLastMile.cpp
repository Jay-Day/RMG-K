#include "LobbyLastMile.hpp"

#include <QHostInfo>
#include <QNetworkDatagram>
#include <QRandomGenerator>
#include <QTimer>
#include <QUdpSocket>

#include <algorithm>
#include <chrono>

using namespace UserInterface::Dialog;

namespace
{
constexpr int kRoundIntervalMs = 10 * 60'000;
constexpr int kRequestsPerEndpoint = 3;
constexpr int kRequestSpacingMs = 250;
constexpr qint64 kRequestTimeoutUs = 1'000'000;
// A round closes this long after it starts: room for the name lookup, the
// spaced requests and the last one's timeout.
constexpr int kRoundLengthMs = 5'000;

qint64 monotonicUs()
{
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

qint64 monotonicMs()
{
    return monotonicUs() / 1000;
}
} // namespace

LobbyLastMile::LobbyLastMile(QObject* parent) : QObject(parent)
{
    m_socket = new QUdpSocket(this);
    connect(m_socket, &QUdpSocket::readyRead, this, &LobbyLastMile::onReadyRead);

    m_roundTimer = new QTimer(this);
    m_roundTimer->setInterval(kRoundIntervalMs);
    connect(m_roundTimer, &QTimer::timeout, this, &LobbyLastMile::startRound);
}

void LobbyLastMile::start(const QStringList& endpoints)
{
    stop();
    for (const QString& text : endpoints)
    {
        if (m_endpoints.size() >= int(LobbyPing::kMaxLastMileEndpoints))
            break;
        std::string host;
        std::uint16_t port = 0;
        if (!LobbyPing::parseProbeEndpoint(text.toStdString(), host, port))
            continue;
        m_endpoints.append(Endpoint{QString::fromStdString(host), port});
    }
    if (m_endpoints.isEmpty())
        return;
    if (m_socket->state() != QAbstractSocket::BoundState && !m_socket->bind(QHostAddress::AnyIPv4, 0))
    {
        m_endpoints.clear();
        return;
    }
    m_roundTimer->start();
    startRound();
}

void LobbyLastMile::stop()
{
    m_roundTimer->stop();
    m_endpoints.clear();
    m_requests.clear();
    m_roundOpen = false;
    m_roundBestMs = 0;
    ++m_round;
    m_tracker.clear();
    m_announcedMs = 0;
    if (m_socket->state() != QAbstractSocket::UnconnectedState)
        m_socket->close();
}

int LobbyLastMile::lastMileMs() const
{
    return m_tracker.lastMileMs(monotonicMs());
}

void LobbyLastMile::startRound()
{
    if (m_endpoints.isEmpty())
        return;
    const quint64 round = ++m_round;
    m_requests.clear();
    m_roundOpen = true;
    m_roundBestMs = 0;
    for (const Endpoint& endpoint : std::as_const(m_endpoints))
    {
        const quint16 port = endpoint.port;
        QHostInfo::lookupHost(endpoint.host, this, [this, round, port](const QHostInfo& info) {
            if (round != m_round || !m_roundOpen || info.error() != QHostInfo::NoError)
                return;
            // The lobby's own traffic, and so the path being estimated, is IPv4.
            for (const QHostAddress& address : info.addresses())
            {
                if (address.protocol() != QAbstractSocket::IPv4Protocol)
                    continue;
                for (int i = 0; i < kRequestsPerEndpoint; ++i)
                {
                    QTimer::singleShot(i * kRequestSpacingMs, this, [this, round, address, port]() {
                        sendRequest(round, address, port);
                    });
                }
                return;
            }
        });
    }
    QTimer::singleShot(kRoundLengthMs, this, [this, round]() { finishRound(round); });
}

void LobbyLastMile::sendRequest(quint64 round, const QHostAddress& address, quint16 port)
{
    if (round != m_round || !m_roundOpen)
        return;
    LobbyPing::StunTransactionId id{};
    QRandomGenerator* random = QRandomGenerator::global();
    for (std::uint8_t& byte : id)
        byte = std::uint8_t(random->bounded(256));
    const QByteArray key(reinterpret_cast<const char*>(id.data()), int(id.size()));
    if (m_requests.contains(key))
        return;
    const auto packet = LobbyPing::stunBindingRequest(id);
    m_requests.insert(key, Request{address, port, monotonicUs()});
    if (m_socket->writeDatagram(reinterpret_cast<const char*>(packet.data()), qint64(packet.size()),
                                address, port) != qint64(packet.size()))
        m_requests.remove(key);
}

void LobbyLastMile::onReadyRead()
{
    // Bounded: a socket error (an ICMP unreachable on Windows) can read as a
    // pending datagram. Anything left over raises readyRead again.
    for (int read = 0; read < 32 && m_socket->hasPendingDatagrams(); ++read)
    {
        const QNetworkDatagram datagram = m_socket->receiveDatagram();
        const QByteArray data = datagram.data();
        const auto id = LobbyPing::stunBindingSuccessId(reinterpret_cast<const std::uint8_t*>(data.constData()),
                                                        std::size_t(data.size()));
        if (!id || !m_roundOpen)
            continue;
        const QByteArray key(reinterpret_cast<const char*>(id->data()), int(id->size()));
        const auto request = m_requests.constFind(key);
        if (request == m_requests.constEnd() || datagram.senderAddress() != request->address ||
            quint16(datagram.senderPort()) != request->port)
            continue;
        const qint64 elapsedUs = monotonicUs() - request->sentUs;
        m_requests.erase(request);
        if (elapsedUs < 0 || elapsedUs > kRequestTimeoutUs)
            continue;
        const int rttMs = std::max(1, int((elapsedUs + 500) / 1000));
        m_roundBestMs = m_roundBestMs == 0 ? rttMs : std::min(m_roundBestMs, rttMs);
    }
}

void LobbyLastMile::finishRound(quint64 round)
{
    if (round != m_round || !m_roundOpen)
        return;
    m_roundOpen = false;
    m_requests.clear();
    m_tracker.addRound(m_roundBestMs, monotonicMs());
    const int lastMile = lastMileMs();
    if (lastMile != m_announcedMs)
    {
        m_announcedMs = lastMile;
        emit lastMileChanged(lastMile);
    }
}
