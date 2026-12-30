// SPDX-License-Identifier: FSL-1.1-ALv2
#include "pager_settings.h"

#define STORE_MAGIC 0x504E4801  // "HNP" + layout version 1

static const char *const TUNE_NAMES[TUNE_COUNT] = {
  "none", "beeps", "bright", "call", "chime", "rising", "doorbell", "fanfare", "alarm"};
static const char *const TUNE_LABELS[TUNE_COUNT] = {
  "No sound", "Beeps", "Bright", "Call", "Chime (falling)", "Rising", "Doorbell", "Fanfare", "Alarm"};

void configResetSettings(Config &c) {
  c.brightness = 80;
  c.volume = 100;
  c.every = 60;
  c.checkMs = 2000;
  // Windows sends a packet about every 105 ms, so 130 ms catches one per check.
  c.listenMs = 130;
  c.needs = {0xFF6A00, 5, TUNE_CALL, 2};
  c.done = {0x00FF30, 3, TUNE_BRIGHT, 1};
}

void configDefaults(Config &c) {
  memset(&c, 0, sizeof(c));
  configResetSettings(c);
}

template <typename T>
static void clampField(T &v, T lo, T hi, bool &changed) {
  T n = v < lo ? lo : v > hi ? hi : v;
  if (n != v) { v = n; changed = true; }
}

static void clampStyle(AlertStyle &s, bool &changed) {
  clampField<uint32_t>(s.color, 0, 0xFFFFFF, changed);
  clampField<uint16_t>(s.duration, 1, 30, changed);
  clampField<uint8_t>(s.sound, 0, TUNE_COUNT - 1, changed);
  clampField<uint8_t>(s.repeat, 1, 5, changed);
}

bool configClamp(Config &c) {
  bool changed = false;
  clampField<uint8_t>(c.brightness, 0, 100, changed);
  clampField<uint8_t>(c.volume, 0, 100, changed);
  clampField<uint16_t>(c.every, 0, 3600, changed);
  if (c.every && c.every < 15) { c.every = 15; changed = true; }
  clampField<uint16_t>(c.checkMs, 500, 10000, changed);
  clampField<uint16_t>(c.listenMs, 20, 500, changed);
  clampStyle(c.needs, changed);
  clampStyle(c.done, changed);
  return changed;
}

// ---- SET / GET ----

static int findTune(const char *name) {
  for (int i = 0; i < TUNE_COUNT; i++) if (!strcasecmp(name, TUNE_NAMES[i])) return i;
  return -1;
}

static bool setStyle(AlertStyle &s, const char *name, const char *value) {
  uint32_t n;
  int i;
  if (!strcasecmp(name, "color") && parseColor(value, n)) s.color = n;
  else if (!strcasecmp(name, "duration") && parseUint(value, 1, 30, n)) s.duration = n;
  else if (!strcasecmp(name, "sound") && (i = findTune(value)) >= 0) s.sound = i;
  else if (!strcasecmp(name, "repeat") && parseUint(value, 1, 5, n)) s.repeat = n;
  else return false;
  return true;
}

bool configSet(Config &c, const char *key, const char *value) {
  uint32_t n;
  if (!strcasecmp(key, "brightness") && parseUint(value, 0, 100, n)) c.brightness = n;
  else if (!strcasecmp(key, "volume") && parseUint(value, 0, 100, n)) c.volume = n;
  else if (!strcasecmp(key, "needs.every") && parseUint(value, 0, 3600, n) && (n == 0 || n >= 15)) c.every = n;
  else if (!strcasecmp(key, "check_ms") && parseUint(value, 500, 10000, n)) c.checkMs = n;
  else if (!strcasecmp(key, "listen_ms") && parseUint(value, 20, 500, n)) c.listenMs = n;
  else if (!strncasecmp(key, "needs.", 6)) return setStyle(c.needs, key + 6, value);
  else if (!strncasecmp(key, "done.", 5)) return setStyle(c.done, key + 5, value);
  else return false;
  return true;
}

bool configGetJson(const Config &c, const char *key, Buf &out) {
  bool all = !strcasecmp(key, "all");
  int found = 0;
  auto begin = [&](const char *k) {
    if (!all && strcasecmp(k, key)) return false;
    if (found++) out.addc(',');
    out.str(k);
    out.addc(':');
    return true;
  };
  auto number = [&](const char *k, unsigned v) { if (begin(k)) out.addf("%u", v); };
  out.addc('{');
  number("brightness", c.brightness);
  number("volume", c.volume);
  number("needs.every", c.every);
  number("check_ms", c.checkMs);
  number("listen_ms", c.listenMs);
  for (int i = 0; i < 2; i++) {
    const AlertStyle &s = i ? c.done : c.needs;
    char k[20];
    auto name = [&](const char *n) { snprintf(k, sizeof(k), "%s.%s", i ? "done" : "needs", n); return k; };
    if (begin(name("color"))) out.addf("\"#%06lX\"", (unsigned long)s.color);
    number(name("duration"), s.duration);
    if (begin(name("sound"))) out.str(TUNE_NAMES[s.sound]);
    number(name("repeat"), s.repeat);
  }
  out.addc('}');
  return found > 0;
}

// ---- SCHEMA ----

static void options(Buf &out, const char *name, const char *const *values, const char *const *labels, int n) {
  out.str(name);
  out.add(":[");
  for (int i = 0; i < n; i++) {
    if (i) out.addc(',');
    out.addc('[');
    out.str(values[i]);
    out.addc(',');
    out.str(labels[i]);
    out.addc(']');
  }
  out.addc(']');
}

static void field(Buf &out, bool first, const char *key, const char *label, const char *type,
                  const char *list, const char *unit, const char *tip) {
  if (!first) out.addc(',');
  out.add("{\"key\":"); out.str(key);
  out.add(",\"label\":"); out.str(label);
  out.add(",\"type\":"); out.str(type);
  if (list) { out.add(",\"options\":"); out.str(list); }
  if (unit) { out.add(",\"unit\":"); out.str(unit); }
  if (!strcmp(type, "range")) out.add(",\"min\":0,\"max\":100");
  if (tip) { out.add(",\"tip\":"); out.str(tip); }
  out.addc('}');
}

void configSchema(Buf &out) {
  static const char *const DUR_V[] = {"1", "2", "3", "5", "10", "30"};
  static const char *const DUR_L[] = {"1 second", "2 seconds", "3 seconds", "5 seconds", "10 seconds", "30 seconds"};
  static const char *const REP_V[] = {"1", "2", "3", "4", "5"};
  static const char *const REP_L[] = {"Once", "2 times", "3 times", "4 times", "5 times"};
  static const char *const EVERY_V[] = {"0", "30", "60", "120", "300", "600"};
  static const char *const EVERY_L[] = {"Never", "Every 30 seconds", "Every minute", "Every 2 minutes",
                                        "Every 5 minutes", "Every 10 minutes"};
  out.add("{\"schema\":1,\"lists\":{");
  options(out, "sound", TUNE_NAMES, TUNE_LABELS, TUNE_COUNT);
  out.addc(',');
  options(out, "duration", DUR_V, DUR_L, 6);
  out.addc(',');
  options(out, "repeat", REP_V, REP_L, 5);
  out.addc(',');
  options(out, "every", EVERY_V, EVERY_L, 6);
  out.add("},\"groups\":[{\"id\":\"overall\",\"title\":\"Overall\",\"desc\":\"Master controls for the pager.\",\"fields\":[");
  field(out, true, "brightness", "Brightness", "range", nullptr, "%", nullptr);
  field(out, false, "volume", "Volume", "range", nullptr, "%", "The slide switch silences the pager; it still vibrates and glows.");
  out.add("]}");
  for (int i = 0; i < 2; i++) {
    const char *id = i ? "done" : "needs";
    char k[20];
    auto name = [&](const char *n) { snprintf(k, sizeof(k), "%s.%s", id, n); return k; };
    out.addf(",{\"id\":\"%s\",\"title\":\"%s\",\"desc\":\"%s\",\"preview\":\"%s\",\"swatch\":\"%s.color\",\"fields\":[",
             id, i ? "Done" : "Needs you",
             i ? "An agent finished its task." : "An agent is waiting for your approval or an answer.", id, id);
    field(out, true, name("color"), "Colour", "color", nullptr, nullptr, nullptr);
    field(out, false, name("duration"), "Glow for", "select", "duration", "seconds", nullptr);
    field(out, false, name("sound"), "Sound", "select", "sound", nullptr, nullptr);
    field(out, false, name("repeat"), "Play", "select", "repeat", nullptr, "How many times the sound and the vibration play for one alert.");
    if (!i) field(out, false, "needs.every", "Remind again", "select", "every", "seconds", "Until you answer or clear it on the computer.");
    out.add("]}");
  }
  out.add("]}");
}

// ---- Computers ----

bool parseHex(const char *s, uint8_t *out, size_t bytes) {
  if (!s || strlen(s) != bytes * 2) return false;
  for (size_t i = 0; i < bytes * 2; i++) {
    char c = s[i];
    int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
    if (d < 0) return false;
    out[i / 2] = i % 2 ? (uint8_t)(out[i / 2] | d) : (uint8_t)(d << 4);
  }
  return true;
}

int configHostCount(const Config &c) {
  int n = 0;
  for (const Host &h : c.host) if (h.used) n++;
  return n;
}

static int findHost(const Config &c, const uint8_t id[4]) {
  for (int i = 0; i < MAX_HOSTS; i++) if (c.host[i].used && !memcmp(c.host[i].id, id, 4)) return i;
  return -1;
}

int configPair(Config &c, const uint8_t id[4], const uint8_t key[16]) {
  int slot = findHost(c, id);
  for (int i = 0; slot < 0 && i < MAX_HOSTS; i++) if (!c.host[i].used) slot = i;
  if (slot < 0) return -1;
  c.host[slot].used = 1;
  memcpy(c.host[slot].id, id, 4);
  memcpy(c.host[slot].key, key, 16);
  return slot;
}

// ---- Stored format ----

void storeEncode(const Config &c, uint32_t seq, uint32_t words[STORE_WORDS]) {
  memset(words, 0, STORE_WORDS * 4);
  words[0] = STORE_MAGIC;
  words[1] = seq;
  memcpy(words + 3, &c, sizeof(c));
  words[2] = 0;
  words[2] = crc32(words, STORE_WORDS * 4);
}

bool storeDecode(const uint32_t words[STORE_WORDS], Config &c, uint32_t &seq) {
  uint32_t w[STORE_WORDS];
  memcpy(w, words, sizeof(w));
  if (w[0] != STORE_MAGIC) return false;
  uint32_t crc = w[2];
  w[2] = 0;
  if (crc32(w, sizeof(w)) != crc) return false;
  seq = w[1];
  memcpy(&c, w + 3, sizeof(c));
  configClamp(c);
  return true;
}

int storePick(const uint32_t *a, const uint32_t *b, Config &c, uint32_t &seq) {
  Config ca, cb;
  uint32_t sa = 0, sb = 0;
  bool okA = storeDecode(a, ca, sa), okB = storeDecode(b, cb, sb);
  if (!okA && !okB) return -1;
  bool useB = okB && (!okA || (int32_t)(sb - sa) > 0);
  c = useB ? cb : ca;
  seq = useB ? sb : sa;
  return useB ? 1 : 0;
}
