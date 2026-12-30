// SPDX-License-Identifier: FSL-1.1-ALv2
// Unit tests for the pager's logic, run on a PC (pager/build.py --test, and CI).
#include <stdio.h>
#include <string>
#include "commands.h"

static int checks = 0, failures = 0;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; printf("FAIL line %d: %s\n", __LINE__, #cond); } } while (0)

// ---- What the computer does: AES-128 encrypt (written here only for the tests) ----
static uint8_t x2(uint8_t a) { return (uint8_t)((a << 1) ^ ((a & 0x80) ? 0x1B : 0)); }
static void aesEncrypt(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]) {
  uint8_t rk[176], s[16], t[16];
  aes128Expand(key, rk);
  for (int i = 0; i < 16; i++) s[i] = in[i] ^ rk[i];
  for (int round = 1; round <= 10; round++) {
    for (int c = 0; c < 4; c++) for (int r = 0; r < 4; r++) t[c * 4 + r] = AES_SBOX[s[((c + r) % 4) * 4 + r]];
    for (int c = 0; c < 4; c++) for (int r = 0; r < 4; r++) {
      const uint8_t *a = t + c * 4;
      s[c * 4 + r] = round == 10 ? a[r] : (uint8_t)(x2(a[r]) ^ x2(a[(r + 1) % 4]) ^ a[(r + 1) % 4] ^ a[(r + 2) % 4] ^ a[(r + 3) % 4]);
    }
    for (int i = 0; i < 16; i++) s[i] ^= rk[round * 16 + i];
  }
  memcpy(out, s, 16);
}

static void hex(const char *s, uint8_t *out, size_t n) { CHECK(parseHex(s, out, n)); }

static void testAes() {
  // FIPS-197 appendix C.1
  uint8_t key[16], plain[16], cipher[16], got[16], rk[176];
  hex("000102030405060708090a0b0c0d0e0f", key, 16);
  hex("00112233445566778899aabbccddeeff", plain, 16);
  hex("69c4e0d86a7b0430d8cdb78070b4c55a", cipher, 16);
  aes128Expand(key, rk);
  aes128Decrypt(rk, cipher, got);
  CHECK(!memcmp(got, plain, 16));
  aesEncrypt(key, plain, got);
  CHECK(!memcmp(got, cipher, 16));
}

static void testFrame() {
  // Made by pager/tools/pager-bench.ps1 (.NET's AES), so both ends agree on the byte order.
  uint8_t key[16], payload[16];
  AirFrame f;
  hex("000102030405060708090a0b0c0d0e0f", key, 16);
  hex("96a80f7c3ebc846578de438b84f62a7e", payload, 16);
  CHECK(airOpen(key, payload, f));
  CHECK(f.needs && !f.done && f.counter == 0x01020304 && f.needsSeq == 7 && f.doneSeq == 9);
  // Every single-bit change and a wrong key are refused.
  for (int i = 0; i < 128; i++) {
    payload[i / 8] ^= 1 << (i % 8);
    CHECK(!airOpen(key, payload, f));
    payload[i / 8] ^= 1 << (i % 8);
  }
  key[0] ^= 1;
  CHECK(!airOpen(key, payload, f));
}

static size_t pdu(uint8_t *p, uint8_t type, const std::string &ad) {
  p[0] = type;
  p[1] = (uint8_t)(6 + ad.size());
  memset(p + 2, 0xAA, 6);
  memcpy(p + 8, ad.data(), ad.size());
  return 8 + ad.size();
}

static void testPacket() {
  uint8_t p[300];
  std::string body = "0123456789abcdef";
  std::string win = std::string("\x13\xFF\xFF\xFF", 4) + body;          // Windows: manufacturer data
  std::string mac = std::string("\x02\x01\x1A\x11\x07", 5) + body;      // Mac: flags, then a service UUID
  auto found = [&](uint8_t type, const std::string &ad) {
    size_t n = pdu(p, type, ad);
    const uint8_t *d = airFindPayload(p, n);
    return d && !memcmp(d, body.data(), 16);
  };
  CHECK(found(2, win) && found(6, win) && found(0, win));
  CHECK(found(0, mac));
  CHECK(found(0x40, mac));                                               // random address flag set
  CHECK(found(0, mac + std::string("\x03\x09Hi", 4)));                   // a name after it
  CHECK(!found(1, mac) && !found(3, mac) && !found(4, mac) && !found(5, mac) && !found(7, mac));
  CHECK(!found(2, std::string("\x13\xFF\x4C\x00", 4) + body));           // another company
  CHECK(!found(2, std::string("\x12\xFF\xFF\xFF", 4) + body.substr(1))); // a byte short
  CHECK(!found(2, win.substr(0, 19)));                                   // cut off
  CHECK(!found(2, std::string("\x00", 1) + win));                        // early end
  CHECK(airFindPayload(p, 0) == nullptr);
  // Random packets: never read past the end (run under a sanitizer in CI), nothing accepted.
  uint32_t r = 1;
  uint8_t key[16] = {1};
  int opened = 0;
  for (int i = 0; i < 200000; i++) {
    uint8_t q[AIR_PDU_MAX];
    size_t n = 0;
    r = r * 1664525u + 1013904223u;
    size_t len = (r >> 16) % (AIR_PDU_MAX + 1);
    for (; n < len; n++) { r = r * 1664525u + 1013904223u; q[n] = r >> 24; }
    if (len > 1) q[1] %= 60;
    const uint8_t *d = airFindPayload(q, len);
    AirFrame f;
    if (d) { CHECK(d >= q && d + 16 <= q + len); opened += airOpen(key, d, f); }
  }
  CHECK(opened == 0);
}

static AirFrame frame(uint32_t counter, bool needs, uint8_t nseq, bool done, uint8_t dseq) {
  return {needs, done, counter, nseq, dseq};
}

static void testEngine() {
  Tracker e;
  uint32_t t = 0xFFFFF000;  // the clock wraps during the test
  CHECK(e.onFrame(0, frame(10, true, 1, false, 0), 60, t) == EV_NEEDS);
  CHECK(e.onFrame(0, frame(10, true, 1, false, 0), 60, t += 2000) == 0);     // the same broadcast again
  CHECK(e.onFrame(0, frame(11, true, 2, false, 0), 60, t += 2000) == EV_NEEDS);  // another agent
  CHECK(e.tick(60, t + 59999) == 0);
  CHECK(e.tick(60, t + 60000) == EV_NEEDS);                                 // reminder
  CHECK(e.tick(60, t + 60001) == 0);
  CHECK(e.tick(60, t + 120000) == EV_NEEDS);
  t += 121000;
  CHECK(e.onFrame(0, frame(12, false, 2, false, 0), 60, t) == EV_CLEAR);
  CHECK(e.onFrame(0, frame(11, true, 2, false, 0), 60, t) == EV_STALE);      // recorded and replayed
  CHECK(!e.anyNeeds() && e.tick(60, t + 60000) == 0);

  // Done: once per sequence number, also when it is the first thing heard.
  CHECK(e.onFrame(0, frame(13, false, 2, true, 1), 60, t) == EV_DONE);
  CHECK(e.onFrame(0, frame(13, false, 2, true, 1), 60, t) == 0);
  CHECK(e.onFrame(0, frame(14, false, 2, true, 2), 60, t) == EV_DONE);
  CHECK(e.onFrame(1, frame(5, false, 0, true, 9), 60, t) == EV_DONE);
  Tracker e2;
  CHECK(e2.onFrame(0, frame(5, false, 3, false, 9), 60, t) == 0);            // an old done stays quiet
  CHECK(e2.onFrame(0, frame(6, true, 4, true, 10), 60, t) == (EV_NEEDS | EV_DONE));

  // Two computers: clear only when both are.
  CHECK(e.onFrame(0, frame(20, true, 3, false, 2), 60, t) == EV_NEEDS);
  CHECK(e.onFrame(1, frame(20, true, 1, false, 9), 60, t) == EV_NEEDS);
  CHECK(e.onFrame(0, frame(21, false, 3, false, 2), 60, t) == 0);
  CHECK(e.anyNeeds());
  CHECK(e.forget(1) == EV_CLEAR);

  // Out of range: reminders go on for ten minutes, then one "lost touch".
  Tracker l;
  l.onFrame(0, frame(1, true, 1, false, 0), 60, 0);
  int reminders = 0, lost = 0;
  for (uint32_t s = 1; s < 1200; s++) {
    int ev = l.tick(60, s * 1000);
    reminders += !!(ev & EV_NEEDS);
    lost += !!(ev & EV_LOST);
  }
  CHECK(reminders == 9 && lost == 1);
  CHECK(l.onFrame(0, frame(1, true, 1, false, 0), 60, 1200000) == EV_NEEDS);  // back in range, still waiting

  Tracker once;  // reminders off
  once.onFrame(0, frame(1, true, 1, false, 0), 0, 0);
  CHECK(once.tick(0, 300000) == 0);
}

struct Run { uint32_t ms = 0, buzz = 0, motor = 0, light = 0; int pulses = 0; bool both = false; };
static Run play(Show s, const Config &c, bool muted) {
  Player p;
  Run r;
  p.play(s, c, muted, 1000);
  bool wasMotor = false;
  for (uint32_t t = 1000; t < 200000; t += 10) {
    Output o = p.at(c, muted, t);
    if (p.showing() == SHOW_NONE) break;
    r.ms += 10;
    r.buzz += o.hz ? 10 : 0;
    r.motor += o.motor ? 10 : 0;
    r.light += o.level ? 10 : 0;
    r.pulses += o.motor && !wasMotor;
    r.both |= o.hz && o.motor;
    CHECK(o.level <= 1000);
    wasMotor = o.motor;
  }
  return r;
}

static void testPlayer() {
  Config c;
  configDefaults(c);
  for (int tune = 0; tune < TUNE_COUNT; tune++) for (int rep = 1; rep <= 5; rep++) for (int muted = 0; muted < 2; muted++) {
    for (Show s : {SHOW_DONE, SHOW_NEEDS}) {
      AlertStyle &st = s == SHOW_DONE ? c.done : c.needs;
      st.sound = tune;
      st.repeat = rep;
      Run r = play(s, c, muted);
      CHECK(!r.both);                                                // never buzzer and motor together
      CHECK(r.pulses == rep * (s == SHOW_NEEDS ? 2 : 1));             // vibration also when muted
      CHECK((r.buzz > 0) == (!muted && tune != TUNE_NONE));
      CHECK(r.light >= st.duration * 1000u - 50 && r.light <= st.duration * 1000u);
    }
  }
  for (int s = SHOW_HELLO; s < SHOW_DONE; s++) {                     // short glows: light only
    Run r = play((Show)s, c, false);
    CHECK(r.buzz == 0 && r.motor == 0 && r.light > 0 && r.ms <= 2000);
  }
  CHECK(!play(SHOW_SELFTEST, c, false).both);
  for (int i = 0; i < TUNE_COUNT; i++) CHECK(tuneMs(i) <= 1500);

  configDefaults(c);
  Player p;
  p.play(SHOW_DONE, c, false, 0);
  p.play(SHOW_NEEDS, c, false, 100);           // more important: takes over
  CHECK(p.showing() == SHOW_NEEDS);
  p.play(SHOW_LOW, c, false, 200);             // less important: waits
  CHECK(p.showing() == SHOW_NEEDS);
  CHECK(p.at(c, false, 150).hz && !p.at(c, true, 150).hz);  // the switch silences a playing sound
  p.stop(SHOW_NEEDS);
  p.at(c, false, 300);
  CHECK(p.showing() == SHOW_DONE);             // the done that was cut short plays again
  p.at(c, false, 20000);
  p.at(c, false, 20010);
  CHECK(p.showing() == SHOW_LOW);

  // The same alert again: after its sound it starts over at once, during its sound it follows after it.
  configDefaults(c);
  c.needs.duration = 30;
  Player q;
  q.play(SHOW_NEEDS, c, false, 0);
  CHECK(!q.at(c, false, 20000).hz && q.showing() == SHOW_NEEDS);  // only the light is left
  q.play(SHOW_NEEDS, c, false, 20000);
  CHECK(q.at(c, false, 20010).hz);
  q.play(SHOW_NEEDS, c, false, 20020);
  CHECK(q.at(c, false, 49990).level);
  CHECK(q.at(c, false, 50000).hz && q.showing() == SHOW_NEEDS);   // no gap
  q.at(c, false, 80000);
  CHECK(q.showing() == SHOW_NONE);
  q.play(SHOW_DONE, c, false, 90000);
  q.play(SHOW_DONE, c, false, 90010);
  q.stop(SHOW_DONE);
  q.at(c, false, 90020);
  CHECK(q.showing() == SHOW_NONE);              // stop also ends the one that waits
}

static void testUsbLimits() {
  for (int r = 0; r <= 6400; r += 400) for (int g = 0; r + g <= 6400; g += 400) for (int b = 0; r + g + b <= 6400; b += 400) {
    uint16_t s[3] = {(uint16_t)r, (uint16_t)g, (uint16_t)b};
    ledForUsb(s);
    int sum = s[0] + s[1] + s[2];
    CHECK(sum >= LED_USB_MIN - 3 && sum <= LED_ON_MAX);
    if (r + g + b) CHECK(!s[0] == !r && !s[1] == !g && !s[2] == !b);  // the same colour
  }
  Governor good;                                // a strong supply: up to what was asked for
  uint16_t v = 0;
  for (int i = 0; i < 100; i++) { uint16_t n = good.next(500, 10, false); CHECK(n >= v && n <= 500 && n - v <= 10); v = n; }
  CHECK(v == 500 && good.next(200, 10, false) == 200);
  Governor weak;                                // drops out above 150: settles below, tries it once
  int dips = 0;
  for (int i = 0; i < 1000; i++) { bool d = weak.level > 150; dips += d; v = weak.next(500, 10, d); }
  CHECK(dips == 1 && v <= 150 && v >= 100);
  Governor hopeless;
  for (int i = 0; i < 100; i++) v = hopeless.next(500, 10, true);
  CHECK(v == 10);
  Governor again;                               // after a restart in the middle of an alert
  again.restarted(300);
  for (int i = 0; i < 100; i++) v = again.next(500, 10, false);
  CHECK(v == 150);
  again.restarted(5);
  CHECK(again.ceiling == 10);
}

static void testLimits() {
  uint16_t d[3];
  for (uint32_t color : {0xFFFFFFu, 0xFF0000u, 0x00FF30u, 0xFF6A00u, 0x010101u, 0x8040FFu, 0u}) {
    for (int level = 0; level <= 1000; level += 50) for (int b = 0; b <= 100; b += 5) {
      ledSteps(color, level, b, d);
      CHECK(d[0] + d[1] + d[2] <= LED_ON_MAX + 2);
    }
  }
  ledSteps(0x00FF00, 1000, 100, d);
  CHECK(d[0] == 0 && d[1] == LED_ON_MAX && d[2] == 0);
  ledSteps(0xFFFFFF, 0, 100, d);
  CHECK(d[0] + d[1] + d[2] == 0);
  for (int mv = 2700; mv <= 4200; mv += 100) CHECK((mv + 99) * motorPermille(mv) / 1000 <= 2700);
  CHECK(motorPermille(0) < 650 && motorPermille(4200) < 650);
  CHECK(buzzerPermille(100) == 500 && buzzerPermille(0) == 0 && buzzerPermille(1) > 0 && buzzerPermille(255) == 500);
}

static void testStore() {
  Config c, d;
  configDefaults(c);
  uint8_t id[4] = {1, 2, 3, 4}, key[16] = {9};
  configPair(c, id, key);
  uint32_t a[STORE_WORDS], b[STORE_WORDS], blank[STORE_WORDS], seq;
  memset(blank, 0xFF, sizeof(blank));
  CHECK(storePick(blank, blank, d, seq) == -1);
  storeEncode(c, 0xFFFFFFFF, a);
  c.volume = 5;
  storeEncode(c, 0, b);                                            // the sequence number wraps
  CHECK(storePick(a, blank, d, seq) == 0 && d.volume == 100 && d.host[0].key[0] == 9);
  CHECK(storePick(a, b, d, seq) == 1 && d.volume == 5 && seq == 0);
  b[STORE_WORDS / 2] ^= 1;                                         // power cut while saving
  CHECK(storePick(a, b, d, seq) == 0 && d.volume == 100);
  c.volume = 200;
  c.needs.sound = 99;
  c.every = 3;
  storeEncode(c, 1, a);
  CHECK(storeDecode(a, d, seq) && d.volume == 100 && d.needs.sound < TUNE_COUNT && d.every == 15);
}

static App app;
static std::string run(const char *cmd, uint32_t now = 1000) {
  static char mem[4096];
  Buf out(mem, sizeof(mem));
  char line[256];
  snprintf(line, sizeof(line), "%s", cmd);
  runCommand(app, line, out, now);
  CHECK(!out.overflow && out.len > 0);
  return mem;
}

static bool balanced(const std::string &s) {
  int depth = 0;
  bool str = false;
  for (size_t i = 0; i < s.size(); i++) {
    if (str) { if (s[i] == '\\') i++; else if (s[i] == '"') str = false; continue; }
    if (s[i] == '"') str = true;
    if (s[i] == '{' || s[i] == '[') depth++;
    if (s[i] == '}' || s[i] == ']') depth--;
  }
  return depth == 0 && !str;
}

static void testCommands(const char *schemaFile) {
  configDefaults(app.cfg);
  app.facts.serial = "HP0011223344556677";
  const char *KEY = "000102030405060708090a0b0c0d0e0f";
  CHECK(run("HELLO").find("\"board\":\"hnp-01\"") != std::string::npos);
  CHECK(run("SET needs.color #112233") == "OK" && run("GET needs.color") == "{\"needs.color\":\"#112233\"}");
  CHECK(app.dirty && app.saveAt == 3000);
  for (const char *bad : {"SET volume 101", "SET volume", "SET volume 5 5", "SET needs.every 5", "SET done.duration 0",
                          "SET done.sound loud", "SET nope 1", "GET nope", "GET", "", "PAIR 01020304", "PAIR 0102030 00",
                          "TEST selftest", "TEST none", "UNPAIR 01020304", "HELLO there"}) {
    CHECK(run(bad).compare(0, 4, "ERR ") == 0);
  }
  CHECK(app.cfg.volume == 100);
  char line[80];
  for (int i = 0; i < 5; i++) {
    snprintf(line, sizeof(line), "PAIR 0000000%d %s", i, KEY);
    CHECK((run(line) == "OK") == (i < 4));
  }
  snprintf(line, sizeof(line), "PAIR 00000002 %s", KEY);
  CHECK(run(line) == "OK");  // again: replaces
  CHECK(run("SET volume 40") == "OK" && run("RESET") == "OK");
  CHECK(app.cfg.volume == 100 && configHostCount(app.cfg) == 4);  // settings back, pairings kept
  std::string st = run("STATUS");
  CHECK(balanced(st) && st.find("00000003") != std::string::npos);
  CHECK(st.find("0c0d0e0f") == std::string::npos && run("GET all").find("0c0d0e0f") == std::string::npos);  // no keys out

  // Removing the computer that is waiting ends its alert.
  app.tracker.onFrame(1, frame(1, true, 1, false, 0), 60, 1000);
  app.player.play(SHOW_NEEDS, app.cfg, false, 1000);
  CHECK(run("UNPAIR 00000001") == "OK" && app.player.showing() == SHOW_NONE);
  CHECK(run("UNPAIR all") == "OK" && configHostCount(app.cfg) == 0);
  CHECK(run("TEST done") == "OK" && app.player.showing() == SHOW_DONE);
  std::string schema = run("SCHEMA");
  CHECK(balanced(schema) && balanced(run("GET all")) && balanced(run("SELFTEST")));
  if (schemaFile) {
    if (FILE *f = fopen(schemaFile, "wb")) { fputs(schema.c_str(), f); fclose(f); }
  }
}

int main(int argc, char **argv) {
  testAes();
  testFrame();
  testPacket();
  testEngine();
  testPlayer();
  testUsbLimits();
  testLimits();
  testStore();
  testCommands(argc > 1 ? argv[1] : nullptr);
  printf("%d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}
