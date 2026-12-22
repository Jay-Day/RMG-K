#ifndef LOBBY_INPUT_ACTIVITY_HPP
#define LOBBY_INPUT_ACTIVITY_HPP

#include <array>
#include <cstdint>
#include <cstdlib>

// Whether someone is playing on this PC, for the lobby closing matches nobody
// plays (see LobbyClient::idleCloseSupported): a change in the state of a
// controller played on this PC, from the values a rollback match samples for
// it each frame. A button going down or up counts, and so does the stick
// moving StickStep or more from where it was when it last counted. A held
// button, a stick resting off center (drift, a controller leaning on
// something, a weight on the stick) and a controller nobody touches never do.
//
// A plain value: rmgk_gekko keeps one on the emulation thread and only reads
// the samples, after they're taken and before anything is done with them.
class LobbyInputActivity
{
  public:
    static constexpr int Controllers = 4;
    // In N64 stick units (-128 to 127) on either axis. RMG-Input's stick has
    // its deadzone (5% by default) at 0 and its full range (83 by default) at
    // the edge, so one unit is about 1.2% of the stick's travel. A stick
    // resting outside the deadzone, or held down by a weight, wanders by a
    // unit or two from one read to the next, and an adapter's real N64 stick
    // by about one; a slow creep counts once per StickStep at most. 8 is
    // about a tenth of the range: four times that wobble, and small next to
    // any deliberate move.
    static constexpr int StickStep = 8;

    // Forget every controller: the next sample of each only sets where it is.
    void reset()
    {
        m_pads = {};
    }

    // One frame's sample of a controller, as the PIF sends it: buttons in the
    // top 16 bits, then the stick's X and Y, signed. True if it counts.
    bool observe(int controller, std::uint32_t pad)
    {
        if (controller < 0 || controller >= Controllers)
            return false;
        Pad& last = m_pads[static_cast<std::size_t>(controller)];
        const auto buttons = static_cast<std::uint16_t>(pad >> 16);
        const int x = static_cast<std::int8_t>(pad >> 8);
        const int y = static_cast<std::int8_t>(pad);
        if (!last.seen)
        {
            last = {true, buttons, x, y};
            return false;
        }
        bool active = false;
        if (buttons != last.buttons)
        {
            last.buttons = buttons;
            active = true;
        }
        if (std::abs(x - last.x) >= StickStep || std::abs(y - last.y) >= StickStep)
        {
            last.x = x;
            last.y = y;
            active = true;
        }
        return active;
    }

  private:
    struct Pad
    {
        bool seen = false;
        std::uint16_t buttons = 0;
        int x = 0;
        int y = 0;
    };
    std::array<Pad, Controllers> m_pads{};
};

#endif // LOBBY_INPUT_ACTIVITY_HPP
