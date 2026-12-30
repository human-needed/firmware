// SPDX-License-Identifier: FSL-1.1-ALv2
#pragma once
// The USB commands (docs/pager-protocol.md). No hardware here: main.cpp fills in Facts.
#include "alerts.h"

struct PartTest {           // the last self-test or FORCE of the motor or the buzzer
  uint16_t us = 0;          // hwLoadTest, 0 = not measured
  uint16_t want = 0, got = 0;  // 1/1000 of the time switched on: asked for, and what the supply allowed
  bool dipped = false;      // the supply sagged, so it was cut off and on
};

struct Facts {              // what the hardware knows, for HELLO, STATUS and SELFTEST
  const char *serial = "";
  uint16_t batteryMv = 0;   // 0 = not measured
  bool low = false, charging = false, usb = false;
  bool muted = false, mutePin = false;
  bool jig = false;         // powered through VDD: every output stays off
  uint16_t supplyMv = 0;    // on USB power: the supply while nothing plays
  bool tight = false;       // on USB power: it sagged under the motor or buzzer, so there is no (good) battery
  uint16_t limit = 1000;    // 1/1000, lower after a restart in the middle of an alert
  PartTest motor, buzzer;
  uint32_t checks = 0;      // listening windows since power-up
  uint32_t packets = 0;     // good Bluetooth packets heard, anyone's
  uint32_t frames = 0;      // ours
  uint32_t stale = 0;       // ours, but older than the last one
  int8_t rssi[MAX_HOSTS] = {};
};

enum { FORCE_MOTOR = 1, FORCE_BUZZER };

struct App {
  Config cfg;
  Tracker tracker;
  Player player;
  Facts facts;
  uint32_t resetReason = 0;
  bool dirty = false;       // cfg waits to be saved
  uint32_t saveAt = 0;
  bool reboot = false;
  uint8_t force = 0;        // FORCE_..., until forceEnd
  uint32_t forceEnd = 0;
};

#define SAVE_DELAY_MS 2000

// Runs one line (modified) and writes one reply line, without the newline.
void runCommand(App &app, char *line, Buf &out, uint32_t now);
