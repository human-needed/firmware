// SPDX-License-Identifier: FSL-1.1-ALv2
#pragma once
// What the pager does with what it hears. No hardware here.
//  - Tracker: which computers need the user, when to remind, when to give up.
//  - Player: turns one alert into light, buzzer and motor over time.
#include "air.h"
#include "pager_settings.h"

#define LOST_MS 600000UL  // "needs you" stops after 10 min without hearing that computer

enum { EV_NEEDS = 1, EV_DONE = 2, EV_CLEAR = 4, EV_LOST = 8, EV_STALE = 16 };

struct Tracker {
  struct Seen {
    bool known;        // heard since power-up (or since pairing)
    bool needs;
    uint8_t needsSeq, doneSeq;
    uint32_t counter, heardMs;
  } seen[MAX_HOSTS] = {};
  uint32_t remindAt = 0;

  int onFrame(int slot, const AirFrame &f, uint16_t everyS, uint32_t now);
  int tick(uint16_t everyS, uint32_t now);  // reminders and lost computers
  int forget(int slot);                      // paired again or removed
  bool anyNeeds() const;
};

// Everything the pager can show, most important last.
enum Show : uint8_t {
  SHOW_NONE, SHOW_HELLO, SHOW_FULL, SHOW_CHARGING, SHOW_LOW, SHOW_LOST, SHOW_PAIRED, SHOW_DONE,
  SHOW_NEEDS, SHOW_SELFTEST, SHOW_COUNT
};
extern const char *const SHOW_NAMES[SHOW_COUNT];
int parseShow(const char *name);  // or -1

struct Output {
  uint32_t color = 0;
  uint16_t level = 0;   // 0-1000 of the colour
  uint16_t hz = 0;      // buzzer, 0 = off
  bool motor = false;   // never on together with the buzzer (battery peak)
  bool test = false;    // self-test: this part alone, at full, and measured
};

struct Player {
  // Plays now, or waits when something more important is playing. An alert that comes again while its
  // own sound still plays follows once more after it; if only its light is left, it starts over.
  void play(Show s, const Config &c, bool muted, uint32_t now);
  void stop(Show s);    // ends it, also when it is still waiting
  // What the outputs should be now. `muted` silences a sound that is already playing.
  Output at(const Config &c, bool muted, uint32_t now);
  Show showing() const { return cur; }

 private:
  Show cur = SHOW_NONE;
  uint16_t waiting = 0;  // bit per Show
  uint32_t since = 0;
  bool silent = false;   // no sound in this alert: the vibration doesn't wait for it
  void begin(Show s, const Config &c, bool muted, uint32_t now);
  uint32_t cycleMs(const Config &c) const;   // sound, vibration and pause: one repeat of Done or Needs
  uint32_t activeMs(const Config &c) const;  // all repeats
  Output render(const Config &c, bool muted, uint32_t now);
};

uint32_t tuneMs(uint8_t tune);
uint16_t tuneHz(uint8_t tune, uint32_t ms);  // 0 = rest

// ---- Limits that keep the parts and the battery safe ----

#define LED_TOP       8000  // PWM steps in one period of 0.5 ms
#define LED_ON_MAX    6400  // red, green and blue take turns inside 80 % of the period, never two at once

// PWM steps for red, green and blue. Their sum is at most LED_ON_MAX.
void ledSteps(uint32_t color, uint16_t level, uint8_t brightness, uint16_t out[3]);
// Motor on-time in 1/1000: keeps the 2.7 V motor at 2.7 V. mv = battery reading, 0 = unknown.
uint16_t motorPermille(uint16_t mv);
// Buzzer on-time in 1/1000 of its period: 500 is loudest.
uint16_t buzzerPermille(uint8_t volume);

// ---- On USB power there may be no battery ----
// Then everything runs from the charger chip: 67 mA at most, with only ~9 uF behind it. It also stops
// for some milliseconds when less than ~7 mA is drawn, and the supply would drop out. So on USB:
//  - the light never goes below LED_USB_MIN, about 11 mA, and glows white when there is nothing to show
//  - motor and buzzer get what is left: hardware cuts them off whenever the supply sags (hw.cpp, hwGuard)
//  - if it does sag, the light goes out while they run. The motor (40 ohm) needs up to 2.3 V to start,
//    58 mA, and that is only there without the light
#define LED_USB_MIN 4000
void ledForUsb(uint16_t steps[3]);

// Motor on-time while the supply is held at 3.3-3.6 V. Still at most 3.2 V, its limit, if it were 4.2 V.
#define MOTOR_TIGHT 760
