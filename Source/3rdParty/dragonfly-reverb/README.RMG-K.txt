The DSP of Dragonfly Reverb's Hall, for RMG-Audio's music reverb.

From: https://github.com/michaelwillis/dragonfly-reverb
Commit: faf0322e8d3d44cdf998e19a037aacba25231dcc

Licence: GPLv3 or later (LICENSE). freeverb/ is GPLv2 or later
(freeverb/COPYING). Both are part of the original.

hall/DSP.*                plugins/dragonfly-hall-reverb/DSP.*
hall/Params.hpp           the knobs' order and defaults, from its
                          DistrhoPluginInfo.h
AbstractDSP.hpp, fv3_config.h, freeverb/
                          common/, only the parts Hall uses
Dragonfly.hpp, CMakeLists.txt, README.RMG-K.txt
                          RMG-K's own

Changes:
- No DISTRHO plugin framework: its includes are gone, d_isNotEqual is !=, and
  the caller turns denormals off instead of ScopedDenormalDisable.
- Hall is in a namespace of its own, with a function at the end to make one.
- Filters go up to 0.45 of the sample rate, not 0.5 (freeverb/revbase.cpp,
  freeverb/earlyref.cpp).
- The pink noise generator, which Hall doesn't use, is gone
  (freeverb/efilter_t.hpp).
- Quicker, with the same output. The caller turns denormals off, so freeverb
  doesn't check every sample for them where that does it (fv3_config.h). The
  late reverb runs its delay lines and filters four at a time
  (freeverb/zrev2.cpp, a friend of the classes in allpass_t.hpp, delay_t.hpp and
  biquad_t.hpp for that). A delay line's process is inline
  (freeverb/delayline.cpp, delayline_t.hpp).
- For that, the input filters sway by no more than their shortest delay line,
  which only makes a difference for the smallest sizes at high sample rates.
