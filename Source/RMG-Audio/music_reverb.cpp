/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "music_reverb.hpp"

#include <Dragonfly.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

#if defined(__x86_64__) || defined(__i386__)
#include <xmmintrin.h>
#define HAS_SSE
#endif

namespace
{
//
// Floating point
//

// The emulation thread's floating-point settings are the N64's. These are
// ours while one of these exists, then they are back as they were.
class FloatingPoint
{
  public:
#ifdef HAS_SSE
    FloatingPoint(void)
    {
        const uint16_t control = 0x37f;
        __asm__ volatile("fnstenv %0" : "=m"(this->x87));
        __asm__ volatile("fldcw %0" : : "m"(control));
        this->sse = _mm_getcsr();
        // all exceptions off, round to nearest, denormals are zero
        _mm_setcsr(0x1f80 | 0x8000 | 0x0040);
    }

    ~FloatingPoint(void)
    {
        _mm_setcsr(this->sse);
        __asm__ volatile("fldenv %0" : : "m"(this->x87));
    }

  private:
    struct { uint8_t data[28]; } x87;
    unsigned int sse;
#endif // HAS_SSE
};

//
// Reverb
//

// Dragonfly Hall's knobs
constexpr float KNOBS[DragonflyHall::paramCount] = {
    0.0f,     // dry level: the music has its own
    20.0f,    // early level
    55.0f,    // late level
    20.0f,    // size
    120.0f,   // width
    20.0f,    // predelay
    85.0f,    // diffuse
    100.0f,   // low cut
    400.0f,   // low cross
    1.1f,     // low mult
    10000.0f, // high cut
    5000.0f,  // high cross
    0.9f,     // high mult
    2.0f,     // spin
    15.0f,    // wander
    1.9f,     // decay
    10.0f,    // early send
    0.0f      // modulation
};

constexpr int   BLOCK        = 256;
constexpr float FADE_TIME    = 0.02f;  // seconds
constexpr float SILENT_TIME  = 2.0f;   // seconds
constexpr float SILENT_LEVEL = 0.1f / 32768;
constexpr float MAX_LEVEL    = 16.0f;
constexpr float FOLD_GAIN    = 0.70710678f; // the game's, of either channel
constexpr float LOUDNESS     = 0.35f;  // of what comes out

// set from any thread
std::atomic<bool> l_On{false};

// the emulation thread's
std::unique_ptr<AbstractDSP> l_Reverb; // made when first turned on
unsigned int l_Silent = 0;    // samples since it was last heard or got any music
unsigned int l_Frequency = 32000;
float        l_Mono = 0.0f;   // of what comes out, the gain reached so far

std::vector<int16_t> l_Output;

void make_reverb(void)
{
    l_Reverb.reset(Dragonfly::createHall(l_Frequency));
    for (int i = 0; i < DragonflyHall::paramCount; i++)
    {
        l_Reverb->setParameterValue(i, KNOBS[i]);
    }
    l_Silent = 0;
}

float approach(float value, float target, float step)
{
    return (value < target) ? std::min(value + step, target) : std::max(value - step, target);
}

// What the reverb makes of the music send.
void process_reverb(const float (*send)[BLOCK], float (*wet)[BLOCK], int count, bool silent)
{
    if (silent && l_Silent >= SILENT_TIME * l_Frequency)
    {
        return;
    }

    float        out[2][BLOCK];
    const float* inputs[2]  = { send[0], send[1] };
    float*       outputs[2] = { out[0], out[1] };
    l_Reverb->run(inputs, outputs, count);

    float peak = 0.0f;
    bool  bad  = false;
    for (int channel = 0; channel < 2; channel++)
    {
        for (int k = 0; k < count; k++)
        {
            const float level = std::abs(out[channel][k]);
            bad  = bad || !(level <= MAX_LEVEL);
            peak = std::max(peak, level);
        }
    }
    if (bad)
    {
        make_reverb();
        return;
    }

    for (int channel = 0; channel < 2; channel++)
    {
        for (int k = 0; k < count; k++)
        {
            wet[channel][k] = out[channel][k] * LOUDNESS;
        }
    }
    l_Silent = (silent && peak < SILENT_LEVEL) ? l_Silent + count : 0;
}

bool is_silent(const int16_t* samples, unsigned int count)
{
    return std::all_of(samples, samples + count, [](int16_t sample) { return sample == 0; });
}
} // namespace

void music_reverb_set(bool on)
{
    l_On = on;
}

void music_reverb_reset(void)
{
    l_Reverb.reset();
    l_Mono = 0.0f;
}

void music_reverb_set_frequency(unsigned int frequency)
{
    frequency = std::clamp(frequency, 4000u, 192000u);
    if (l_Frequency != frequency)
    {
        l_Frequency = frequency;
        l_Reverb.reset();
    }
}

// not inlined: none of it may run before the floating-point settings are ours
__attribute__((noinline)) static const void* process(const void* samples, const void* send, unsigned int length, bool mono)
{
    const int16_t* input = static_cast<const int16_t*>(samples);
    const int16_t* sends = static_cast<const int16_t*>(send);
    const unsigned int frames = length / 4;

    const bool silent = sends == nullptr || is_silent(sends, frames * 2);

    // turned off, the one there is takes what is still to come
    if (l_On && l_Reverb == nullptr)
    {
        make_reverb();
    }
    if (l_Reverb == nullptr || (silent && l_Silent >= SILENT_TIME * l_Frequency))
    {
        l_Mono = mono ? 1.0f : 0.0f;
        return samples;
    }

    const float step = 1.0f / (FADE_TIME * l_Frequency);
    l_Output.resize(frames * 2);
    for (unsigned int done = 0; done < frames;)
    {
        const int count = std::min<unsigned int>(BLOCK, frames - done);
        float in[2][BLOCK] = {};
        float wet[2][BLOCK] = {};

        if (!silent)
        {
            for (int k = 0; k < count; k++)
            {
                // the right one is the low half of RDRAM's word
                const float left  = sends[(done + k) * 2 + 1] / 32768.0f;
                const float right = sends[(done + k) * 2] / 32768.0f;
                // one signal for both, as in the game
                const float folded = (left + right) * FOLD_GAIN;
                in[0][k] = left + (folded - left);
                in[1][k] = right + (folded - right);
            }
        }
        process_reverb(in, wet, count, silent);
        for (int k = 0; k < count; k++)
        {
            l_Mono = approach(l_Mono, mono ? 1.0f : 0.0f, step);

            const float middle = (wet[0][k] + wet[1][k]) / 2;
            for (int channel = 0; channel < 2; channel++)
            {
                const unsigned int index = (done + k) * 2 + 1 - channel;
                const float reverb = (wet[channel][k] + (middle - wet[channel][k]) * l_Mono) * 32768.0f;
                const int   sample = input[index] + static_cast<int>(std::lrint(std::clamp(reverb, -65536.0f, 65536.0f)));
                l_Output[index] = static_cast<int16_t>(std::clamp<int>(sample, INT16_MIN, INT16_MAX));
            }
        }
        done += count;
    }
    return l_Output.data();
}

const void* music_reverb_process(const void* samples, const void* send, unsigned int length, bool mono)
{
    if (length % 4 != 0)
    {
        return samples;
    }
    const FloatingPoint floatingPoint;
    return process(samples, send, length, mono);
}
