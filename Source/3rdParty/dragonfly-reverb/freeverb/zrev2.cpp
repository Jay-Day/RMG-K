/**
 *  Simple FDN Reverb based on zita-rev1
 *
 *  Copyright (C) 2003-2010 Fons Adriaensen <fons@linuxaudio.org>
 *  Copyright (C) 2006-2018 Teru Kamogashira
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA 02111-1307, USA.
 */

#include <algorithm>
#include "freeverb/zrev2.hpp"
#include "freeverb/fv3_type_float.h"
#include "freeverb/fv3_ns_start.h"

// Fs = 34.125 kHz
const long FV3_(zrev2)::iAllpassLCo[] = {617, 535, 434, 347, 218, 162, 144, 122, 109, 74,};
const long FV3_(zrev2)::iAllpassRCo[] = {603, 547, 416, 364, 236, 162, 140, 131, 111, 79,};
const long FV3_(zrev2)::allpM_EXCURSION = 32;

FV3_(zrev2)::FV3_(zrev2)()
            throw(std::bad_alloc)
{
  rt60 = 2.0;
  rt60_f_low = 1.3;
  rt60_f_high = 0.3;
  rt60_xo_low = 500;
  rt60_xo_high = 3600;
  idiff1 = 0.78;
  wander_ms = 22;
  spin_fq = 2.4;
  spin_factor = 0.3;

  setFsFactors();
}

void FV3_(zrev2)::mute()
{
  FV3_(zrev)::mute();
  for(long i = 0;i < FV3_ZREV_NUM_DELAYS;i ++){ _lsf0[i].mute(); _hsf0[i].mute(); }
  for(long i = 0;i < FV3_ZREV2_NUM_IALLPASS;i ++){ iAllpassL[i].mute(); iAllpassR[i].mute(); }
  spin1_lfo.mute(); spin1_lpf.mute(); spincombl.mute(); spincombr.mute();
}

// RMG-K: the delay lines and filters four at a time, with the same result as one
// by one. For that all lines of a kind have the same modulation size.
namespace
{
typedef fv3_float_t float4 __attribute__((vector_size(4*sizeof(fv3_float_t))));
typedef int int4 __attribute__((vector_size(4*sizeof(int))));

// where a line is read: so many whole samples later, and a part of one
struct modulation4
{
  int whole;
  fv3_float_t part;
  inline modulation4(fv3_float_t modulation, fv3_float_t size)
  {
    modulation = (modulation + 1.) * size;
    whole = (int)modulation; // >= 0
    part = 1. - (modulation - (fv3_float_t)whole); // >= 0
  }
};

// allpassm or delaym
struct lines4
{
  fv3_float_t *buffer[4];
  int4 size, read, write;
  float4 z, feedback;

  inline void load(int i, fv3_float_t *_buffer, long _size, long _read, long _write, fv3_float_t _z, fv3_float_t _feedback)
  {
    buffer[i] = _buffer; size[i] = _size; read[i] = _read; write[i] = _write; z[i] = _z; feedback[i] = _feedback;
  }
  inline void save(int i, long &_read, long &_write, fv3_float_t &_z) const
  {
    _read = read[i]; _write = write[i]; _z = z[i];
  }

  inline void read4(int4 whole, float4 part)
  {
    int4 a = read - whole; a += size & (a < 0);
    int4 b = a - 1; b += size & (b < 0);
    const float4 za = { buffer[0][a[0]], buffer[1][a[1]], buffer[2][a[2]], buffer[3][a[3]] };
    const float4 zb = { buffer[0][b[0]], buffer[1][b[1]], buffer[2][b[2]], buffer[3][b[3]] };
    z = zb + part * (za - z);
    read += 1; read &= read < size;
  }
  inline void write4(fv3_float_t v0, fv3_float_t v1, fv3_float_t v2, fv3_float_t v3)
  {
    buffer[0][write[0]] = v0; buffer[1][write[1]] = v1; buffer[2][write[2]] = v2; buffer[3][write[3]] = v3;
    write += 1; write &= write < size;
  }

  inline float4 allpass(float4 input, int4 whole, float4 part)
  {
    read4(whole, part);
    const float4 v = input + z * feedback;
    write4(v[0], v[1], v[2], v[3]);
    return z - v * feedback;
  }
  inline void delay(float4 input, int4 whole, float4 part)
  {
    read4(whole, part);
    const float4 v = feedback * input;
    write4(v[0], v[1], v[2], v[3]);
  }
};

// biquad
struct filter4
{
  float4 b0, b1, b2, a1, a2, i1, i2, o1, o2;

  inline void load(int i, fv3_float_t _b0, fv3_float_t _b1, fv3_float_t _b2, fv3_float_t _a1, fv3_float_t _a2,
		   fv3_float_t _i1, fv3_float_t _i2, fv3_float_t _o1, fv3_float_t _o2)
  {
    b0[i] = _b0; b1[i] = _b1; b2[i] = _b2; a1[i] = _a1; a2[i] = _a2; i1[i] = _i1; i2[i] = _i2; o1[i] = _o1; o2[i] = _o2;
  }
  inline void save(int i, fv3_float_t &_i1, fv3_float_t &_i2, fv3_float_t &_o1, fv3_float_t &_o2) const
  {
    _i1 = i1[i]; _i2 = i2[i]; _o1 = o1[i]; _o2 = o2[i];
  }

  inline float4 process(float4 input)
  {
    float4 output = input * b0;
    output += b1 * i1 + b2 * i2;
    output -= a1 * o1 + a2 * o2;
    i2 = i1; i1 = input;
    o2 = o1; o1 = output;
    return output;
  }
};

inline float4 hadamard4(float4 x)
{
  x = float4{ x[0], x[0], x[2], x[2] } + float4{ x[1], -x[1], x[3], -x[3] };
  return float4{ x[0], x[1], x[0], x[1] } + float4{ x[2], x[3], -x[2], -x[3] };
}
}

void FV3_(zrev2)::processreplace(fv3_float_t *inputL, fv3_float_t *inputR, fv3_float_t *outputL, fv3_float_t *outputR, long numsamples)
		 throw(std::bad_alloc)
{
  switch(reverbType)
    {
    case FV3_REVTYPE_ZREV:
      FV3_(zrev)::processreplace(inputL, inputR, outputL, outputR, numsamples);
      return;
    case FV3_REVTYPE_SELF:
    case FV3_REVTYPE_ZREV2:
    default:
      ;
    }

  if(numsamples <= 0) return;
  long count = numsamples;

  fv3_float_t outL, outR;

  lines4 in[FV3_ZREV2_NUM_IALLPASS/2], diff[2], delay[2];
  filter4 lsf[2], hsf[2];
  for(long i = 0;i < FV3_ZREV2_NUM_IALLPASS;i ++)
    {
      in[i/2].load(i%2*2, iAllpassL[i].buffer, iAllpassL[i].bufsize, iAllpassL[i].readidx, iAllpassL[i].writeidx, iAllpassL[i].z_1, iAllpassL[i].feedback_mod);
      in[i/2].load(i%2*2+1, iAllpassR[i].buffer, iAllpassR[i].bufsize, iAllpassR[i].readidx, iAllpassR[i].writeidx, iAllpassR[i].z_1, iAllpassR[i].feedback_mod);
    }
  for(long i = 0;i < FV3_ZREV_NUM_DELAYS;i ++)
    {
      diff[i/4].load(i%4, _diff1[i].buffer, _diff1[i].bufsize, _diff1[i].readidx, _diff1[i].writeidx, _diff1[i].z_1, _diff1[i].feedback_mod);
      delay[i/4].load(i%4, _delay[i].buffer, _delay[i].bufsize, _delay[i].readidx, _delay[i].writeidx, _delay[i].z_1, _delay[i].feedback);
      const FV3_(biquad) &l = _lsf0[i], &h = _hsf0[i];
      lsf[i/4].load(i%4, l.b0, l.b1, l.b2, l.a1, l.a2, l.i1, l.i2, l.o1, l.o2);
      hsf[i/4].load(i%4, h.b0, h.b1, h.b2, h.a1, h.a2, h.i1, h.i2, h.o1, h.o2);
    }
  const fv3_float_t inModulation = iAllpassL[0].modulationsize_f, delayModulation = _delay[0].modulationsize_f;

  while(count-- > 0)
    {
      fv3_float_t lfo1q = lfo1_lpf(lfo1()*lfofactor);
      fv3_float_t lfo2q = lfo2_lpf(lfo2()*lfofactor);
      // if(lfo1q < -1.) lfo1q = -1.; if(lfo1q > 1.) lfo1q = 1.;
      // if(lfo2q < -1.) lfo2q = -1.; if(lfo2q > 1.) lfo2q = 1.;
      fv3_float_t lfo1p = -1 * lfo1q;
      fv3_float_t lfo2p = -1 * lfo2q;
      const modulation4 i1q(lfo1q, inModulation), i1p(lfo1p, inModulation), i2q(lfo2q, inModulation), i2p(lfo2p, inModulation);
      const modulation4 d1q(lfo1q, delayModulation), d1p(lfo1p, delayModulation), d2q(lfo2q, delayModulation), d2p(lfo2p, delayModulation);

      outL = dccutL(*inputL); outR = dccutR(*inputR);

      // input diffusion
      const int4 inWhole = { i1p.whole, i2q.whole, i1q.whole, i2p.whole };
      const float4 inPart = { i1p.part, i2q.part, i1q.part, i2p.part };
      for(long i = 0;i < FV3_ZREV2_NUM_IALLPASS/2;i ++)
        {
          lines4 &l = in[i];
          l.read4(inWhole, inPart);
          fv3_float_t l0 = outL + l.z[0] * l.feedback[0]; outL = l.z[0] - l0 * l.feedback[0];
          fv3_float_t r0 = outR + l.z[1] * l.feedback[1]; outR = l.z[1] - r0 * l.feedback[1];
          fv3_float_t l1 = outL + l.z[2] * l.feedback[2]; outL = l.z[2] - l1 * l.feedback[2];
          fv3_float_t r1 = outR + l.z[3] * l.feedback[3]; outR = l.z[3] - r1 * l.feedback[3];
          l.write4(l0, r0, l1, r1);
        }

      const float4 inL = { outL, outL, -outL, -outL }, inR = { outR, outR, -outR, -outR };
      float4 a = lsf[0].process(hsf[0].process(delay[0].z + inL));
      float4 b = lsf[1].process(hsf[1].process(delay[1].z + inR));
      a = diff[0].allpass(a, int4{ d1q.whole, d1p.whole, d1q.whole, d1p.whole }, float4{ d1q.part, d1p.part, d1q.part, d1p.part });
      b = diff[1].allpass(b, int4{ d2p.whole, d2q.whole, d2p.whole, d2q.whole }, float4{ d2p.part, d2q.part, d2p.part, d2q.part });

      a = hadamard4(a); b = hadamard4(b);
      const float4 x = a + b, y = a - b;

      delay[0].delay(x, int4{ d2q.whole, d1q.whole, d2p.whole, d1p.whole }, float4{ d2q.part, d1q.part, d2p.part, d1p.part });
      delay[1].delay(y, int4{ d1p.whole, d2q.whole, d1p.whole, d2q.whole }, float4{ d1p.part, d2q.part, d1p.part, d2q.part });

      outL = .2*(x[0] - x[1] + x[2] - x[3]);
      outR = .2*(y[0] + y[1] - y[2] - y[3]);

      fv3_float_t spinlfo = spin1_lpf(spin1_lfo()*spin_factor);
      outL = spincombl._process_ff(outL, spinlfo);
      outR = spincombr._process_ff(outR, spinlfo*-1);

      fv3_float_t fpL = delayWL(out1_lpf(out1_hpf(outL)));
      fv3_float_t fpR = delayWR(out2_lpf(out2_hpf(outR)));
      *outputL = fpL*wet1 + fpR*wet2 + delayL(*inputL)*dry;
      *outputR = fpR*wet1 + fpL*wet2 + delayR(*inputR)*dry;
      UNDENORMAL(*outputL); UNDENORMAL(*outputR);
      inputL ++; inputR ++; outputL ++; outputR ++;
    }

  for(long i = 0;i < FV3_ZREV2_NUM_IALLPASS;i ++)
    {
      in[i/2].save(i%2*2, iAllpassL[i].readidx, iAllpassL[i].writeidx, iAllpassL[i].z_1);
      in[i/2].save(i%2*2+1, iAllpassR[i].readidx, iAllpassR[i].writeidx, iAllpassR[i].z_1);
    }
  for(long i = 0;i < FV3_ZREV_NUM_DELAYS;i ++)
    {
      diff[i/4].save(i%4, _diff1[i].readidx, _diff1[i].writeidx, _diff1[i].z_1);
      delay[i/4].save(i%4, _delay[i].readidx, _delay[i].writeidx, _delay[i].z_1);
      lsf[i/4].save(i%4, _lsf0[i].i1, _lsf0[i].i2, _lsf0[i].o1, _lsf0[i].o2);
      hsf[i/4].save(i%4, _hsf0[i].i1, _hsf0[i].i2, _hsf0[i].o1, _hsf0[i].o2);
    }
}

void FV3_(zrev2)::setrt60(fv3_float_t value)
{
  rt60 = value;
  fv3_float_t gain = std::sqrt(1./(fv3_float_t)FV3_ZREV_NUM_DELAYS);
  fv3_float_t back = rt60 * getTotalSampleRate();
  if(rt60 <= 0){ gain = 0; back = 1; }
  for(long i = 0;i < FV3_ZREV_NUM_DELAYS;i ++)
    {
      _delay[i].setfeedback(gain*std::pow((fv3_float_t)10, (fv3_float_t)-3. * (fv3_float_t)(_delay[i].getsize() + _diff1[i].getsize()) / back));
      _lsf0[i].setLSF_RBJ(rt60_xo_low,
			  FV3_(utils)::R2dB(std::pow((fv3_float_t)10, (fv3_float_t)-3. * (fv3_float_t)(_delay[i].getsize() + _diff1[i].getsize())
							  / back / rt60_f_low * (1 - rt60_f_low))),
			  1, getTotalSampleRate());
      _hsf0[i].setHSF_RBJ(rt60_xo_high,
			  FV3_(utils)::R2dB(std::pow((fv3_float_t)10, (fv3_float_t)-3. * (fv3_float_t)(_delay[i].getsize() + _diff1[i].getsize())
							  / back / rt60_f_high * (1 - rt60_f_high))),
			  1, getTotalSampleRate());
    }
}

void FV3_(zrev2)::setrt60_factor_low(fv3_float_t gain)
{
  rt60_f_low = gain;
  setrt60(getrt60());
}

fv3_float_t FV3_(zrev2)::getrt60_factor_low() const
{
  return rt60_f_low;
}

void FV3_(zrev2)::setrt60_factor_high(fv3_float_t gain)
{
  rt60_f_high = gain;
  setrt60(getrt60());
}

fv3_float_t FV3_(zrev2)::getrt60_factor_high() const
{
  return rt60_f_high;
}

void FV3_(zrev2)::setloopdamp(fv3_float_t value)
{
  setxover_high(value);
}

void FV3_(zrev2)::setxover_low(fv3_float_t fc)
{
  rt60_xo_low = limFs2(fc);
  setrt60(getrt60());
}

fv3_float_t FV3_(zrev2)::getxover_low() const
{
  return rt60_xo_low;
}

void FV3_(zrev2)::setxover_high(fv3_float_t fc)
{
  FV3_(zrev)::setloopdamp(fc);
  rt60_xo_high = limFs2(fc);
  setrt60(getrt60());
}

fv3_float_t FV3_(zrev2)::getxover_high() const
{
  return rt60_xo_high;
}

void FV3_(zrev2)::setidiffusion1(fv3_float_t value)
{
  idiff1 = value;
  for(long i = 0;i < FV3_ZREV2_NUM_IALLPASS;i ++)
    {
      iAllpassL[i].setfeedback(-1.*idiff1);
      iAllpassR[i].setfeedback(-1.*idiff1);
    }
}

fv3_float_t FV3_(zrev2)::getidiffusion1() const
{
  return idiff1;
}

void FV3_(zrev2)::setwander(fv3_float_t ms)
{
  if(ms < 0) ms = 0;
  wander_ms = ms;
  spincombl.setsize(p_(wander_ms, getTotalSampleRate()*0.001));
  spincombr.setsize(p_(wander_ms, getTotalSampleRate()*0.001));
}

fv3_float_t FV3_(zrev2)::getwander() const
{
  return wander_ms;
}

void FV3_(zrev2)::setspin(fv3_float_t fq)
{
  spin1_lfo.setFreq((spin_fq = limFs2(fq)), getTotalSampleRate());
  spin1_lpf.setLPF_BW(spin_fq, getTotalSampleRate());
}

fv3_float_t FV3_(zrev2)::getspin() const { return spin_fq; }

void FV3_(zrev2)::setspinfactor(fv3_float_t value){ spin_factor = value; }

fv3_float_t FV3_(zrev2)::getspinfactor(){ return spin_factor; }

void FV3_(zrev2)::setFsFactors()
{
  FV3_(zrev)::setFsFactors();
  fv3_float_t totalFactor = getTotalFactorFs()/(fv3_float_t)FV3_ZREV2_ALLPASS_FS;
  fv3_float_t excurFactor = getTotalSampleRate()/(fv3_float_t)FV3_ZREV2_ALLPASS_FS;

  // RMG-K: no longer than the shortest line, which processreplace relies on
  long excursion = p_(allpM_EXCURSION/3,excurFactor);
  for(long i = 0;i < FV3_ZREV2_NUM_IALLPASS;i ++)
    {
      excursion = std::min(excursion, std::min(p_(iAllpassLCo[i],totalFactor), p_(iAllpassRCo[i],totalFactor)));
    }
  for(long i = 0;i < FV3_ZREV2_NUM_IALLPASS;i ++)
    {
      iAllpassL[i].setsize(p_(iAllpassLCo[i],totalFactor), excursion);
      iAllpassR[i].setsize(p_(iAllpassRCo[i],totalFactor), excursion);
    }

  setrt60(getrt60());
  setxover_low(getxover_low());
  setxover_high(getxover_high());
  setidiffusion1(getidiffusion1());
  setwander(getwander());
  setspin(getspin());
}

#include "freeverb/fv3_ns_end.h"
