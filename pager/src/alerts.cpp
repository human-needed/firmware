// SPDX-License-Identifier: FSL-1.1-ALv2
#include "alerts.h"

// ---- Tracker ----

bool Tracker::anyNeeds() const {
  for (const Seen &s : seen) if (s.needs) return true;
  return false;
}

int Tracker::onFrame(int slot, const AirFrame &f, uint16_t everyS, uint32_t now) {
  Seen &s = seen[slot];
  // Counters only go up. An older one is a recording being played back, so it changes nothing.
  if (s.known && f.counter < s.counter) return EV_STALE;
  int ev = 0;
  bool first = !s.known;
  s.known = true;
  s.counter = f.counter;
  s.heardMs = now;
  if (f.done && (first || f.doneSeq != s.doneSeq)) ev |= EV_DONE;
  s.doneSeq = f.doneSeq;
  if (f.needs && (!s.needs || f.needsSeq != s.needsSeq)) {
    ev |= EV_NEEDS;
    remindAt = now + everyS * 1000UL;
  }
  bool wasNeeds = s.needs;
  s.needs = f.needs;
  s.needsSeq = f.needsSeq;
  if (wasNeeds && !anyNeeds()) ev |= EV_CLEAR;
  return ev;
}

int Tracker::tick(uint16_t everyS, uint32_t now) {
  int ev = 0;
  for (Seen &s : seen) {
    if (s.needs && now - s.heardMs >= LOST_MS) {
      s.needs = false;
      if (!anyNeeds()) ev |= EV_LOST;
    }
  }
  if (everyS && anyNeeds() && timeReached(now, remindAt)) {
    ev |= EV_NEEDS;
    remindAt = now + everyS * 1000UL;
  }
  return ev;
}

int Tracker::forget(int slot) {
  bool was = seen[slot].needs;
  seen[slot] = {};
  return was && !anyNeeds() ? EV_CLEAR : 0;
}

// ---- Tunes ----
// One note at a time. The MLT-7525 is loudest near 2.7 kHz, so the notes stay between 1.5 and 3.2 kHz.

struct Note { uint16_t hz, ms; };
static const Note T_BEEPS[] = {{2700, 90}, {0, 70}, {2700, 90}, {0, 70}, {2700, 90}, {0, 0}};
static const Note T_BRIGHT[] = {{1568, 110}, {2093, 110}, {2637, 110}, {3136, 260}, {0, 0}};
static const Note T_CALL[] = {{2093, 120}, {2794, 260}, {0, 120}, {2093, 120}, {2794, 320}, {0, 0}};
static const Note T_CHIME[] = {{2637, 180}, {2093, 360}, {0, 0}};
static const Note T_RISING[] = {{1760, 160}, {2637, 340}, {0, 0}};
static const Note T_DOORBELL[] = {{2637, 320}, {0, 30}, {2093, 480}, {0, 0}};
static const Note T_FANFARE[] = {{2093, 80}, {0, 50}, {2093, 80}, {0, 50}, {2093, 80}, {0, 50}, {2794, 380}, {0, 0}};
static const Note T_ALARM[] = {{2700, 120}, {2200, 120}, {2700, 120}, {2200, 120}, {2700, 120}, {2200, 120}, {0, 0}};
static const Note T_NONE[] = {{0, 0}};
static const Note *const TUNES[TUNE_COUNT] = {
  T_NONE, T_BEEPS, T_BRIGHT, T_CALL, T_CHIME, T_RISING, T_DOORBELL, T_FANFARE, T_ALARM};

uint32_t tuneMs(uint8_t tune) {
  uint32_t t = 0;
  for (const Note *n = TUNES[tune]; n->ms; n++) t += n->ms;
  return t;
}

uint16_t tuneHz(uint8_t tune, uint32_t ms) {
  for (const Note *n = TUNES[tune]; n->ms; n++) {
    if (ms < n->ms) return n->hz;
    ms -= n->ms;
  }
  return 0;
}

// ---- Player ----

const char *const SHOW_NAMES[SHOW_COUNT] = {
  "none", "hello", "full", "charging", "low", "lost", "paired", "done", "needs", "selftest"};

int parseShow(const char *name) {
  for (int i = 1; i < SHOW_SELFTEST; i++) if (!strcasecmp(name, SHOW_NAMES[i])) return i;
  return -1;
}

// The short glows: colour, how many, length of each, level. No sound, no vibration.
struct Glow { uint32_t color; uint8_t count; uint16_t onMs; uint16_t level; };
static const Glow GLOWS[] = {
  {0, 0, 0, 0},              // none
  {0xFFFFFF, 1, 400, 500},   // hello
  {0xFFFFFF, 2, 300, 500},   // full
  {0xFFFFFF, 1, 900, 300},   // charging
  {0xFF0000, 2, 200, 600},   // low battery
  {0x4030FF, 1, 1500, 300},  // lost touch
  {0x0040FF, 2, 250, 1000},  // paired
};
#define GLOW_GAP_MS 200
#define FADE_MS     120

#define SOUND_GAP_MS  80   // silence between the sound and the vibration
#define CYCLE_GAP_MS  250  // pause before the next repeat
#define DONE_BUZZ_MS  300  // done: one vibration
#define NEEDS_BUZZ_MS 180  // needs you: two short ones, to tell them apart by feel
#define NEEDS_BUZZ_GAP_MS 120

static uint32_t buzzMs(Show s) { return s == SHOW_NEEDS ? 2 * NEEDS_BUZZ_MS + NEEDS_BUZZ_GAP_MS : DONE_BUZZ_MS; }
static const AlertStyle &styleOf(Show s, const Config &c) { return s == SHOW_NEEDS ? c.needs : c.done; }

void Player::begin(Show s, const Config &c, bool muted, uint32_t now) {
  cur = s;
  since = now;
  waiting &= ~(1u << s);
  silent = muted || c.volume == 0 || (s >= SHOW_DONE && s <= SHOW_NEEDS && styleOf(s, c).sound == TUNE_NONE);
}

uint32_t Player::cycleMs(const Config &c) const {
  return (silent ? 0 : tuneMs(styleOf(cur, c).sound) + SOUND_GAP_MS) + buzzMs(cur) + CYCLE_GAP_MS;
}

uint32_t Player::activeMs(const Config &c) const { return cycleMs(c) * styleOf(cur, c).repeat - CYCLE_GAP_MS; }

void Player::play(Show s, const Config &c, bool muted, uint32_t now) {
  if (s == SHOW_NONE) return;
  if (s == cur) {
    if (s != SHOW_DONE && s != SHOW_NEEDS) return;
    if (now - since >= activeMs(c)) begin(s, c, muted, now);
    else waiting |= 1u << s;
    return;
  }
  if (s > cur) {
    // An alert that is cut short by a more important one plays again after it.
    if (cur == SHOW_DONE) waiting |= 1u << cur;
    begin(s, c, muted, now);
  } else {
    waiting |= 1u << s;
  }
}

void Player::stop(Show s) {
  waiting &= ~(1u << s);
  if (cur == s) cur = SHOW_NONE;
}

// Fade in, `body`, fade out, inside `len` ms.
static uint16_t faded(uint32_t t, uint32_t len, uint32_t body) {
  uint32_t edge = t < len - t ? t : len - t;
  return edge >= FADE_MS ? body : body * edge / FADE_MS;
}

// One breath a second between full and a quarter, starting at full.
static uint16_t breathe(uint32_t t) {
  uint32_t x = t % 1000;
  x = x < 500 ? 500 - x : x - 500;           // 500..0..500
  uint32_t s = x * x * (1500 - 2 * x) / 125000;  // smoothstep, 0-1000
  return 250 + s * 750 / 1000;
}

Output Player::at(const Config &c, bool muted, uint32_t now) {
  Output o = render(c, muted, now);
  return cur == SHOW_NONE && waiting ? render(c, muted, now) : o;  // the next one starts at once
}

Output Player::render(const Config &c, bool muted, uint32_t now) {
  Output o;
  if (cur == SHOW_NONE) {
    if (!waiting) return o;
    int next = SHOW_COUNT - 1;
    while (!(waiting >> next & 1)) next--;
    begin((Show)next, c, muted, now);
  }
  uint32_t t = now - since;

  if (cur == SHOW_SELFTEST) {
    // Each colour, the motor, then a sweep. 600 ms a step.
    uint32_t step = t / 600;
    if (step < 3) { o.color = 0xFF0000u >> (8 * step); o.level = 1000; }
    else if (step == 3) o.motor = true;
    else if (step < 8) o.hz = 1000 + (t - 4 * 600) * 3000 / 2400;
    else cur = SHOW_NONE;
    return o;
  }

  if (cur < SHOW_DONE) {
    const Glow &g = GLOWS[cur];
    uint32_t period = g.onMs + GLOW_GAP_MS;
    if (t >= period * g.count) { cur = SHOW_NONE; return o; }
    if (t % period < g.onMs) { o.color = g.color; o.level = faded(t % period, g.onMs, g.level); }
    return o;
  }

  const AlertStyle &s = styleOf(cur, c);
  uint32_t light = s.duration * 1000UL;
  uint32_t sound = silent ? 0 : tuneMs(s.sound) + SOUND_GAP_MS;
  uint32_t cycle = cycleMs(c), total = activeMs(c);
  if (t >= light && t >= total) { cur = SHOW_NONE; return o; }
  if (t < light) { o.color = s.color; o.level = faded(t, light, breathe(t)); }
  if (t < total) {
    uint32_t k = t % cycle;
    if (k < sound) {
      if (!muted) o.hz = tuneHz(s.sound, k);
    } else {
      k -= sound;
      o.motor = cur == SHOW_NEEDS ? k < NEEDS_BUZZ_MS || (k >= NEEDS_BUZZ_MS + NEEDS_BUZZ_GAP_MS && k < buzzMs(cur))
                                  : k < DONE_BUZZ_MS;
    }
  }
  return o;
}

// ---- Limits ----

void ledSteps(uint32_t color, uint16_t level, uint8_t brightness, uint16_t out[3]) {
  uint32_t c[3] = {color >> 16 & 0xFF, color >> 8 & 0xFF, color & 0xFF};
  uint32_t sum = 0;
  for (uint32_t &v : c) { v *= v; sum += v; }  // the eye's curve, near enough; 0-65025
  if (sum < 65025) sum = 65025;                // dark colours stay dark, bright mixes share the time
  if (level > 1000) level = 1000;
  if (brightness > 100) brightness = 100;
  uint32_t top = (uint32_t)LED_ON_MAX * level / 1000 * brightness / 100 * brightness / 100;
  for (int i = 0; i < 3; i++) {
    out[i] = (uint16_t)((uint64_t)c[i] * top / sum);
    if (!out[i] && c[i] && top) out[i] = 1;    // a colour fades out with the others, not before them
  }
}

uint16_t motorPermille(uint16_t mv) {
  // The reading is rounded down to 0.1 V. A full cell is 4.2 V, plus a little for the comparator's error.
  uint32_t v = mv ? mv + 100u : 4350;
  uint32_t p = 2700000 / v;
  return p > 1000 ? 1000 : p;
}

uint16_t buzzerPermille(uint8_t volume) {
  if (volume > 100) volume = 100;
  uint16_t p = 500u * volume * volume / 10000;
  return volume && p < 5 ? 5 : p;
}

void ledForUsb(uint16_t steps[3]) {
  uint32_t sum = steps[0] + steps[1] + steps[2];
  if (sum >= LED_USB_MIN) return;
  for (int i = 0; i < 3; i++) steps[i] = sum ? steps[i] * (uint32_t)LED_USB_MIN / sum : LED_USB_MIN / 3;
}

uint16_t Governor::next(uint16_t want, uint16_t rise, bool dipped) {
  if (dipped && level) {
    ceiling = level > 3 * rise ? level - 2 * rise : rise;  // and never back up there
    level = ceiling;
  } else {
    uint16_t top = want < ceiling ? want : ceiling;
    level = level + rise < top ? level + rise : level > top ? level : top;
  }
  return level < want ? level : want;
}

void Governor::restarted(uint16_t at) {
  if (at) ceiling = at > 20 ? at / 2 : 10;
}
