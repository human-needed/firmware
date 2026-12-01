// SPDX-License-Identifier: FSL-1.1-ALv2
// Plays every sound and the SELFTEST sweep through the real audio.cpp on the PC and checks the
// level that reaches the PWM. Build once per board (see .github/workflows/test.yml).
#include <stdlib.h>
#include "Arduino.h"
#include "../humanneeded/audio.cpp"

uint32_t stubMs = 0;
StubRp2040 rp2040;
static uint32_t hash = 2166136261u;  // of every sample: compare two versions of audio.cpp
static int checks = 0, fails = 0;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

#ifdef AUDIO_FULL_SCALE
static const int LIMIT = (int)(AUDIO_FULL_SCALE * 32767);
#else
static const int LIMIT = 32767;
#endif
static const int STEP = 32768 * 2 / 625 + 1;  // one PWM level: the noise shaper's rounding

// Highest sample of what was just started.
static int run() {
  int peak = 0;
  while (playing) {
    int v = abs((int)nextSample());
    peak = max(peak, v);
    hash = (hash ^ (uint32_t)v) * 16777619u;
  }
  return peak;
}

static int runPwm() {
  out.hi = out.lo = 0;
  while (playing) { out.room = 4096; audioTick(); }
  return max(out.hi, -out.lo);
}

int main() {
  settingsDefaults(settings);
  settings.volume = 100;
  audioBegin();
  int top = 0;
  for (int s = 1; s < SOUND_COUNT; s++) {
    audioPlay(s, 100, 2);
    int p = run();
    CHECK(p <= LIMIT);
    top = max(top, p);
    audioPlay(s, 100, 5);
    CHECK(runPwm() <= LIMIT + 2 * STEP);
  }
  CHECK(top > LIMIT * 9 / 10);  // the limit is used, not just respected
  audioSweep();
  CHECK(run() <= LIMIT * 200 / 256 + 1);
  audioSweep();
  CHECK(runPwm() <= LIMIT + 2 * STEP);
  // even a level far past full scale ends at the limit
  startSound(&SOUNDS[SOUND_LULLABY], 2000, 1);
  CHECK(run() == LIMIT);
  startSound(&SOUNDS[SOUND_LULLABY], 2000, 1);
  CHECK(runPwm() <= LIMIT + 2 * STEP);
  printf("%s: limit %d, loudest %d, samples %08lx; %d checks, %d failed\n", BOARD_ID, LIMIT, top,
         (unsigned long)hash, checks, fails);
  return fails ? 1 : 0;
}
