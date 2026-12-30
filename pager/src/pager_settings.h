// SPDX-License-Identifier: FSL-1.1-ALv2
#pragma once
// Settings and paired computers: values, parsing, JSON and the stored format. No hardware here.
#include "core.h"   // the puck's Buf, parseUint, parseColor, crc32

#define MAX_HOSTS 4

enum Tune : uint8_t {  // saved settings store the number: only ever add at the end
  TUNE_NONE, TUNE_BEEPS, TUNE_BRIGHT, TUNE_CALL, TUNE_CHIME, TUNE_RISING, TUNE_DOORBELL,
  TUNE_FANFARE, TUNE_ALARM, TUNE_COUNT
};

// The two alerts. Keys are "needs.<name>" and "done.<name>".
struct AlertStyle {
  uint32_t color;     // 0xRRGGBB
  uint16_t duration;  // seconds of glow
  uint8_t sound;      // Tune
  uint8_t repeat;     // times the sound and vibration play per alert, 1-5
};

struct Host {
  uint8_t used;
  uint8_t id[4];      // names the computer in PAIR / UNPAIR / STATUS
  uint8_t key[16];    // shared secret; never sent back over USB
};

struct Config {
  uint8_t brightness;  // 0-100
  uint8_t volume;      // 0-100
  uint16_t every;      // seconds between "needs you" reminders, 0 = only once
  uint16_t checkMs;    // time from one listening window to the next
  uint16_t listenMs;   // longest listening window
  AlertStyle needs, done;
  Host host[MAX_HOSTS];
};

void configDefaults(Config &c);          // settings and no computers
void configResetSettings(Config &c);     // settings only; pairings stay
bool configClamp(Config &c);             // puts every field in range; true if anything changed
bool configSet(Config &c, const char *key, const char *value);
bool configGetJson(const Config &c, const char *key, Buf &out);  // key or "all"
void configSchema(Buf &out);             // the settings form, same layout as the puck's SCHEMA

int configHostCount(const Config &c);
// Adds a computer, or replaces its key. Returns its slot, or -1 when all slots are taken.
int configPair(Config &c, const uint8_t id[4], const uint8_t key[16]);
bool parseHex(const char *s, uint8_t *out, size_t bytes);  // exactly 2 * bytes hex digits

// Stored record: magic, sequence number, Config, CRC32. Two flash pages take turns, so a power
// cut while saving leaves the previous record.
#define STORE_WORDS ((12 + sizeof(Config) + 3) / 4)
void storeEncode(const Config &c, uint32_t seq, uint32_t words[STORE_WORDS]);
bool storeDecode(const uint32_t words[STORE_WORDS], Config &c, uint32_t &seq);
// Which of two pages holds the newest valid record: 0, 1, or -1 for none.
int storePick(const uint32_t *a, const uint32_t *b, Config &c, uint32_t &seq);
