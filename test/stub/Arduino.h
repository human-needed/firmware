// SPDX-License-Identifier: FSL-1.1-ALv2
// Just enough Arduino to compile audio.cpp on the PC (test/audio_test.cpp).
#pragma once
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
using std::max;
using std::min;
#define PI 3.1415926535897932384626433832795
#define constrain(v, lo, hi) ((v) < (lo) ? (lo) : ((v) > (hi) ? (hi) : (v)))
#define LOW 0
#define HIGH 1
#define GPIO_FUNC_SIO 5
extern uint32_t stubMs;
inline uint32_t millis() { return stubMs; }
inline void digitalWrite(int, int) {}
inline void gpio_set_function(int, int) {}
inline void gpio_disable_pulls(int) {}
inline void gpio_put(int, int) {}
inline void gpio_set_dir(int, bool) {}
struct StubRp2040 { int32_t f_cpu() { return 125000000; } };
extern StubRp2040 rp2040;
