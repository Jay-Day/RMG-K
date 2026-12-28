#ifndef LOBBYPINGPREDICTION_HPP
#define LOBBYPINGPREDICTION_HPP

// The lobby's ping prediction for a player this PC has no live measurement
// to, kept free of Qt so it can be tested on its own. In order: a remembered
// measurement as it is, the lobby's learned table, the region table. The two
// tables are adjusted for both PCs' last mile where known, then held within
// what both pings to the lobby allow. Also the pieces it is built from: the buckets the learned table
// is filed under, the remembered measurements, this PC's last mile, and the
// STUN binding request that measures it.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace LobbyPing
{

// A last mile counts for at most this much in a sum: the nearest node of an
// anycast service can still be far away.
inline constexpr int kLastMileCapMs = 80;
// Taken off a region table value for the two last miles it includes; the rest
// is its backbone.
inline constexpr int kTableLastMileAllowanceMs = 30;
// The least backbone kept. A same-region value is 30 ms in all, but a region
// is still hundreds of miles across.
inline constexpr int kMinTableBackboneMs = 10;
// A side whose last mile is unknown, when the other's is known.
inline constexpr int kUnknownLastMileMs = 15;

struct PredictionInputs
{
    // A remembered measurement that is still usable (rememberedUsable), 0 for none.
    int rememberedMs = 0;
    // The learned table's cell for the two buckets, 0 for none, and its
    // backbone (the round trip without both last miles), -1 when unknown.
    int cellMs = 0;
    int cellBackboneMs = -1;
    // The region table's value, 0 when either region is unknown.
    int tableMs = 0;
    // Each side's last mile, 0 when unknown.
    int selfLastMileMs = 0;
    int peerLastMileMs = 0;
    // Each side's smoothed ping to the lobby, 0 when unknown.
    int selfServerMs = 0;
    int peerServerMs = 0;
};

inline int cappedLastMile(int lastMileMs)
{
    return std::clamp(lastMileMs, 0, kLastMileCapMs);
}

// Two pings to the lobby bound the ping between their PCs, give or take:
// between their difference and their sum. The slack covers routes that don't
// add up and numbers that are smoothed app-level round trips. With either
// unknown, or no prediction, it changes nothing.
inline int clampToServerBounds(int predictionMs, int selfServerMs, int peerServerMs)
{
    if (predictionMs <= 0)
        return 0;
    if (selfServerMs <= 0 || peerServerMs <= 0)
        return predictionMs;
    const double difference = std::abs(selfServerMs - peerServerMs);
    const int lower = std::max(0, int(std::lround(0.85 * difference - 5.0)));
    const int upper = int(std::lround(1.15 * double(selfServerMs + peerServerMs) + 10.0));
    return std::clamp(predictionMs, lower, upper);
}

// The prediction in ms, 0 when there is none.
inline int predictPingMs(const PredictionInputs& in)
{
    const bool selfKnown = in.selfLastMileMs > 0;
    const bool peerKnown = in.peerLastMileMs > 0;
    // A real measurement of this very path beats what the lobby's pings suggest.
    if (in.rememberedMs > 0)
        return in.rememberedMs;
    int predicted = 0;
    if (in.cellMs > 0)
    {
        predicted = selfKnown && peerKnown && in.cellBackboneMs >= 0
            ? in.cellBackboneMs + cappedLastMile(in.selfLastMileMs) + cappedLastMile(in.peerLastMileMs)
            : in.cellMs;
    }
    else if (in.tableMs > 0)
    {
        predicted = in.tableMs;
        if (selfKnown || peerKnown)
        {
            predicted = std::max(kMinTableBackboneMs, in.tableMs - kTableLastMileAllowanceMs) +
                        (selfKnown ? cappedLastMile(in.selfLastMileMs) : kUnknownLastMileMs) +
                        (peerKnown ? cappedLastMile(in.peerLastMileMs) : kUnknownLastMileMs);
        }
    }
    return clampToServerBounds(predicted, in.selfServerMs, in.peerServerMs);
}

// The learned table's bucket for a player: their country, split by region
// where the lobby splits a country by time zone (US, CA, MX). Empty when the
// country is unknown. The lobby files its samples under the same buckets.
inline std::string pingBucket(std::string_view country, std::string_view region)
{
    if (country.empty())
        return std::string();
    std::string bucket(country);
    if (!region.empty() && (country == "US" || country == "CA" || country == "MX"))
    {
        bucket.push_back(':');
        bucket.append(region);
    }
    return bucket;
}

// The key a cell is indexed under: the pair of buckets in string order, so
// either way round finds it.
inline std::string pingTableKey(std::string_view a, std::string_view b)
{
    if (b < a)
        std::swap(a, b);
    std::string key;
    key.reserve(a.size() + 1 + b.size());
    key.append(a);
    key.push_back('\n');
    key.append(b);
    return key;
}

// --- Remembered measurements ---

// A real measurement to a player, kept on disk and used as the prediction
// the next time they're seen. It is still shown as an estimate.
inline constexpr std::int64_t kRememberedTtlMs = 30LL * 24 * 60 * 60 * 1000;
inline constexpr std::size_t kRememberedMaxEntries = 500;

struct RememberedPing
{
    int ms = 0;
    std::string country;   // theirs when it was measured
    std::int64_t atMs = 0; // wall clock, ms since the epoch
};

// Usable while they're still in the country it was measured from, for 30 days.
inline bool rememberedUsable(const RememberedPing& entry, std::string_view country, std::int64_t nowMs)
{
    const std::int64_t ageMs = nowMs - entry.atMs;
    return entry.ms > 0 && entry.country == country && ageMs >= 0 && ageMs < kRememberedTtlMs;
}

// Remembered measurements by player, at most kRememberedMaxEntries, the
// oldest dropped first.
class RememberedPings
{
  public:
    // Keeps ms for key. With smooth, a sample following one kept earlier in
    // the same session counts a quarter, so one slow reply doesn't stick.
    void remember(const std::string& key, int ms, const std::string& country, std::int64_t nowMs, bool smooth)
    {
        if (key.empty() || ms <= 0)
            return;
        ms = std::min(ms, 65535);
        const auto existing = m_entries.find(key);
        if (smooth && existing != m_entries.end() && existing->second.ms > 0 && existing->second.country == country)
            ms = (existing->second.ms * 3 + ms + 2) / 4;
        put(key, RememberedPing{ms, country, nowMs});
    }

    // As read back from disk: kept as it is, within the bound.
    void put(const std::string& key, RememberedPing entry)
    {
        if (key.empty() || entry.ms <= 0)
            return;
        m_entries[key] = std::move(entry);
        while (m_entries.size() > kRememberedMaxEntries)
            dropOldest();
    }

    // The remembered ms for key while usable, else 0.
    int recall(const std::string& key, std::string_view country, std::int64_t nowMs) const
    {
        const auto it = m_entries.find(key);
        if (it == m_entries.end() || !rememberedUsable(it->second, country, nowMs))
            return 0;
        return it->second.ms;
    }

    // Drops entries past their 30 days (or stamped in the future).
    void prune(std::int64_t nowMs)
    {
        for (auto it = m_entries.begin(); it != m_entries.end();)
        {
            const std::int64_t ageMs = nowMs - it->second.atMs;
            if (ageMs < 0 || ageMs >= kRememberedTtlMs)
                it = m_entries.erase(it);
            else
                ++it;
        }
    }

    const std::unordered_map<std::string, RememberedPing>& entries() const { return m_entries; }
    std::size_t size() const { return m_entries.size(); }
    void clear() { m_entries.clear(); }

  private:
    void dropOldest()
    {
        auto oldest = m_entries.begin();
        for (auto it = m_entries.begin(); it != m_entries.end(); ++it)
        {
            if (it->second.atMs < oldest->second.atMs)
                oldest = it;
        }
        if (oldest != m_entries.end())
            m_entries.erase(oldest);
    }

    std::unordered_map<std::string, RememberedPing> m_entries;
};

// --- Last mile ---

// This PC's last mile: the lowest round trip to the lobby's anycast STUN
// endpoints over the rounds of the last 30 minutes. With no round in that
// time it is unknown again.
class LastMileTracker
{
  public:
    static constexpr std::int64_t kWindowMs = 30 * 60'000;
    static constexpr std::size_t kMaxRounds = 4;

    // A round's best round trip, 0 when nothing answered.
    void addRound(int bestMs, std::int64_t nowMs)
    {
        if (bestMs <= 0)
            return;
        m_rounds.push_back(Round{std::min(bestMs, 65535), nowMs});
        if (m_rounds.size() > kMaxRounds)
            m_rounds.erase(m_rounds.begin());
    }

    // In ms, 0 when unknown.
    int lastMileMs(std::int64_t nowMs) const
    {
        int best = 0;
        for (const Round& round : m_rounds)
        {
            const std::int64_t ageMs = nowMs - round.atMs;
            if (ageMs < 0 || ageMs > kWindowMs)
                continue;
            best = best == 0 ? round.ms : std::min(best, round.ms);
        }
        return best;
    }

    void clear() { m_rounds.clear(); }

  private:
    struct Round
    {
        int ms = 0;
        std::int64_t atMs = 0;
    };
    std::vector<Round> m_rounds;
};

// --- STUN binding requests (RFC 5389), the last mile's probe ---

inline constexpr std::uint32_t kStunMagicCookie = 0x2112A442;
inline constexpr std::size_t kStunHeaderBytes = 20;
using StunTransactionId = std::array<std::uint8_t, 12>;

// A binding request with no attributes: type 0x0001, length 0, the magic
// cookie and the transaction id.
inline std::array<std::uint8_t, kStunHeaderBytes> stunBindingRequest(const StunTransactionId& id)
{
    std::array<std::uint8_t, kStunHeaderBytes> packet{};
    packet[0] = 0x00;
    packet[1] = 0x01;
    packet[2] = 0x00;
    packet[3] = 0x00;
    packet[4] = std::uint8_t(kStunMagicCookie >> 24);
    packet[5] = std::uint8_t(kStunMagicCookie >> 16);
    packet[6] = std::uint8_t(kStunMagicCookie >> 8);
    packet[7] = std::uint8_t(kStunMagicCookie);
    std::copy(id.begin(), id.end(), packet.begin() + 8);
    return packet;
}

// The transaction id of a binding success response (type 0x0101), or none
// for anything else.
inline std::optional<StunTransactionId> stunBindingSuccessId(const std::uint8_t* data, std::size_t size)
{
    if (data == nullptr || size < kStunHeaderBytes)
        return std::nullopt;
    const unsigned type = (unsigned(data[0]) << 8) | data[1];
    const std::size_t length = (std::size_t(data[2]) << 8) | data[3];
    const std::uint32_t cookie = (std::uint32_t(data[4]) << 24) | (std::uint32_t(data[5]) << 16) |
                                 (std::uint32_t(data[6]) << 8) | std::uint32_t(data[7]);
    if (type != 0x0101 || cookie != kStunMagicCookie || kStunHeaderBytes + length > size)
        return std::nullopt;
    StunTransactionId id{};
    std::copy(data + 8, data + kStunHeaderBytes, id.begin());
    return id;
}

// At most this many of the lobby's endpoints are probed.
inline constexpr std::size_t kMaxLastMileEndpoints = 4;

// A "host:port" endpoint the lobby listed: a host name or IPv4 address (no
// spaces, no brackets) and a port from 1 to 65535. False for anything else.
inline bool parseProbeEndpoint(std::string_view text, std::string& host, std::uint16_t& port)
{
    const std::size_t colon = text.rfind(':');
    if (colon == std::string_view::npos || colon == 0 || colon + 1 >= text.size() || colon > 253)
        return false;
    const std::string_view hostPart = text.substr(0, colon);
    const std::string_view portPart = text.substr(colon + 1);
    for (const char c : hostPart)
    {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                        c == '.' || c == '-';
        if (!ok)
            return false;
    }
    if (hostPart.front() == '.' || hostPart.front() == '-' || portPart.size() > 5)
        return false;
    unsigned value = 0;
    for (const char c : portPart)
    {
        if (c < '0' || c > '9')
            return false;
        value = value * 10 + unsigned(c - '0');
    }
    if (value == 0 || value > 65535)
        return false;
    host = std::string(hostPart);
    port = std::uint16_t(value);
    return true;
}

} // namespace LobbyPing

#endif // LOBBYPINGPREDICTION_HPP
