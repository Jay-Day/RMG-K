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

    // The emulation thread owns the session and predictions. The adapter worker
    // can only publish a provisional sample for its currently armed ticket.
    // Each PC hints its localSeat only; extra players on a PC predict normally.
    void reset(std::uint64_t match, int epoch, int localSeat, const std::vector<RemoteSeat>& remotes);
    // The input predictor and observer for one remote seat (1-4).
    Predictor predictor(int seat);
    Observer observer(int seat);
    // The lobby dropped this remote seat.
    void drop(int seat);
    void receive(int currentFrame);
    void arm(int currentFrame, int delay, std::uint32_t input, bool liveInput, int control);
    // One log line for the session, empty outside a lobby match.
    std::string summary();
}
