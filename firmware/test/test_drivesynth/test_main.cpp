// Host unit tests for lib/DriveSynth: the drive's synthesised sounds.
// Run:  pio test -e native -f test_drivesynth
// With the environment variable SOUND_WAV_DIR set to a folder, it also writes WAV files there to
// listen to: step, seek_1_10_40_80, load, spin_idle_running, eject_insert.
#include <unity.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <string>
#include <vector>

#include "DriveSynth.h"

using namespace dsynth;
using Pcm = std::vector<int16_t>;

void setUp() {}
void tearDown() {}

namespace {

size_t ms(double m) { return (size_t)(m * RATE / 1000.0); }

// Renders `n` samples in uneven blocks, as the firmware's buffers would.
void render(Synth &s, Pcm &out, size_t n) {
  static const size_t blocks[] = {128, 37, 128, 1, 200};
  size_t done = 0, b = 0;
  while (done < n) {
    size_t k = blocks[b++ % 5];
    if (k > n - done) k = n - done;
    const size_t at = out.size();
    out.resize(at + k);
    s.render(out.data() + at, k);
    done += k;
  }
}

double rms(const Pcm &p, size_t from, size_t to) {
  if (to > p.size()) to = p.size();
  double e = 0;
  for (size_t i = from; i < to; i++) e += (double)p[i] * p[i];
  return to > from ? sqrt(e / (to - from)) / 32768.0 : 0;
}

int peakAbs(const Pcm &p, size_t from, size_t to, size_t *where = nullptr) {
  if (to > p.size()) to = p.size();
  int m = 0;
  for (size_t i = from; i < to; i++)
    if (abs(p[i]) > m) {
      m = abs(p[i]);
      if (where) *where = i;
    }
  return m;
}

// Fraction of the energy in [from, to) below `hz` (a plain DFT).
double fractionBelow(const Pcm &p, size_t from, size_t to, double hz) {
  const size_t n = to - from;
  double lo = 0, all = 0;
  for (size_t k = 1; k < n / 2; k++) {
    double re = 0, im = 0;
    const double w = 2 * M_PI * k / n;
    for (size_t i = 0; i < n; i++) {
      re += p[from + i] * cos(w * i);
      im -= p[from + i] * sin(w * i);
    }
    const double e = re * re + im * im, f = (double)k * RATE / n;
    all += e;
    if (f < hz) lo += e;
  }
  return all > 0 ? lo / all : 0;
}

// Normalised autocorrelation at `lag` over [from, to).
double autocorr(const Pcm &p, size_t from, size_t to, size_t lag) {
  double num = 0, den = 0;
  for (size_t i = from; i + lag < to; i++) {
    num += (double)p[i] * p[i + lag];
    den += (double)p[i] * p[i];
  }
  return den > 0 ? num / den : 0;
}

struct Clicks {
  std::vector<uint64_t> at;
  std::vector<int> cyl;
  static void fn(void *c, uint64_t at, int cyl) {
    static_cast<Clicks *>(c)->at.push_back(at);
    static_cast<Clicks *>(c)->cyl.push_back(cyl);
  }
};

void writeWav(const char *name, const Pcm &p) {
  const char *dir = getenv("SOUND_WAV_DIR");
  if (!dir || !*dir) return;
  const std::string path = std::string(dir) + "/" + name + ".wav";
  FILE *f = fopen(path.c_str(), "wb");
  if (!f) return;
  const uint32_t data = (uint32_t)(p.size() * 2), riff = 36 + data, fmt = 16, rate = RATE, byteRate = RATE * 2;
  const uint16_t pcm = 1, ch = 1, align = 2, bits = 16;
  fwrite("RIFF", 1, 4, f);
  fwrite(&riff, 4, 1, f);
  fwrite("WAVEfmt ", 1, 8, f);
  fwrite(&fmt, 4, 1, f);
  fwrite(&pcm, 2, 1, f);
  fwrite(&ch, 2, 1, f);
  fwrite(&rate, 4, 1, f);
  fwrite(&byteRate, 4, 1, f);
  fwrite(&align, 2, 1, f);
  fwrite(&bits, 2, 1, f);
  fwrite("data", 1, 4, f);
  fwrite(&data, 4, 1, f);
  fwrite(p.data(), 2, p.size(), f);
  fclose(f);
}

}  // namespace

// ------------------------------------------------------------------------------------- steps

void test_steps_count_and_spacing() {
  for (uint32_t us : {3000u, 10000u}) {
    for (int n : {1, 5, 40}) {
      Synth s;
      Clicks c;
      s.onClick(Clicks::fn, &c);
      const uint64_t at = 1000;
      TEST_ASSERT_TRUE(s.seek(at, 10, 10 + n, us));
      Pcm p;
      render(s, p, ms(us / 1000.0 * n + 100));
      TEST_ASSERT_EQUAL_INT(n, (int)c.at.size());
      TEST_ASSERT_EQUAL_UINT32((uint32_t)n, s.counts().clicks);
      for (int k = 0; k < n; k++) {
        const double want = at + (double)k * us * RATE / 1e6;
        TEST_ASSERT_TRUE(fabs((double)c.at[k] - want) <= 1.0);
        TEST_ASSERT_EQUAL_INT(11 + k, c.cyl[k]);
      }
    }
  }
  // Outwards, and a seek that would overlap the one before keeps the spacing.
  Synth s;
  Clicks c;
  s.onClick(Clicks::fn, &c);
  s.seek(0, 5, 2, 3000);
  s.seek(ms(1), 2, 0, 3000);  // claims to start before the first ended
  Pcm p;
  render(s, p, ms(100));
  TEST_ASSERT_EQUAL_INT(5, (int)c.at.size());
  const int want[] = {4, 3, 2, 1, 0};
  for (int k = 0; k < 5; k++) {
    TEST_ASSERT_EQUAL_INT(want[k], c.cyl[k]);
    if (k) TEST_ASSERT_TRUE(c.at[k] - c.at[k - 1] >= 66);
  }
  // No steps, no clicks.
  TEST_ASSERT_TRUE(s.seek(s.now(), 7, 7, 3000));
  render(s, p, ms(20));
  TEST_ASSERT_EQUAL_UINT32(5, s.counts().clicks);
}

void test_single_click_shape() {
  Synth s;
  s.seek(0, 20, 21, 3000);
  Pcm p;
  render(s, p, ms(120));
  const int peak = peakAbs(p, 0, p.size());
  const double below = fractionBelow(p, 0, ms(46), 1000);
  const double head = rms(p, 0, ms(10)), tail = rms(p, ms(50), ms(70));
  char m[160];
  snprintf(m, sizeof m, "click: peak %.3f, %.0f%% below 1 kHz, rms 0-10 ms %.4f, 50-70 ms %.5f (%.1f dB)",
           peak / 32768.0, below * 100, head, tail, 20 * log10(tail / head));
  TEST_MESSAGE(m);
  TEST_ASSERT_TRUE(peak > 0.25 * 32768 && peak < 0.7 * 32768);
  TEST_ASSERT_TRUE(below > 0.5);
  TEST_ASSERT_TRUE(tail < head * 0.03);  // died away: more than 30 dB down by 50 ms
}

void test_fast_seek_buzzes_at_the_step_rate() {
  Synth s;
  s.seek(0, 0, 40, 3000);
  Pcm p;
  render(s, p, ms(160));
  const size_t from = ms(20), to = ms(110);
  const double at = autocorr(p, from, to, 66), half = autocorr(p, from, to, 33);
  char m[120];
  snprintf(m, sizeof m, "40 steps at 3 ms: autocorrelation %.2f at 3 ms, %.2f at 1.5 ms; rms %.4f", at, half,
           rms(p, from, to));
  TEST_MESSAGE(m);
  TEST_ASSERT_TRUE(at > 0.5);
  TEST_ASSERT_TRUE(at > half + 0.3);
}

void test_clicks_vary_by_cylinder_repeatably() {
  auto one = [](int cyl) {
    Synth s;
    s.seek(0, cyl - 1, cyl, 3000);
    Pcm p;
    render(s, p, ms(40));
    return p;
  };
  const Pcm a = one(30), b = one(30), c = one(31);
  TEST_ASSERT_TRUE(a == b);
  TEST_ASSERT_FALSE(a == c);
  const double ra = rms(a, 0, a.size()), rc = rms(c, 0, c.size());
  char m[80];
  snprintf(m, sizeof m, "cylinder 31's click against 30's: rms x %.2f", rc / ra);
  TEST_MESSAGE(m);
  TEST_ASSERT_TRUE(rc / ra > 0.6 && rc / ra < 1.6);  // a little, not a lot
}

// -------------------------------------------------------------------------------------- spin

void test_spin_levels_and_ramps() {
  Synth s;
  Pcm p;
  render(s, p, ms(300));
  for (int16_t x : p) TEST_ASSERT_EQUAL_INT16(0, x);  // off: exact silence
  TEST_ASSERT_TRUE(s.idle());

  s.setSpin(Spin::Running);
  const size_t rampFrom = p.size();
  render(s, p, ms(1500));
  const double running = rms(p, p.size() - ms(800), p.size());
  s.setSpin(Spin::Idle);
  render(s, p, ms(1200));
  const double idle = rms(p, p.size() - ms(800), p.size());
  s.setSpin(Spin::Off);
  const size_t downFrom = p.size();
  render(s, p, ms(600));
  char m[120];
  snprintf(m, sizeof m, "spin rms: running %.4f (%.1f dBFS), idle %.4f (%.1f dB less)", running,
           20 * log10(running), idle, 20 * log10(running / idle));
  TEST_MESSAGE(m);
  TEST_ASSERT_TRUE(idle < running * 0.6 && idle > running * 0.35);  // about 6 dB quieter
  TEST_ASSERT_TRUE(running < 0.05);                                 // quiet
  // Ramps: fading in, the level climbs over ~500 ms; no jump between samples bigger than the
  // steady sound's own.
  TEST_ASSERT_TRUE(rms(p, rampFrom, rampFrom + ms(100)) < running * 0.25);
  int steadyJump = 0, rampJump = 0;
  for (size_t i = rampFrom + ms(1000); i < rampFrom + ms(1500); i++) steadyJump = std::max(steadyJump, abs(p[i] - p[i - 1]));
  for (size_t i = rampFrom + 1; i < rampFrom + ms(600); i++) rampJump = std::max(rampJump, abs(p[i] - p[i - 1]));
  TEST_ASSERT_TRUE(rampJump <= steadyJump * 3 / 2 + 2);
  // Running down: gone after 400 ms, quiet in the end, the synth idle.
  snprintf(m, sizeof m, "spin: ramp jump %d (steady %d), rms 450 ms after off %.6f", rampJump, steadyJump,
           rms(p, downFrom + ms(450), p.size()));
  TEST_MESSAGE(m);
  TEST_ASSERT_TRUE(rms(p, downFrom + ms(450), p.size()) < 1e-4);
  TEST_ASSERT_TRUE(s.idle());
  // Well below a click: at least 6 dB under its first 10 ms (the measured drive: spin -36 dBFS,
  // seeks -30).
  Synth c;
  c.seek(0, 0, 1, 3000);
  Pcm q;
  render(c, q, ms(50));
  TEST_ASSERT_TRUE(running < rms(q, 0, ms(10)) / 2);
}

void test_spin_waits_for_the_insert_clunk() {
  Synth s;
  s.insert(0);
  s.setSpin(Spin::Running);
  Pcm p;
  render(s, p, ms(150));
  TEST_ASSERT_EQUAL_FLOAT(0, s.spinLevel());
  render(s, p, ms(100));  // past the clunk at 186 ms
  TEST_ASSERT_TRUE(s.spinLevel() > 0);
}

// ---------------------------------------------------------------------------- eject, insert

void test_eject_and_insert_hits_at_their_times() {
  {
    Synth s;
    TEST_ASSERT_EQUAL_UINT64(0, s.eject(0));
    Pcm p;
    render(s, p, ms(700));
    size_t where = 0;
    const int peak = peakAbs(p, 0, p.size(), &where);
    size_t w2 = 0;
    peakAbs(p, ms(262), ms(300), &w2);
    char m[140];
    snprintf(m, sizeof m, "eject: peak %.3f at %.0f ms; second hit at %.0f ms; rustle rms %.4f", peak / 32768.0,
             where * 1000.0 / RATE, w2 * 1000.0 / RATE, rms(p, ms(30), ms(150)));
    TEST_MESSAGE(m);
    TEST_ASSERT_TRUE(where >= ms(228) && where <= ms(245));
    TEST_ASSERT_TRUE(w2 >= ms(274) && w2 <= ms(290));
    TEST_ASSERT_TRUE(peakAbs(p, ms(262), ms(300)) > peak / 3);
    TEST_ASSERT_TRUE(rms(p, ms(30), ms(150)) < rms(p, ms(225), ms(300)) / 10);  // the rustle is faint
    TEST_ASSERT_TRUE(rms(p, ms(620), ms(700)) < 1e-4);
    TEST_ASSERT_TRUE(s.idle());
    TEST_ASSERT_EQUAL_UINT32(1, s.counts().ejects);
  }
  {
    Synth s;
    s.insert(0);
    Pcm p;
    render(s, p, ms(600));
    size_t where = 0;
    const int peak = peakAbs(p, 0, p.size(), &where);
    char m[120];
    snprintf(m, sizeof m, "insert: peak %.3f at %.0f ms; scrapes rms %.4f", peak / 32768.0, where * 1000.0 / RATE,
             rms(p, ms(105), ms(170)));
    TEST_MESSAGE(m);
    TEST_ASSERT_TRUE(where >= ms(184) && where <= ms(200));
    TEST_ASSERT_TRUE(rms(p, ms(40), ms(100)) < rms(p, ms(184), ms(230)) / 20);  // the ticks are faint
    TEST_ASSERT_TRUE(rms(p, ms(186) + ms(40), ms(186) + ms(60)) < rms(p, ms(184), ms(200)) / 4);  // ~20 dB down
    TEST_ASSERT_EQUAL_UINT32(1, s.counts().inserts);
  }
}

void test_insert_waits_after_an_eject() {
  Synth s;
  const uint64_t e = s.eject(ms(10));
  const uint64_t i = s.insert(ms(110));  // 100 ms after the eject
  TEST_ASSERT_TRUE(i >= e + msToSamples(EJECT_MS) + msToSamples(INSERT_GAP_MS));
  Pcm p;
  render(s, p, (size_t)(i + ms(600)));
  // Quiet between the eject's end and the insert.
  TEST_ASSERT_TRUE(rms(p, (size_t)(e + msToSamples(EJECT_MS)) + ms(20), (size_t)i) < 2e-4);
  size_t where = 0;
  peakAbs(p, (size_t)i, p.size(), &where);
  TEST_ASSERT_TRUE(where >= i + ms(184) && where <= i + ms(200));
  // A long gap needs no extra wait.
  Synth t;
  t.eject(0);
  TEST_ASSERT_EQUAL_UINT64(ms(1500), t.insert(ms(1500)));
}

void test_a_change_mid_sound_cuts_cleanly() {
  // An insert, then an eject 20 ms into its clunk: the insert fades within ~5 ms, the eject
  // follows, and nothing of the insert is left after it.
  Synth s;
  s.insert(0);
  Pcm p;
  render(s, p, ms(206));
  const size_t cut = p.size();
  const int before = peakAbs(p, cut - ms(10), cut);
  s.eject(s.now());
  render(s, p, ms(800));
  // No click from the cut: the 10 ms after it are no louder than the 10 ms before.
  int jumpBefore = 0, jumpAfter = 0;
  for (size_t k = cut - ms(10); k < cut; k++) jumpBefore = std::max(jumpBefore, abs(p[k] - p[k - 1]));
  for (size_t k = cut; k < cut + ms(10); k++) jumpAfter = std::max(jumpAfter, abs(p[k] - p[k - 1]));
  TEST_ASSERT_TRUE(peakAbs(p, cut, cut + ms(10)) <= before);
  TEST_ASSERT_TRUE(jumpAfter <= jumpBefore + 2);
  TEST_ASSERT_TRUE(rms(p, cut + ms(8), cut + ms(18)) < 1e-3);  // the insert has gone; the eject's rustle is faint
  size_t where = 0;
  peakAbs(p, cut, p.size(), &where);
  TEST_ASSERT_TRUE(where >= cut + ms(228) && where <= cut + ms(245));
  TEST_ASSERT_TRUE(s.idle());
  // An insert waiting for its turn is dropped by an eject.
  Synth t;
  t.eject(0);
  t.insert(ms(100));
  t.eject(ms(300));
  Pcm q;
  render(t, q, ms(2000));
  TEST_ASSERT_TRUE(rms(q, ms(950), ms(2000)) < 1e-4);  // no insert after the second eject
}

// -------------------------------------------------------------------------- gains and limits

void test_gains_and_the_ceiling() {
  {
    Synth s;
    s.setGains({0, 1, 1, 1, 1});
    s.setSpin(Spin::Running);
    s.seek(0, 0, 80, 3000);
    s.eject(0);
    s.insert(0);
    Pcm p;
    render(s, p, ms(2000));
    for (int16_t x : p) TEST_ASSERT_EQUAL_INT16(0, x);
  }
  {
    Synth s;
    s.setGains({1, 0, 0, 0, 0});
    s.setSpin(Spin::Running);
    s.seek(0, 0, 80, 3000);
    s.eject(0);
    s.insert(0);
    Pcm p;
    render(s, p, ms(2000));
    for (int16_t x : p) TEST_ASSERT_EQUAL_INT16(0, x);
  }
  // Everything at once, far too loud: never above -2 dBFS.
  Synth s;
  s.setGains({8, 8, 8, 8, 8});
  s.setSpin(Spin::Running);
  s.insert(0);
  s.seek(ms(150), 0, 80, 3000);
  Pcm p;
  render(s, p, ms(700));
  s.eject(s.now());
  s.seek(s.now() + ms(200), 80, 0, 3000);
  render(s, p, ms(900));
  const int peak = peakAbs(p, 0, p.size());
  TEST_ASSERT_TRUE(peak <= (int)lrintf(CEILING * 32767.0f));
  TEST_ASSERT_TRUE(peak > (int)(CEILING * 32767.0f * 0.9f));  // it did reach the limit
}

// ----------------------------------------------------------------------------- listening

void test_render_wavs() {
  if (!getenv("SOUND_WAV_DIR")) {
    TEST_IGNORE_MESSAGE("set SOUND_WAV_DIR to write the WAV files");
    return;
  }
  {  // single steps, half a second apart
    Synth s;
    for (int k = 0; k < 6; k++) s.seek(ms(200 + 500 * k), 10 * k, 10 * k + 1, 3000);
    Pcm p;
    render(s, p, ms(3300));
    writeWav("step", p);
  }
  {  // seeks of 1, 10, 40 and 80 steps at FloppyBridge's 3 ms
    Synth s;
    s.seek(ms(200), 0, 1, 3000);
    s.seek(ms(900), 1, 11, 3000);
    s.seek(ms(1700), 11, 51, 3000);
    s.seek(ms(2700), 79, 0, 3000);
    Pcm p;
    render(s, p, ms(3600));
    writeWav("seek_1_10_40_80", p);
  }
  {  // a load: the motor on, track by track (both sides of a cylinder, then a step), with jumps
    // to the directory and between files
    Synth s;
    s.setSpin(Spin::Running);
    double t = 300;
    int cyl = 0;
    auto go = [&](int to) {
      s.seek(ms(t), cyl, to, 3000);
      t += 3.0 * abs(to - cyl) + 15;  // steps plus settle
      cyl = to;
    };
    auto readTracks = [&](int n) {
      for (int k = 0; k < n; k++) {
        t += 2 * 210;  // two revolutions' worth for both heads
        go(cyl + 1);
      }
    };
    go(40);  // the root directory
    t += 420;
    go(2);
    readTracks(6);
    go(41);
    t += 420;
    go(55);
    readTracks(8);
    go(12);
    readTracks(4);
    Pcm p;
    render(s, p, ms(t + 300));
    s.setSpin(Spin::Off);
    render(s, p, ms(700));
    writeWav("load", p);
  }
  {  // spin: off, running, idle, off
    Synth s;
    Pcm p;
    render(s, p, ms(500));
    s.setSpin(Spin::Running);
    render(s, p, ms(4000));
    s.setSpin(Spin::Idle);
    render(s, p, ms(3000));
    s.setSpin(Spin::Off);
    render(s, p, ms(1000));
    writeWav("spin_idle_running", p);
  }
  {  // a disk swap with the motor on: eject (spin runs down), the 1.5 s gap, insert, spin again
    Synth s;
    Pcm p;
    s.setSpin(Spin::Running);
    render(s, p, ms(1500));
    s.eject(s.now());
    s.setSpin(Spin::Off);
    render(s, p, ms(1500));
    s.insert(s.now());
    s.setSpin(Spin::Running);
    render(s, p, ms(2500));
    s.setSpin(Spin::Off);
    render(s, p, ms(600));
    // ... and a quick one: insert 100 ms after the eject
    s.eject(s.now());
    s.insert(s.now() + ms(100));
    render(s, p, ms(2000));
    writeWav("eject_insert", p);
  }
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_steps_count_and_spacing);
  RUN_TEST(test_single_click_shape);
  RUN_TEST(test_fast_seek_buzzes_at_the_step_rate);
  RUN_TEST(test_clicks_vary_by_cylinder_repeatably);
  RUN_TEST(test_spin_levels_and_ramps);
  RUN_TEST(test_spin_waits_for_the_insert_clunk);
  RUN_TEST(test_eject_and_insert_hits_at_their_times);
  RUN_TEST(test_insert_waits_after_an_eject);
  RUN_TEST(test_a_change_mid_sound_cuts_cleanly);
  RUN_TEST(test_gains_and_the_ceiling);
  RUN_TEST(test_render_wavs);
  return UNITY_END();
}
