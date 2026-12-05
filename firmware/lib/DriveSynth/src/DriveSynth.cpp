// DriveSynth.cpp - see DriveSynth.h. The figures come from measurements of real drives (DESIGN
// "Drive sounds"), shifted up where a 36 mm speaker can't play the original.
#include "DriveSynth.h"

#include <math.h>
#include <string.h>

namespace dsynth {

namespace {

constexpr float PI = 3.14159265358979f;

// --- a head step: an impulse plus ~1 ms of noise into two groups of resonators.
// The body: the low "clonk" (measured strongest at 390 Hz, with 90-520 Hz 3-7 dB down; the
// lowest are left out, the speaker can't play them, and 780 / 1150 Hz carry the character up).
struct ResDef {
  float hz, tauMs, weight;
};
constexpr ResDef BODY_DEF[] = {{270, 9, 0.45f}, {390, 10, 1.0f}, {520, 8, 0.7f}, {780, 6, 0.4f}, {1150, 4, 0.22f}};
// The mechanism: broad resonances that shape the buzz of a fast seek into harmonics of the step
// rate around 1-2 kHz (measured: 0.96-2.15 kHz, loudest 1.43 kHz).
constexpr ResDef MECH_DEF[] = {{1000, 0.8f, 0.3f}, {1430, 0.7f, 0.45f}, {2000, 0.6f, 0.25f}};
constexpr float CLICK_AMP = 0.16f;      // impulse height (a single click peaks around 0.5)
constexpr float BURST_LEVEL = 0.4f;     // the noise burst, relative to the impulse
constexpr float BURST_MS = 1.0f, BURST_TAU_MS = 0.4f;
constexpr float FAST_FROM_MS = 15, FAST_TO_MS = 4;  // steps closer than this buzz more
constexpr uint32_t QUIET_SAMPLES = RATE / 6;        // resonators silent after ~170 ms

// --- the spin: tones (measured 240 Hz 0 dB, 479 -8, 304 -11, 808 -20; 479 and 720-960 raised
// for the small speaker) and two noise bands (2.3 and 5.9 kHz), wobbling at 5 Hz and 35 Hz.
struct Partial {
  float hz, amp;
};
constexpr Partial PARTIAL_DEF[] = {{240, 1.0f}, {479, 0.55f}, {304, 0.28f}, {720, 0.3f}, {808, 0.25f}, {960, 0.15f}};
constexpr float BAND23_RMS = 0.35f, BAND59_RMS = 0.18f;  // relative to the 240 Hz tone's amplitude
constexpr float SPIN_RMS = 0.03f;                         // the whole spin at full level (-30 dBFS)
constexpr float IDLE_LEVEL = 0.7071f;                     // squared: -6 dB
constexpr float SPIN_UP_S = 0.5f, SPIN_DOWN_S = 0.4f;
constexpr float WOBBLE = 0.15f;

// --- eject and insert: timed hits of filtered noise (measured, DESIGN "Drive sounds").
struct Row {
  uint16_t ms;
  int8_t db;
  uint8_t attackMs, tauMs;
  uint16_t hz;
  uint8_t q10;  // Q x 10
};
constexpr float SHOT_RMS = 0.16f;  // a 0 dB row's RMS at the top of its envelope

constexpr Row INSERT_ROWS[] = {
    {52, -36, 0, 2, 3000, 10},   // faint ticks
    {86, -27, 0, 2, 2500, 10},
    {108, -22, 2, 6, 1000, 8},   // three scrapes, 0.5-2 kHz
    {108, -26, 2, 6, 1800, 15},
    {142, -19, 2, 7, 1100, 8},
    {142, -23, 2, 7, 1900, 15},
    {156, -16, 2, 8, 1200, 8},
    {156, -21, 2, 8, 700, 12},
    {186, 0, 0, 14, 900, 20},    // the clunk: broadband, ridges at 0.9, 1.6, 1.9, 5.4, 7 kHz
    {186, -3, 0, 12, 1600, 30},
    {186, -4, 0, 12, 1900, 30},
    {186, -6, 0, 6, 5400, 20},
    {186, -9, 0, 5, 7000, 20},
    {186, -3, 0, 22, 420, 60},   // ... and a thump the small speaker can still play
    {186, -9, 0, 25, 270, 60},
    {196, -20, 8, 60, 1000, 7},  // the tail, to ~400 ms
    {230, -28, 20, 90, 600, 10},
};
constexpr Row EJECT_ROWS[] = {
    {20, -27, 10, 90, 3000, 7},  // a faint rustle, 20-150 ms
    {60, -32, 20, 60, 1500, 8},
    {200, -14, 28, 8, 5000, 9},  // the build-up
    {230, 0, 0, 7, 6000, 12},    // the first hard hit: mostly 4-8 kHz ...
    {230, -6, 0, 10, 4500, 20},
    {230, -8, 0, 12, 1000, 15},  // ... with 0.3 and 0.7-1.2 kHz underneath
    {230, -10, 0, 18, 330, 40},
    {250, -10, 0, 6, 6500, 12},  // a lesser one
    {250, -16, 0, 10, 900, 15},
    {276, -3, 0, 7, 5500, 12},   // the second hard hit
    {276, -8, 0, 10, 7500, 20},
    {276, -10, 0, 12, 800, 15},
    {276, -12, 0, 18, 330, 40},
    {340, -25, 0, 3, 4000, 15},  // small ticks
    {380, -28, 0, 3, 3500, 15},
};
constexpr size_t N_INSERT = sizeof INSERT_ROWS / sizeof INSERT_ROWS[0];
constexpr size_t N_EJECT = sizeof EJECT_ROWS / sizeof EJECT_ROWS[0];

uint32_t hash32(uint32_t x) {
  x ^= x >> 16;
  x *= 0x7FEB352Du;
  x ^= x >> 15;
  x *= 0x846CA68Bu;
  x ^= x >> 16;
  return x;
}

float unit(uint32_t h, int i) { return (float)((hash32(h + 0x9E3779B9u * (uint32_t)(i + 1)) >> 8) & 0xFFFF) / 65535.0f; }

// RMS of uniform noise in [-1, 1) through a 0 dB-peak band-pass of centre hz and quality q.
float bandNoiseRms(float hz, float q) { return 0.57735f * sqrtf(PI * (hz / q) / (float)RATE); }

}  // namespace

void Synth::Biquad::bandpass(float hz, float q) {
  const float w = 2 * PI * hz / RATE, al = sinf(w) / (2 * q), a0 = 1 + al;
  b0 = al / a0;
  b1 = 0;
  b2 = -al / a0;
  a1 = -2 * cosf(w) / a0;
  a2 = (1 - al) / a0;
  z1 = z2 = 0;
}

void Synth::Biquad::highpass(float hz, float q) {
  const float w = 2 * PI * hz / RATE, al = sinf(w) / (2 * q), a0 = 1 + al, c = cosf(w);
  b0 = (1 + c) / 2 / a0;
  b1 = -(1 + c) / a0;
  b2 = b0;
  a1 = -2 * c / a0;
  a2 = (1 - al) / a0;
  z1 = z2 = 0;
}

void Synth::Res::tune(float hz, float tauMs) {
  const float w = 2 * PI * hz / RATE, r = expf(-1000.0f / (tauMs * RATE));
  a1 = 2 * r * cosf(w);
  a2 = r * r;
  g = sinf(w);  // impulse response r^n sin((n+1)w): peak ~1
  y1 = y2 = 0;
}

void Synth::Osc::tune(float hz, float a) {
  const float w = 2 * PI * hz / RATE;
  cw = cosf(w);
  sw = sinf(w);
  amp = a;
}

void Synth::Osc::renorm() {
  const float m = 1.0f / sqrtf(c * c + s * s);
  c *= m;
  s *= m;
}

Synth::Synth(uint32_t seed) : rng_(seed ? seed : 1), seed_(seed) {
  for (int i = 0; i < BODY; i++) {
    body_[i].tune(BODY_DEF[i].hz, BODY_DEF[i].tauMs);
    bodyBase_[i] = BODY_DEF[i].weight;
  }
  for (int i = 0; i < MECH; i++) {
    mech_[i].tune(MECH_DEF[i].hz, MECH_DEF[i].tauMs);
    mechBase_[i] = MECH_DEF[i].weight;
  }
  // The spin, scaled to SPIN_RMS: tones a sin, bands normalised to their RMS.
  float power = BAND23_RMS * BAND23_RMS + BAND59_RMS * BAND59_RMS;
  for (const Partial &p : PARTIAL_DEF) power += p.amp * p.amp / 2;
  const float scale = SPIN_RMS / sqrtf(power);
  for (int i = 0; i < PARTIALS; i++) {
    partials_[i].tune(PARTIAL_DEF[i].hz, PARTIAL_DEF[i].amp * scale);
    // Start each at its own phase, so they don't all peak together.
    const float ph = 2 * PI * unit(seed_, 40 + i);
    partials_[i].c = cosf(ph);
    partials_[i].s = sinf(ph);
  }
  band23_.bandpass(2300, 2.0f);
  band59_.bandpass(5900, 2.0f);
  band23Gain_ = BAND23_RMS * scale / bandNoiseRms(2300, 2.0f);
  band59Gain_ = BAND59_RMS * scale / bandNoiseRms(5900, 2.0f);
  lfo5_.tune(5, 1);
  lfo35_.tune(35, 1);
  hp_.highpass(200, 0.7071f);
}

void Synth::silence() {
  for (Res &r : body_) r.y1 = r.y2 = 0;
  for (Res &r : mech_) r.y1 = r.y2 = 0;
  impulse_ = burstAmp_ = 0;
  burstLeft_ = 0;
  quiet_ = 0xFFFFFFFFu;
  segCount_ = 0;
  anyScheduled_ = false;
  for (Voice &v : voices_) v.on = false;
  eject_.on = insert_.on = false;
  spin_ = Spin::Off;
  spinTarget_ = spinLevel_ = 0;
  band23_.z1 = band23_.z2 = band59_.z1 = band59_.z2 = 0;
  hp_.z1 = hp_.z2 = 0;
}

void Synth::setSpin(Spin s) {
  spin_ = s;
  spinTarget_ = s == Spin::Running ? 1.0f : s == Spin::Idle ? IDLE_LEVEL : 0.0f;
}

bool Synth::seek(uint64_t at, int fromCyl, int toCyl, uint32_t stepUs) {
  const int steps = toCyl > fromCyl ? toCyl - fromCyl : fromCyl - toCyl;
  if (!steps) return true;
  if (segCount_ == SEGS || steps > 0xFFFF) {
    counts_.droppedSteps += (uint32_t)steps;
    return false;
  }
  if (stepUs < MIN_STEP_US) stepUs = MIN_STEP_US;
  Seg s;
  s.stepQ16 = (uint32_t)(((uint64_t)stepUs * RATE * 65536u) / 1000000u);
  s.start = at > pos_ ? at : pos_;
  const uint64_t step = s.stepQ16 >> 16;
  if (anyScheduled_ && s.start < lastScheduled_ + step) s.start = lastScheduled_ + step;
  s.from = (int16_t)fromCyl;
  s.dir = toCyl > fromCyl ? 1 : -1;
  s.total = (uint16_t)steps;
  segs_[(segHead_ + segCount_) % SEGS] = s;
  segCount_++;
  lastScheduled_ = s.clickAt(s.total - 1);
  anyScheduled_ = true;
  return true;
}

void Synth::startClick(int cyl, uint64_t at) {
  float fast = 0;
  if (anyClick_) {
    const float dtMs = (float)(at - lastClick_) * 1000.0f / RATE;
    fast = (FAST_FROM_MS - dtMs) / (FAST_FROM_MS - FAST_TO_MS);
    fast = fast < 0 ? 0 : fast > 1 ? 1 : fast;
  }
  // Each cylinder's click differs a little, the same way every time.
  const uint32_t h = hash32((uint32_t)cyl * 2654435761u ^ seed_);
  for (int i = 0; i < BODY; i++) bodyEx_[i] = bodyBase_[i] * (0.8f + 0.4f * unit(h, i)) * (1 - 0.5f * fast);
  for (int i = 0; i < MECH; i++) mechEx_[i] = mechBase_[i] * (0.8f + 0.4f * unit(h, 10 + i)) * (1 + 2 * fast);
  impulse_ = CLICK_AMP * (0.85f + 0.3f * unit(h, 20));
  burstAmp_ = CLICK_AMP * BURST_LEVEL * (0.7f + 0.6f * unit(h, 21));
  burstLeft_ = (uint32_t)(BURST_MS * RATE / 1000);
  burstDecay_ = expf(-1000.0f / (BURST_TAU_MS * RATE));
  clickRng_ = h | 1;
  lastBurst_ = 0;
  quiet_ = 0;
  lastClick_ = at;
  anyClick_ = true;
  counts_.clicks++;
  if (clickFn_) clickFn_(clickCtx_, at, cyl);
}

void Synth::startShot(Shot &s, uint8_t owner, uint64_t at) {
  s.on = true;
  s.start = at;
  s.next = 0;
  (void)owner;
}

void Synth::cutShot(Shot &s, uint8_t owner) {
  s.on = false;
  const float inc = 1000.0f / (5.0f * RATE);  // a 5 ms fade
  for (Voice &v : voices_)
    if (v.on && v.owner == owner && v.fadeInc == 0) v.fadeInc = inc;
}

uint64_t Synth::eject(uint64_t at) {
  if (at < pos_) at = pos_;
  cutShot(insert_, 2);  // a disk on its way in is out again: the latest state wins
  if (eject_.on) cutShot(eject_, 1);
  for (Voice &v : voices_)  // an eject cut short a moment ago fades; a new one starts clean
    if (v.on && v.owner == 1 && v.fadeInc == 0) v.fadeInc = 1000.0f / (5.0f * RATE);
  startShot(eject_, 1, at);
  lastEjectEnd_ = at + msToSamples(EJECT_MS);
  anyEject_ = true;
  counts_.ejects++;
  return at;
}

uint64_t Synth::insert(uint64_t at) {
  if (at < pos_) at = pos_;
  if (anyEject_ && at < lastEjectEnd_ + msToSamples(INSERT_GAP_MS)) at = lastEjectEnd_ + msToSamples(INSERT_GAP_MS);
  if (insert_.on) cutShot(insert_, 2);
  for (Voice &v : voices_)
    if (v.on && v.owner == 2 && v.fadeInc == 0) v.fadeInc = 1000.0f / (5.0f * RATE);
  startShot(insert_, 2, at);
  counts_.inserts++;
  return at;
}

void Synth::runShot(Shot &s, uint8_t owner) {
  if (!s.on || pos_ < s.start) return;
  const Row *rows = owner == 1 ? EJECT_ROWS : INSERT_ROWS;
  const size_t n = owner == 1 ? N_EJECT : N_INSERT;
  while (s.next < n && s.start + msToSamples(rows[s.next].ms) <= pos_) {
    const Row &r = rows[s.next++];
    // A free voice, or else the quietest one.
    Voice *v = nullptr;
    for (Voice &x : voices_)
      if (!x.on) {
        v = &x;
        break;
      }
    if (!v) {
      v = &voices_[0];
      for (Voice &x : voices_)
        if (x.env * x.level < v->env * v->level) v = &x;
    }
    const float q = r.q10 / 10.0f;
    v->bp.bandpass(r.hz, q);
    const float rowRms = SHOT_RMS * powf(10.0f, r.db / 20.0f);
    v->level = rowRms / bandNoiseRms(r.hz, q);
    v->stopEnv = 3e-5f / rowRms;
    v->decay = expf(-1000.0f / ((float)r.tauMs * RATE));
    v->attackLeft = (uint32_t)msToSamples(r.attackMs);
    v->attackInc = v->attackLeft ? 1.0f / (float)v->attackLeft : 0;
    v->env = v->attackLeft ? 0 : 1;
    v->fade = 1;
    v->fadeInc = 0;
    v->owner = owner;
    v->on = true;
  }
  const uint32_t len = owner == 1 ? EJECT_MS : INSERT_MS;
  if (s.next >= n && pos_ >= s.start + msToSamples(len)) s.on = false;
}

float Synth::spinSample() {
  // Ramps: up 0 -> 1 in SPIN_UP_S, down in SPIN_DOWN_S. A start waits for an insert's clunk.
  float target = spinTarget_;
  if (target > 0 && spinLevel_ == 0 && insert_.on && pos_ < insert_.start + msToSamples(INSERT_CLUNK_MS))
    target = 0;
  if (spinLevel_ < target) {
    spinLevel_ += 1.0f / (SPIN_UP_S * RATE);
    if (spinLevel_ > target) spinLevel_ = target;
  } else if (spinLevel_ > target) {
    spinLevel_ -= 1.0f / (SPIN_DOWN_S * RATE);
    if (spinLevel_ < target) spinLevel_ = target;
  }
  if (spinLevel_ <= 0) return 0;
  float x = 0;
  for (Osc &o : partials_) {
    o.step();
    x += o.amp * o.s;
  }
  x += band23Gain_ * band23_.run(noise()) + band59Gain_ * band59_.run(noise());
  lfo5_.step();
  lfo35_.step();
  if (++renormAt_ >= 1024) {
    renormAt_ = 0;
    for (Osc &o : partials_) o.renorm();
    lfo5_.renorm();
    lfo35_.renorm();
  }
  const float wobble = 1 + WOBBLE * (0.65f * lfo5_.s + 0.35f * lfo35_.s);
  return x * wobble * spinLevel_ * spinLevel_;
}

float Synth::limit(float x) const {
  constexpr float K = CEILING * 0.5f;  // linear below half the ceiling
  const float a = fabsf(x);
  if (a <= K) return x;
  const float y = K + (CEILING - K) * tanhf((a - K) / (CEILING - K));
  return x < 0 ? -y : y;
}

void Synth::render(int16_t *out, size_t frames) {
  for (size_t i = 0; i < frames; i++) {
    // Steps due now.
    while (segCount_) {
      Seg &s = segs_[segHead_];
      if (s.clickAt(s.done) > pos_) break;
      startClick(s.from + s.dir * (int)(s.done + 1), pos_);
      if (++s.done == s.total) {
        segHead_ = (segHead_ + 1) % SEGS;
        segCount_--;
      }
    }
    float step = 0;
    if (quiet_ < QUIET_SAMPLES) {
      float e = impulse_;
      impulse_ = 0;
      if (burstLeft_) {
        // Differenced noise: a click of the mechanism, without shifting the body's clonk.
        const float n = clickNoise();
        e += burstAmp_ * (n - lastBurst_);
        lastBurst_ = n;
        burstAmp_ *= burstDecay_;
        burstLeft_--;
      }
      for (int k = 0; k < BODY; k++) step += body_[k].run(e * bodyEx_[k]);
      for (int k = 0; k < MECH; k++) step += mech_[k].run(e * mechEx_[k]);
      if (++quiet_ == QUIET_SAMPLES) {
        for (Res &r : body_) r.y1 = r.y2 = 0;
        for (Res &r : mech_) r.y1 = r.y2 = 0;
      }
    }

    runShot(eject_, 1);
    runShot(insert_, 2);
    float shots = 0;
    for (Voice &v : voices_) {
      if (!v.on) continue;
      if (v.attackLeft) {
        v.env += v.attackInc;
        v.attackLeft--;
      } else {
        v.env *= v.decay;
      }
      float x = v.bp.run(noise() * v.level * v.env * v.fade);
      shots += x * (v.owner == 1 ? gains_.eject : gains_.insert);
      if (v.fadeInc != 0) {
        v.fade -= v.fadeInc;
        if (v.fade <= 0) v.on = false;
      }
      if (!v.attackLeft && v.env < v.stopEnv) v.on = false;
    }

    const float spin = spinSample();
    float x = gains_.master * (gains_.step * step + gains_.spin * spin + shots);
    x = limit(hp_.run(x));
    out[i] = (int16_t)lrintf(x * 32767.0f);
    pos_++;
  }
}

bool Synth::idle() const {
  if (segCount_ || eject_.on || insert_.on || spinLevel_ > 0 || spinTarget_ > 0 || quiet_ < QUIET_SAMPLES) return false;
  for (const Voice &v : voices_)
    if (v.on) return false;
  return true;
}

}  // namespace dsynth
