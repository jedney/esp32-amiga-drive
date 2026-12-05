// DriveSynth.h - synthesises a floppy drive's sounds: the disk spinning, the head stepping (a
// clonk per step, a buzz when steps come fast), and a disk going out and in. Everything is made
// from oscillators, filtered noise and resonators: no recordings. Mono, 22,050 Hz, 16-bit.
//
// Time is counted in samples: now() is the next sample render() writes. Sounds are scheduled at
// a sample position, so steps keep their exact spacing whatever the render block size is; a
// position in the past means "now".
//
// The sequencer's rules (DESIGN "Drive sounds"):
//   - an insert never starts less than INSERT_GAP_MS after the last eject sound ended;
//   - a new eject or insert cuts the one playing or waiting with a short fade;
//   - the spin fades in over ~500 ms (held back until an insert's clunk, if one is due) and runs
//     down over ~400 ms;
//   - the output is high-passed at 200 Hz and soft-limited to CEILING (-2 dBFS).
// Plain C++17, no ESP-IDF code; not thread-safe (one task owns it).
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace dsynth {

constexpr uint32_t RATE = 22050;
constexpr float CEILING = 0.7943f;          // -2 dBFS: nothing louder ever comes out
constexpr uint32_t EJECT_MS = 600;          // the eject sound's length
constexpr uint32_t INSERT_MS = 500;         // the insert sound's length
constexpr uint32_t INSERT_GAP_MS = 350;     // at least this much quiet between eject and insert
constexpr uint32_t INSERT_CLUNK_MS = 186;   // the insert's main clunk, from its start
constexpr uint32_t EJECT_HIT_MS = 230;      // the eject's first hard hit, from its start
constexpr uint32_t MIN_STEP_US = 500;       // faster steps are spread out to this

enum class Spin : uint8_t { Off, Idle, Running };  // Idle: ~6 dB quieter than Running

// Linear gains, 0 = silent. master scales everything; the others scale one sound each.
struct Gains {
  float master = 1, spin = 1, step = 1, insert = 1, eject = 1;
};

struct Counts {
  uint32_t clicks = 0;        // head steps played
  uint32_t ejects = 0, inserts = 0;
  uint32_t droppedSteps = 0;  // steps refused: too many seeks waiting
};

constexpr uint64_t msToSamples(uint32_t ms) { return (uint64_t)ms * RATE / 1000; }

class Synth {
 public:
  explicit Synth(uint32_t seed = 0x2545F491u);

  // Everything silent at once (filters cleared), the clock and counts kept.
  void silence();

  uint64_t now() const { return pos_; }
  void setGains(const Gains &g) { gains_ = g; }
  const Gains &gains() const { return gains_; }

  void setSpin(Spin s);
  Spin spin() const { return spin_; }
  float spinLevel() const { return spinLevel_; }  // 0 .. 1, after the ramps

  // One click per cylinder from fromCyl to toCyl, the first at `at`, stepUs apart. A seek that
  // would overlap the previous one starts one step after its last click. False (and counted in
  // droppedSteps) when too many seeks are waiting.
  bool seek(uint64_t at, int fromCyl, int toCyl, uint32_t stepUs);

  // Schedules the eject or insert sound; returns the sample where it will start.
  uint64_t eject(uint64_t at);
  uint64_t insert(uint64_t at);

  void render(int16_t *out, size_t frames);

  // Nothing playing, nothing waiting, the spin off and run down, the resonators quiet.
  bool idle() const;
  const Counts &counts() const { return counts_; }

  // Test hook: called for each step click as it starts (sample position, cylinder).
  void onClick(void (*fn)(void *ctx, uint64_t at, int cyl), void *ctx) {
    clickFn_ = fn;
    clickCtx_ = ctx;
  }

  struct Biquad {
    float b0 = 0, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
    float run(float x) {
      const float y = b0 * x + z1;
      z1 = b1 * x - a1 * y + z2;
      z2 = b2 * x - a2 * y;
      return y;
    }
    void bandpass(float hz, float q);  // 0 dB at the centre
    void highpass(float hz, float q);
  };

 private:
  struct Res {  // two-pole resonator, impulse response peak ~1
    float a1 = 0, a2 = 0, g = 0, y1 = 0, y2 = 0;
    void tune(float hz, float tauMs);
    float run(float x) {
      const float y = g * x + a1 * y1 - a2 * y2;
      y2 = y1;
      y1 = y;
      return y;
    }
  };
  struct Osc {  // quadrature oscillator
    float c = 1, s = 0, cw = 1, sw = 0, amp = 0;
    void tune(float hz, float a);
    void step() {
      const float nc = c * cw - s * sw;
      s = s * cw + c * sw;
      c = nc;
    }
    void renorm();
  };
  struct Voice {  // one row of an eject or insert table: filtered noise with an envelope
    Biquad bp;
    float env = 0, decay = 0, attackInc = 0, level = 0, fade = 1, fadeInc = 0;
    float stopEnv = 0;  // the envelope at which it's below -90 dBFS
    uint32_t attackLeft = 0;
    uint8_t owner = 0;  // 1 eject, 2 insert
    bool on = false;
  };
  struct Seg {  // a seek waiting or playing
    uint64_t start = 0;
    uint32_t stepQ16 = 0;  // samples per step x 65536
    int16_t from = 0, dir = 0;
    uint16_t done = 0, total = 0;
    uint64_t clickAt(uint32_t k) const { return start + (((uint64_t)k * stepQ16) >> 16); }
  };
  struct Shot {  // an eject or insert sound waiting or playing
    bool on = false;
    uint64_t start = 0;
    uint16_t next = 0;  // next table row
  };

  static constexpr int BODY = 5, MECH = 3, VOICES = 24, SEGS = 32, PARTIALS = 6;

  float noise() {
    rng_ ^= rng_ << 13;
    rng_ ^= rng_ >> 17;
    rng_ ^= rng_ << 5;
    return (float)(int32_t)rng_ * (1.0f / 2147483648.0f);
  }
  float clickNoise() {
    clickRng_ ^= clickRng_ << 13;
    clickRng_ ^= clickRng_ >> 17;
    clickRng_ ^= clickRng_ << 5;
    return (float)(int32_t)clickRng_ * (1.0f / 2147483648.0f);
  }
  void startClick(int cyl, uint64_t at);
  void startShot(Shot &s, uint8_t owner, uint64_t at);
  void cutShot(Shot &s, uint8_t owner);
  void runShot(Shot &s, uint8_t owner);
  float spinSample();
  float limit(float x) const;

  uint64_t pos_ = 0;
  Gains gains_;
  Counts counts_;
  uint32_t rng_, clickRng_ = 1, seed_;

  // steps
  Res body_[BODY], mech_[MECH];
  float bodyBase_[BODY] = {}, mechBase_[MECH] = {};
  float bodyEx_[BODY] = {}, mechEx_[MECH] = {};  // this click's excitation weights
  float impulse_ = 0, burstAmp_ = 0, burstDecay_ = 0, lastBurst_ = 0;
  uint32_t burstLeft_ = 0, quiet_ = 0xFFFFFFFFu;
  uint64_t lastClick_ = 0;
  bool anyClick_ = false;
  Seg segs_[SEGS];
  int segHead_ = 0, segCount_ = 0;
  uint64_t lastScheduled_ = 0;  // the last click any waiting seek will play
  bool anyScheduled_ = false;

  // spin
  Spin spin_ = Spin::Off;
  float spinTarget_ = 0, spinLevel_ = 0;
  Osc partials_[PARTIALS], lfo5_, lfo35_;
  Biquad band23_, band59_;
  float band23Gain_ = 0, band59Gain_ = 0;
  uint32_t renormAt_ = 0;

  // eject and insert
  Voice voices_[VOICES];
  Shot eject_, insert_;
  uint64_t lastEjectEnd_ = 0;
  bool anyEject_ = false;

  Biquad hp_;
  void (*clickFn_)(void *, uint64_t, int) = nullptr;
  void *clickCtx_ = nullptr;
};

}  // namespace dsynth
