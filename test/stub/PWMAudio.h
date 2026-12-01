// SPDX-License-Identifier: FSL-1.1-ALv2
#pragma once
#include "Arduino.h"
// Collects what audioTick() sends to the PWM, up to `room` bytes per call.
struct PWMAudio {
  int room = 0, hi = 0, lo = 0;
  explicit PWMAudio(int) {}
  void setBuffers(int, int) {}
  void begin(long, long) {}
  int availableForWrite() { return room; }
  void write(int16_t s) { room -= 4; hi = std::max(hi, (int)s); lo = std::min(lo, (int)s); }
};
