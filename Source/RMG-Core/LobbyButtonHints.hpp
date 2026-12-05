#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace LobbyButtonHints
{
    // One remote seat of the session. Seats played on one PC share its peer.
    struct RemoteSeat
    {
        int seat = 0; // 1-indexed N64 controller slot
        std::uint64_t peer = 0;
    };
    using Predictor = void (*)(int frame, int lastReal, unsigned char* input);
    using Observer = void (*)(int frame, const unsigned char* actual);
    using LogLine = void (*)(const std::string& line);

    // The emulation thread owns the session and predictions. The adapter worker
    // can only publish a provisional sample for its currently armed ticket.
    // Each PC hints its localSeat only; extra players on a PC predict normally.
    void reset(std::uint64_t match, int epoch, int localSeat, const std::vector<RemoteSeat>& remotes);
    // The input predictor and observer for one remote seat (1-4). The observer
    // also keeps the seat's stick statistics; a local seat gets it too, with no
    // predictor, for those alone.
    Predictor predictor(int seat);
    Observer observer(int seat);
    // Where a mute and its end are written, one line each. Null: nowhere.
    void set_log(LogLine log);
    // The lobby dropped this remote seat.
    void drop(int seat);
    void receive(int currentFrame);
    void arm(int currentFrame, int delay, std::uint32_t input, bool liveInput, int control);
    // The session's log lines (button_hints, then button_hints_fields per
    // remote seat and stick_stats per seat), none outside a lobby match.
    std::vector<std::string> summary();
}
