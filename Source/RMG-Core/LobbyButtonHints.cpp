#include "LobbyButtonHints.hpp"
#include "LobbyIce.hpp"
#include "Plugins.hpp"
#include "RomHeader.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstring>
#include <map>
#include <mutex>
#include <sstream>
#include <system_error>
#include <thread>
#include <utility>

namespace
{
constexpr unsigned int axisX = 1, axisY = 2;
constexpr unsigned int smashStickCapability = 1;
// Set in a hello while its sender ignores the receiver's hints (see Trust).
// Older clients read only the Smash bit, keep sending, and are ignored.
constexpr unsigned int holdHintsCapability = 2;
// A hello also names the seat its sender hints. Older clients send 0 here;
// they only hint with one seat per PC.
constexpr unsigned int helloSeatShift = 8, helloSeatMask = 7;
constexpr unsigned int maxRevisions = 8;
constexpr int maxSeats = 4;

// Each PC judges every sender by how its hints score here: a sender can't be
// trusted to police itself. A hint that changed a prediction helped (only the
// hint was right) or hurt (only the plain prediction was right); real matches
// log about 1 hurt per 100 helped. A sender is muted once 16 or more of the
// last 64 predictions its hints changed hurt, at least twice as many as
// helped. Each mute lasts longer than the one before; the fourth, the match.
constexpr int muteMinHurt = 16;
constexpr std::array<std::chrono::seconds, 3> muteFor{
    std::chrono::seconds(10), std::chrono::seconds(30), std::chrono::seconds(90)};

struct Trust
{
    std::uint64_t helped = 0, hurt = 0; // the last 64 scored frames, newest in bit 0
    bool muted = false;
    unsigned int mutes = 0, ignored = 0;
    std::chrono::steady_clock::time_point mutedSince, mutedUntil;
    std::chrono::steady_clock::duration mutedFor{}; // ended mutes
};

bool isSmashRom()
{
    CoreRomHeader rom{};
    if (!CoreGetCurrentRomHeader(rom)) return false;
    if (rom.GameID == "NALJ")
        return rom.CRC1 == 0x67D20729 && rom.CRC2 == 0xF696774C;
    if (rom.GameID != "NALE") return false;
    rom.Name.erase(rom.Name.find_last_not_of(' ') + 1);
    return rom.Name == "SMASH REMIX" || (rom.CRC1 == 0x916B8B5B && rom.CRC2 == 0x780B85A4);
}

int stickValue(std::uint32_t pad, int shift)
{
    return static_cast<std::int8_t>(pad >> shift);
}

// ftCommonDashCheckInterruptCommon, ftCommonKneeBendGetInputTypeRun/Common,
// and ftPhysicsCheckSetFastFall.
// These are stick ranges. Smash evaluates its tap timers and fighter state.
int dashRange(int x) { return (x >= 56) - (x <= -56); }
constexpr int verticalStickRange(int y)
{
    if (y <= -53) return -1; // Fastfall
    return (y >= 45) + (y >= 53); // Running jump, then normal stick jump
}

struct StickAxis
{
    int previous, reported;
    bool crossed = false, mayRefine = false;

    bool observe(int value, int (*range)(int))
    {
        const bool crossing = range(value) != range(previous);
        // A fast flick can cross the threshold before it reaches its final
        // position. Allow one settled reading after each crossing.
        const bool settled = mayRefine && previous == value && reported != value;
        previous = value;
        if (!crossing && !settled) return false;
        crossed = true;
        mayRefine = crossing;
        return true;
    }
};

struct Hint
{
    unsigned int revision = 0;
    std::uint32_t pad = 0;
    unsigned int axes = 0;
};

// A remote PC. Its hints describe the one seat its hello names. A PC with a
// single seat needs no name.
struct Peer
{
    std::uint64_t userId = 0;
    unsigned int seats = 0; // bit seat - 1 for each seat played there
    int hintSeat = 0;       // 0 while unknown
    bool supportsHints = false, smash = false, dropped = false;
    bool holdsOurHints = false, toldToHold = false;
    std::map<int, Hint> received;
    unsigned int packetsReceived = 0;
    Trust trust;
};

// Score the first prediction for each frame against the real input when it
// arrives. A repair can revisit a frame before confirmation. Keep the first
// choice so a replay cannot retroactively improve the score.
struct Prediction
{
    int frame = -1;
    std::uint32_t previous = 0;
    std::uint32_t predicted = 0;
};
struct Seat
{
    int peer = -1; // index into peers
    bool dropped = false;
    std::array<Prediction, 32> predictions{};
    std::uint32_t latestActual = 0;
    unsigned int helped = 0, hurt = 0, bothWrong = 0;
    unsigned int stickRangeHelped = 0, stickRangeHurt = 0;
};

struct Target
{
    std::uint64_t peer = 0;
    std::size_t index = 0; // into peers
    bool stick = false;
};

struct Destination
{
    std::uint64_t match = 0;
    unsigned int epoch = 0;
    std::array<Target, maxSeats> targets{};
    std::size_t count = 0;
};

struct Session
{
    std::uint64_t match = 0;
    unsigned int epoch = 0;
    int localSeat = 0;
};

Session session;
std::vector<Peer> peers;
std::array<Seat, maxSeats> seats;
ArmInputPadSamples armInputSamples = nullptr;
RaphnetArmHint armPlugin = nullptr;
RaphnetArmPadSamples armPadSamples = nullptr;
bool localSmash = false;
std::chrono::steady_clock::time_point nextHello;

// USB reads must keep their cadence even when ICE is busy. Coalesce unsent
// hints and let a separate sender take any transport locks.
std::mutex outgoingMutex;
// The plugin treats the ticket as opaque. Reserve its low 20 bits for a
// button sample so a single atomic operation can publish to the correct arm.
constexpr std::uint64_t ticketStep = 1ULL << 20;
constexpr std::uint64_t sampleMask = ticketStep - 1;
std::atomic<std::uint64_t> buttonSample{0};
std::uint64_t ticket = 0;
Destination outgoing;
int targetFrame = 0;
// The official sample starts each ticket. Only the adapter callback updates it
// afterwards, under outgoingMutex. Each revision stands on its own after loss.
StickAxis xAxis{}, yAxis{};
bool sampleStick = false;
Hint sampled;
struct PendingHint
{
    Destination dest;
    int frame = 0;
    Hint hint;
};
PendingHint pending;
std::atomic_flag ready{};
std::jthread sender;
// By peer index. Only the sender adds to them; reset joins it first.
std::array<std::atomic<unsigned int>, maxSeats> packetsSent{};

void put(unsigned char* dest, std::uint64_t value, int bytes)
{
    while (bytes > 0) {
        dest[--bytes] = static_cast<unsigned char>(value);
        value >>= 8;
    }
}

std::uint64_t get(const unsigned char* src, int bytes)
{
    std::uint64_t value = 0;
    for (int i = 0; i < bytes; ++i)
        value = (value << 8) | src[i];
    return value;
}

bool send(std::uint64_t match, unsigned int epoch, const Target& target, int frame, const Hint& hint)
{
    std::array<unsigned char, kLobbyStickHintSize> wire{};
    put(wire.data(), match, 8);
    put(wire.data() + 8, epoch, 4);
    put(wire.data() + 12, static_cast<unsigned int>(frame), 4);
    wire[16] = static_cast<unsigned char>(hint.revision);
    put(wire.data() + 17, hint.pad >> 16, 2);
    // Only a peer that negotiated Smash stick hints takes the longer form.
    const bool stick = hint.axes && target.stick;
    if (stick) {
        wire[19] = static_cast<unsigned char>(hint.axes);
        put(wire.data() + 20, hint.pad, 2);
    }
    return LobbyIce::send(target.peer, LobbyIceChannel::ButtonHint,
        reinterpret_cast<const char*>(wire.data()), stick ? wire.size() : kLobbyButtonHintSize);
}

void wakeSender()
{
    ready.test_and_set();
    ready.notify_one();
}

// Under outgoingMutex, drain the previous ticket before retiring its frame
// and destination. The dispatcher also drains here without changing tickets.
void takeButtonsAndArm(std::uint64_t nextTicket)
{
    const auto previous = buttonSample.exchange(nextTicket);
    const auto revision = static_cast<unsigned int>((previous & sampleMask) >> 16);
    if (revision)
        pending = {outgoing, targetFrame, {revision, static_cast<std::uint32_t>(previous & 0xffffu) << 16, 0}};
}

void publish(std::uint64_t sampleTicket, unsigned int buttons, unsigned int revision)
{
    if (!revision || revision > maxRevisions) return;
    const auto value = sampleTicket | (revision << 16) | (buttons & 0xffffu);
    auto previous = buttonSample.load();
    while ((previous & ~sampleMask) == sampleTicket) {
        if (buttonSample.compare_exchange_strong(previous, value)) {
            wakeSender();
            return;
        }
    }
}

void onPadSample(std::uint64_t sampleTicket, std::uint32_t pad)
{
    std::unique_lock lock(outgoingMutex, std::try_to_lock);
    if (!lock || ticket != sampleTicket || !outgoing.count || sampled.revision >= maxRevisions) return;
    const bool buttonsChanged = (sampled.pad >> 16) != (pad >> 16);
    const int x = stickValue(pad, 8), y = stickValue(pad, 0);
    const bool xChanged = sampleStick && xAxis.observe(x, dashRange);
    const bool yChanged = sampleStick && yAxis.observe(y, verticalStickRange);
    if (!buttonsChanged && !xChanged && !yChanged) return;
    // Reserve the last two revisions for digital input on a noisy stick.
    if (!buttonsChanged && sampled.revision >= maxRevisions - 2) return;
    xAxis.reported = x;
    yAxis.reported = y;
    sampled.pad = pad;
    sampled.axes = (xAxis.crossed ? axisX : 0) | (yAxis.crossed ? axisY : 0);
    ++sampled.revision;
    pending = {outgoing, targetFrame, sampled};
    lock.unlock();
    wakeSender();
}

void dispatch(std::stop_token stop)
{
    std::stop_callback stopWake(stop, wakeSender);
    for (;;) {
        ready.wait(false);
        ready.clear();
        if (stop.stop_requested()) return;
        PendingHint hint;
        {
            std::lock_guard lock(outgoingMutex);
            takeButtonsAndArm(ticket);
            hint = std::exchange(pending, {});
        }
        for (std::size_t i = 0; i < hint.dest.count; ++i) {
            const auto& target = hint.dest.targets[i];
            if (send(hint.dest.match, hint.dest.epoch, target, hint.frame, hint.hint))
                packetsSent[target.index].fetch_add(1, std::memory_order_relaxed);
        }
    }
}

void predict(int seatNumber, int frame, int lastReal, unsigned char* input)
{
    auto& seat = seats[static_cast<std::size_t>(seatNumber - 1)];
    if (seat.peer < 0 || seat.dropped) return;
    const auto& peer = peers[static_cast<std::size_t>(seat.peer)];
    if (!peer.supportsHints || peer.hintSeat != seatNumber || peer.trust.muted) return;
    std::uint32_t pad;
    std::memcpy(&pad, input, sizeof(pad));
    // A later button-only hint can follow a dash hint while both official
    // frames are still in flight. Apply each observed axis in frame order.
    for (auto it = peer.received.upper_bound(lastReal); it != peer.received.end() && it->first <= frame; ++it) {
        const auto& hint = it->second;
        const std::uint32_t mask = 0xffff0000u | ((hint.axes & axisX) ? 0xff00u : 0) |
                                  ((hint.axes & axisY) ? 0xffu : 0);
        pad = (pad & ~mask) | (hint.pad & mask);
    }
    std::memcpy(input, &pad, sizeof(pad));
    auto& first = seat.predictions[static_cast<unsigned int>(frame) % seat.predictions.size()];
    if (first.frame != frame)
        first = {frame, seat.latestActual, pad};
}

void confirm(int seatNumber, int frame, const unsigned char* actual)
{
    auto& seat = seats[static_cast<std::size_t>(seatNumber - 1)];
    std::memcpy(&seat.latestActual, actual, sizeof(seat.latestActual));
    const auto& first = seat.predictions[static_cast<unsigned int>(frame) % seat.predictions.size()];
    // After a drop the session fills in idle input, which no hint predicts.
    if (seat.dropped || first.frame != frame || first.previous == first.predicted) return;
    if (localSmash) {
        const auto rangeMatches = [&seat](std::uint32_t pad) {
            return dashRange(stickValue(pad, 8)) == dashRange(stickValue(seat.latestActual, 8)) &&
                   verticalStickRange(stickValue(pad, 0)) == verticalStickRange(stickValue(seat.latestActual, 0));
        };
        const bool previousMatch = rangeMatches(first.previous), predictedMatch = rangeMatches(first.predicted);
        if (predictedMatch && !previousMatch) ++seat.stickRangeHelped;
        if (previousMatch && !predictedMatch) ++seat.stickRangeHurt;
    }
    const bool helped = first.predicted == seat.latestActual;
    const bool hurt = !helped && first.previous == seat.latestActual;
    if (helped) ++seat.helped;
    else if (hurt) ++seat.hurt;
    else ++seat.bothWrong;

    // Only the prediction changes, never the inputs, so PCs may judge differently.
    auto& trust = peers[static_cast<std::size_t>(seat.peer)].trust;
    if (trust.muted) return;
    trust.helped = (trust.helped << 1) | helped;
    trust.hurt = (trust.hurt << 1) | hurt;
    const int hurts = std::popcount(trust.hurt);
    if (hurts < muteMinHurt || hurts < 2 * std::popcount(trust.helped)) return;
    trust.muted = true;
    trust.mutedSince = std::chrono::steady_clock::now();
    trust.mutedUntil = trust.mutes < muteFor.size() ? trust.mutedSince + muteFor[trust.mutes]
                                                    : std::chrono::steady_clock::time_point::max();
    ++trust.mutes;
}

// GekkoNet's callbacks carry no player, so each seat gets its own pair.
template <int SeatNumber>
void predictSeat(int frame, int lastReal, unsigned char* input)
{
    predict(SeatNumber, frame, lastReal, input);
}

template <int SeatNumber>
void confirmSeat(int frame, const unsigned char* actual)
{
    confirm(SeatNumber, frame, actual);
}
}

void LobbyButtonHints::reset(std::uint64_t match, int epoch, int localSeat, const std::vector<RemoteSeat>& remotes)
{
    sender = {}; // request stop, wake the wait, and join before replacing the session
    const bool on = match != 0;
    // A late join starts the match's next session: senders keep their records.
    std::vector<std::pair<std::uint64_t, Trust>> kept;
    if (match && match == session.match) {
        for (const auto& peer : peers) kept.emplace_back(peer.userId, peer.trust);
    }
    session = {match, static_cast<unsigned int>(epoch), localSeat};
    peers.clear();
    seats.fill(Seat{});
    for (const auto& remote : remotes) {
        if (!on || remote.seat < 1 || remote.seat > maxSeats || !remote.peer) continue;
        auto peer = std::find_if(peers.begin(), peers.end(),
            [&remote](const Peer& known) { return known.userId == remote.peer; });
        if (peer == peers.end()) {
            peer = peers.emplace(peers.end());
            peer->userId = remote.peer;
        }
        peer->seats |= 1u << (remote.seat - 1);
        seats[static_cast<std::size_t>(remote.seat - 1)].peer = static_cast<int>(peer - peers.begin());
    }
    for (auto& peer : peers) {
        if (std::has_single_bit(peer.seats))
            peer.hintSeat = std::countr_zero(peer.seats) + 1;
        for (const auto& [userId, trust] : kept) {
            if (userId == peer.userId) peer.trust = trust;
        }
    }
    const bool active = !peers.empty();
    armPlugin = active ? CoreGetRaphnetArmHint() : nullptr;
    armInputSamples = active ? CoreGetInputArmPadSamples() : nullptr;
    localSmash = active && isSmashRom();
    armPadSamples = localSmash ? CoreGetRaphnetArmPadSamples() : nullptr;
    nextHello = {};
    for (auto& sent : packetsSent)
        sent.store(0, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(outgoingMutex);
    ticket += ticketStep;
    buttonSample.store(ticket);
    outgoing = {};
    pending = {};
}

LobbyButtonHints::Predictor LobbyButtonHints::predictor(int seat)
{
    static constexpr std::array<Predictor, maxSeats> bySeat{
        predictSeat<1>, predictSeat<2>, predictSeat<3>, predictSeat<4>};
    return seat >= 1 && seat <= maxSeats ? bySeat[static_cast<std::size_t>(seat - 1)] : nullptr;
}

LobbyButtonHints::Observer LobbyButtonHints::observer(int seat)
{
    static constexpr std::array<Observer, maxSeats> bySeat{
        confirmSeat<1>, confirmSeat<2>, confirmSeat<3>, confirmSeat<4>};
    return seat >= 1 && seat <= maxSeats ? bySeat[static_cast<std::size_t>(seat - 1)] : nullptr;
}

void LobbyButtonHints::drop(int seat)
{
    if (seat < 1 || seat > maxSeats || seats[static_cast<std::size_t>(seat - 1)].peer < 0) return;
    seats[static_cast<std::size_t>(seat - 1)].dropped = true;
    // A PC hears no more hellos or hints once all of its seats are gone.
    auto& peer = peers[static_cast<std::size_t>(seats[static_cast<std::size_t>(seat - 1)].peer)];
    peer.dropped = true;
    for (int other = 0; other < maxSeats; ++other) {
        if (((peer.seats >> other) & 1) && !seats[static_cast<std::size_t>(other)].dropped)
            peer.dropped = false;
    }
}

void LobbyButtonHints::receive(int currentFrame)
{
    if (peers.empty()) return;
    // Keep advertising even if a peer's first hello arrived but ours was lost.
    // Older clients discard this ICE channel and never cause extra USB reads.
    const auto now = std::chrono::steady_clock::now();
    const bool helloDue = now >= nextHello;
    if (helloDue) nextHello = now + std::chrono::seconds(2);
    // Old peers ignore all but the Smash bit of a hello and keep using 19 bytes.
    const unsigned int capabilities = (localSmash ? smashStickCapability : 0) |
        ((static_cast<unsigned int>(session.localSeat) & helloSeatMask) << helloSeatShift);
    for (auto& peer : peers) {
        auto& trust = peer.trust;
        if (trust.muted && now >= trust.mutedUntil) {
            trust.muted = false;
            trust.mutedFor += trust.mutedUntil - trust.mutedSince;
            trust.helped = trust.hurt = 0; // probation starts afresh
        }
        // A sender hears at once when it's muted and when the mute ends.
        if (peer.dropped || (!helloDue && trust.muted == peer.toldToHold)) continue;
        const unsigned int hold = trust.muted ? holdHintsCapability : 0;
        send(session.match, session.epoch, {peer.userId}, 0, {0, (capabilities | hold) << 16, 0});
        peer.toldToHold = trust.muted;
    }
    constexpr int history = 32; // room delay and prediction are each capped at ten
    const int oldest = std::max(1, currentFrame - history);
    for (auto& peer : peers)
        peer.received.erase(peer.received.begin(), peer.received.lower_bound(oldest));
    for (const auto& packet : LobbyIce::take_packets(LobbyIceChannel::ButtonHint)) {
        const bool extended = packet.data.size() == kLobbyStickHintSize;
        const auto peer = std::find_if(peers.begin(), peers.end(),
            [&packet](const Peer& known) { return known.userId == packet.peerUserId; });
        if (peer == peers.end() || peer->dropped || (!extended && packet.data.size() != kLobbyButtonHintSize))
            continue;
        const auto* data = reinterpret_cast<const unsigned char*>(packet.data.data());
        if (get(data, 8) != session.match || get(data + 8, 4) != session.epoch) continue;
        const auto frame = get(data + 12, 4);
        const unsigned int revision = data[16];
        const auto buttons = static_cast<std::uint32_t>(get(data + 17, 2));
        if (!frame && !revision && !extended) {
            peer->smash = (buttons & smashStickCapability) != 0;
            peer->holdsOurHints = (buttons & holdHintsCapability) != 0;
            // A seat this PC doesn't play means the layouts disagree: use none.
            if (const int seat = static_cast<int>((buttons >> helloSeatShift) & helloSeatMask))
                peer->hintSeat = seat <= maxSeats && ((peer->seats >> (seat - 1)) & 1) ? seat : 0;
            if (!sender.joinable() && (armInputSamples || armPlugin || armPadSamples)) {
                try {
                    sender = std::jthread(dispatch);
                } catch (const std::system_error&) {
                    // Receiving still works if a sender thread cannot be started.
                    armPlugin = nullptr;
                    armPadSamples = nullptr;
                    armInputSamples = nullptr;
                }
            }
            peer->supportsHints = true;
            continue;
        }
        if (revision == 0 || revision > maxRevisions || frame < static_cast<unsigned int>(oldest) ||
            frame > static_cast<std::uint64_t>(currentFrame) + history) continue;
        if (extended && (!localSmash || !peer->smash || !data[19] || data[19] > (axisX | axisY)))
            continue;
        if (peer->trust.muted) {
            ++peer->trust.ignored;
            continue;
        }
        auto& hint = peer->received[static_cast<int>(frame)];
        if (revision > hint.revision) {
            const auto stick = extended ? static_cast<std::uint32_t>(get(data + 20, 2)) : 0;
            hint = {revision, (buttons << 16) | stick, extended ? static_cast<unsigned int>(data[19]) : 0};
            ++peer->packetsReceived;
        }
    }
}

void LobbyButtonHints::arm(int currentFrame, int delay, std::uint32_t input, bool liveInput, int control)
{
    Destination dest{session.match, session.epoch};
    bool anyStick = false;
    for (std::size_t i = 0; i < peers.size(); ++i) {
        if (!peers[i].supportsHints || peers[i].dropped || peers[i].holdsOurHints) continue;
        const bool stick = localSmash && peers[i].smash;
        dest.targets[dest.count++] = {peers[i].userId, i, stick};
        anyStick = anyStick || stick;
    }
    const bool useStick = anyStick && (armInputSamples || armPadSamples);
    if ((!armInputSamples && !armPlugin && !useStick) || !dest.count) return;
    std::uint64_t sampleTicket;
    {
        std::lock_guard<std::mutex> lock(outgoingMutex);
        ticket += ticketStep;
        sampleTicket = ticket;
        takeButtonsAndArm(sampleTicket);
        outgoing = dest;
        targetFrame = currentFrame + 1 + delay;
        if (armInputSamples || useStick) {
            sampleStick = useStick;
            const int x = stickValue(input, 8), y = stickValue(input, 0);
            xAxis = {x, x};
            yAxis = {y, y};
            sampled = {0, input, 0};
        }
    }
    if (liveInput && currentFrame > 0) {
        if (armInputSamples) armInputSamples(control, sampleTicket, onPadSample);
        else if (useStick) armPadSamples(sampleTicket, onPadSample);
        else armPlugin(sampleTicket, input >> 16, publish);
    }
}

std::string LobbyButtonHints::summary()
{
    if (!session.match) return {};
    std::ostringstream out;
    out << "button_hints epoch=" << session.epoch << " local_seat=" << session.localSeat
        << " local_smash=" << localSmash << " peers=" << peers.size();
    // Each PC is reported under its first seat.
    for (std::size_t i = 0; i < peers.size(); ++i) {
        const auto& peer = peers[i];
        const std::string key = " peer" + std::to_string(std::countr_zero(peer.seats) + 1) + "_";
        out << key << "supported=" << peer.supportsHints;
        if (!std::has_single_bit(peer.seats)) {
            out << key << "seats=";
            for (int seat = 1, listed = 0; seat <= maxSeats; ++seat) {
                if ((peer.seats >> (seat - 1)) & 1) out << (listed++ ? "," : "") << seat;
            }
        }
        out << key << "hint_seat=" << peer.hintSeat;
        if (peer.dropped) out << key << "dropped=1";
        const Seat none{};
        const auto& seat = peer.hintSeat ? seats[static_cast<std::size_t>(peer.hintSeat - 1)] : none;
        out << key << "smash_stick_negotiated=" << (localSmash && peer.smash)
            << key << "sent=" << packetsSent[i].load(std::memory_order_relaxed)
            << key << "received=" << peer.packetsReceived << key << "helped_frames=" << seat.helped
            << key << "hurt_frames=" << seat.hurt << key << "both_wrong_frames=" << seat.bothWrong
            << key << "stick_range_helped_frames=" << seat.stickRangeHelped
            << key << "stick_range_hurt_frames=" << seat.stickRangeHurt;
        // Trust: of the last 64 scored frames that helped or hurt, the share that helped.
        const auto& trust = peer.trust;
        const int helped = std::popcount(trust.helped), decided = helped + std::popcount(trust.hurt);
        const auto muted = trust.mutedFor + (trust.muted ? std::chrono::steady_clock::now() - trust.mutedSince
                                                         : std::chrono::steady_clock::duration{});
        out << key << "trust_pct=" << (decided ? 100 * helped / decided : 100) << key << "mutes=" << trust.mutes
            << key << "muted_now=" << trust.muted << key << "muted_ms="
            << std::chrono::duration_cast<std::chrono::milliseconds>(muted).count()
            << key << "ignored_while_muted=" << trust.ignored << key << "holds_our_hints=" << peer.holdsOurHints;
    }
    return out.str();
}
