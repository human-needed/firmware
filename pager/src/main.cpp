// SPDX-License-Identifier: FSL-1.1-ALv2
// HumanNeeded pager v1 (board HNP-01 rev K, nRF52820). Everything runs in one loop that sleeps in
// between: listen for a moment every 2 s, act on what was heard, answer USB, play alerts.
#include "commands.h"
#include "hw.h"
#include "nrf.h"
extern "C" {
#include "tusb.h"
}

#define FRAME_MS          10      // light, sound and motor are updated this often during an alert
#define BATTERY_EVERY_MS  60000
#define LOW_GLOW_EVERY_MS 600000  // low battery: two short red glows, every 10 min
#define CHARGE_GLOW_EVERY_MS 30000
#define FULL_AFTER_MS     3000    // the charger has said "done" for this long
#define LOW_MV            3500    // about 10 % left
#define LOW_OVER_MV       3700
#define EMPTY_MV          3200    // stop listening, so the cell is not run flat
#define EMPTY_OVER_MV     3400
#define REPLY_TIMEOUT_MS  400

static App app;

// ---- Listening ----

static bool listening = false;
static uint32_t nextCheck, listenEnd;
static uint8_t heardMask;  // computers heard in this window
static int channel = 37;
static bool empty = false;
static uint32_t nextBattery;

static uint8_t pairedMask() {
  uint8_t m = 0;
  for (int i = 0; i < MAX_HOSTS; i++) if (app.cfg.host[i].used) m |= 1 << i;
  return m;
}

static void onEvents(int ev, uint32_t now) {
  if (empty) return;
  if (ev & EV_CLEAR) app.player.stop(SHOW_NEEDS);
  if (ev & EV_LOST) { app.player.stop(SHOW_NEEDS); app.player.play(SHOW_LOST, app.cfg, app.facts.muted, now); }
  if (ev & EV_NEEDS) app.player.play(SHOW_NEEDS, app.cfg, app.facts.muted, now);
  if (ev & EV_DONE) app.player.play(SHOW_DONE, app.cfg, app.facts.muted, now);
  if (ev & EV_STALE) app.facts.stale++;
}

static void readBattery(uint32_t now) {
  Facts &f = app.facts;
  if (f.jig) return;
  nextBattery = now + BATTERY_EVERY_MS;
  // One dip must not switch the pager off: the highest of three counts.
  uint16_t mv = 0;
  for (int i = 0; i < 3; i++) { uint16_t v = hwBatteryMv(); if (v > mv) mv = v; }
  f.batteryMv = mv;
  if (hwUsbPower()) { f.low = empty = false; return; }
  if (!mv) return;  // no answer: nothing is known, so nothing changes
  f.low = f.batteryMv < (f.low ? LOW_OVER_MV : LOW_MV);
  empty = f.batteryMv < (empty ? EMPTY_OVER_MV : EMPTY_MV);
  if (empty) { app.player.stop(SHOW_NEEDS); app.player.stop(SHOW_DONE); }  // the red glow still shows
}

static bool showing();

static void listenTask(uint32_t now) {
  uint8_t paired = pairedMask();
  Heard h;
  while (radioNext(h)) {
    for (int i = 0; i < MAX_HOSTS; i++) {
      AirFrame f;
      if (!app.cfg.host[i].used || !airOpen(app.cfg.host[i].key, h.payload, f)) continue;
      app.facts.frames++;
      app.facts.rssi[i] = h.rssi;
      heardMask |= 1 << i;
      onEvents(app.tracker.onFrame(i, f, app.cfg.every, now), now);
      break;
    }
  }
  if (listening) {
    // Done early once every paired computer was heard.
    if (timeReached(now, listenEnd) || (paired ? (heardMask & paired) == paired : !app.facts.usb)) {
      radioStop();
      listening = false;
      app.facts.packets = radioPackets();
    }
    return;
  }
  if (!timeReached(now, nextCheck)) return;
  nextCheck = now + app.cfg.checkMs;
  bool batteryDue = timeReached(now, nextBattery) && !showing();
  // With USB power it also listens unpaired, so STATUS can show that the radio works.
  bool listen = (paired || app.facts.usb) && !empty;
  if (!listen && !batteryDue) return;
  if (!radioStart(channel)) return;
  if (batteryDue) readBattery(now);
  if (!listen || empty) { radioStop(); return; }
  channel = channel == 39 ? 37 : channel + 1;
  heardMask = 0;
  listening = true;
  listenEnd = ms() + app.cfg.listenMs;
  app.facts.checks++;
}

// ---- Power and the short glows ----

static void powerTask(uint32_t now) {
  Facts &f = app.facts;
  static bool charged = false, sawCharging = false;
  static uint32_t chargeGlow = 0, lowGlow = 0, lastCharging = 0;
  auto glow = [&](Show s) { app.player.play(s, app.cfg, f.muted, now); };

  bool usb = hwUsbPower();
  if (usb != f.usb) {
    f.usb = usb;
    charged = sawCharging = false;
    chargeGlow = now;
    nextBattery = now;
    if (usb) f.low = empty = false;
  }
  f.charging = hwCharging();
  if (usb && !showing() && !f.jig) f.supplyMv = hwSupplyMv();  // the guard uses the same comparator
  if (f.charging) {
    sawCharging = true;
    charged = false;
    lastCharging = now;
    if (timeReached(now, chargeGlow)) { glow(SHOW_CHARGING); chargeGlow = now + CHARGE_GLOW_EVERY_MS; }
  } else if (usb && sawCharging && !charged && now - lastCharging >= FULL_AFTER_MS) {
    charged = true;
    glow(SHOW_FULL);
  }
  static bool wasLow = false;
  if (f.low && (!wasLow || timeReached(now, lowGlow))) { glow(SHOW_LOW); lowGlow = now + LOW_GLOW_EVERY_MS; }
  wasLow = f.low;
}

// ---- USB ----

static char replyMem[4096];
static Buf reply(replyMem, sizeof(replyMem));
static size_t replySent = 0;
static uint32_t replySince = 0;

static bool replyPending() { return replySent < reply.len; }

static void usbTask(uint32_t now) {
  static LineReader reader;
  static bool open = false;
  tud_task();
  if (!tud_cdc_connected()) {
    if (open) tud_cdc_write_clear();  // the next program to open the port must not get the rest of this reply
    open = false;
    reply.clear();
    replySent = 0;
    if (!tud_mounted()) reader = LineReader();
  } else {
    open = true;
  }
  if (replyPending()) {
    replySent += tud_cdc_write(reply.p + replySent, reply.len - replySent);
    tud_cdc_write_flush();
    if (replyPending() && now - replySince > REPLY_TIMEOUT_MS) {  // nobody reads: drop it, but end the line
      tud_cdc_write_clear();
      tud_cdc_write_char('\n');
      reply.clear();
      replySent = 0;
    }
    return;  // one command at a time
  }
  reader.tick(now);
  while (!replyPending() && tud_cdc_available()) {
    LineEvent ev = reader.feed((char)tud_cdc_read_char(), now);
    if (ev == LINE_NONE || (ev == LINE_READY && !reader.buf[0])) continue;
    reply.clear();
    replySent = 0;
    if (ev == LINE_TOO_LONG) reply.add("ERR line too long");
    else runCommand(app, reader.buf, reply, now);
    reply.addc('\n');
    replySince = now;
  }
}

// ---- Settings ----

static uint32_t storeSeq = 0;
static int storeAt = -1;
static uint8_t storeFailed = 0;  // tries in a row

static void saveTask(uint32_t now) {
  // Erasing stops the processor for a moment: not in the middle of an alert or a listening window.
  if (!app.dirty || listening || showing() || (!app.reboot && !timeReached(now, app.saveAt))) return;
  uint32_t words[STORE_WORDS];
  storeEncode(app.cfg, storeSeq + 1, words);
  int page = storeAt == 0 ? 1 : 0;
  hwFeedWatchdog();
  storeWrite(page, words, STORE_WORDS);
  if (memcmp(storePage(page), words, sizeof(words))) {
    // The old record is still there. STATUS keeps saying "saved":false; try again, ever less often.
    if (storeFailed < 12) storeFailed++;
    app.saveAt = now + (1000UL << storeFailed);
    return;
  }
  app.dirty = false;
  storeFailed = 0;
  storeAt = page;
  storeSeq++;
}

static bool guardOn = false;

static void silent() {
  motorSet(0);
  buzzerSet(0, 0);
  hwGuard(guardOn = false);
}

static bool showing() { return app.player.showing() || app.force; }

// Self-test and FORCE: how much current does the part draw, and how much of the time could it be on?
static void measure(const Output &o) {
  static PartTest *part = nullptr;
  static uint32_t on, looks;
  PartTest *now = !o.test ? nullptr : o.motor ? &app.facts.motor : &app.facts.buzzer;
  if (now != part) {
    part = now;
    on = looks = 0;
    if (!part) return;
    silent();
    *part = PartTest();
    if (app.facts.usb) part->us = hwLoadTest(o.motor ? PIN_MOTOR : PIN_BUZZER);
  } else if (part) {  // what the last frame switched on has settled by now
    on += hwOnShare(o.motor);
    looks += SHARE_LOOKS;
    part->got = on * 1000 / looks;
  }
}

static void outputs(uint32_t now) {
  bool muted = app.facts.muted, usb = app.facts.usb;
  Output o = app.player.at(app.cfg, muted, now);
  if (app.force) {
    o = Output();
    if (timeReached(now, app.forceEnd)) app.force = 0;
    else {
      o.test = true;
      o.motor = app.force == FORCE_MOTOR;
      o.hz = o.motor ? 0 : 2700;
    }
  }
  if (!app.facts.jig) measure(o);
  uint16_t steps[3];
  ledSteps(o.color, o.level, app.cfg.brightness, steps);

  bool loud = o.hz || o.motor;
  if (guardOn != (usb && loud)) {
    silent();
    if (loud && usb) hwGuard(guardOn = true);
  }
  PartTest &part = o.motor ? app.facts.motor : app.facts.buzzer;
  if (!usb) app.facts.tight = false;
  else if (hwSupplyDipped()) {
    app.facts.tight = true;
    if (o.test) part.dipped = true;
  }
  uint16_t motor = app.facts.tight ? MOTOR_TIGHT : motorPermille(app.facts.batteryMv);
  uint16_t buzzer = o.test ? 500 : buzzerPermille(app.cfg.volume);
  if (KEPT->loud && !loud && KEPT->limit < 1000) KEPT->limit = KEPT->limit < 980 ? KEPT->limit + 20 : 1000;
  KEPT->loud = loud;
  app.facts.limit = KEPT->limit;
  if (o.test) part.want = o.motor ? motor : buzzer;
  else {
    motor = (uint32_t)motor * KEPT->limit / 1000;
    buzzer = (uint32_t)buzzer * KEPT->limit / 1000;
  }

  // The light keeps the charger awake, but not while something bigger does and needs the current. In a
  // test it is out from the start, unless the part draws nothing: then the charger still needs it.
  bool alone = o.test ? part.us && part.us < LOAD_NONE : app.facts.tight && (o.motor || (o.hz && buzzer >= 50));
  if (alone) steps[0] = steps[1] = steps[2] = 0;
  else if (usb) ledForUsb(steps);

  // Off before on, so buzzer and motor never overlap.
  if (!o.motor) motorSet(0);
  buzzerSet(o.hz, buzzer);
  if (o.motor) motorSet(motor);
  ledSet(steps);
}

static uint32_t sooner(uint32_t a, uint32_t b) { return timeReached(a, b) ? b : a; }

int main() {
  hwInit();
  configDefaults(app.cfg);
  storeAt = storePick(storePage(0), storePage(1), app.cfg, storeSeq);
  app.facts.serial = hwSerial();
  app.facts.jig = hwInJig();
  app.resetReason = hwResetReason();
  uint32_t now = ms();
  nextCheck = now;
  if (radioStart(37)) {  // the battery reading needs the crystal running
    readBattery(now);
    radioStop();
  }
  if (KEPT->magic != KEPT_MAGIC || KEPT->limit > 1000) KEPT->limit = 1000;
  else if (KEPT->loud && app.resetReason == 0) KEPT->limit = KEPT->limit > 100 ? KEPT->limit / 2 : 50;
  KEPT->loud = 0;
  KEPT->magic = KEPT_MAGIC;
  if (app.resetReason == 0) app.player.play(SHOW_HELLO, app.cfg, true, now);  // power-on: silent

  // The jig can't test the buzzer, so a new board tests everything at its first USB power. Saving first
  // makes sure that it happens once, whatever the supply does.
  bool isNew = storeAt < 0 && !app.facts.jig, testNow = false;

  for (;;) {
    hwFeedWatchdog();
    now = ms();
    app.facts.mutePin = hwMutePin();
    app.facts.muted = app.facts.mutePin == MUTE_LEVEL;
    powerTask(now);
    usbTask(now);
    listenTask(now);
    onEvents(app.tracker.tick(app.cfg.every, now), now);
    outputs(now);
    if (isNew && app.facts.usb) { app.dirty = testNow = true; app.saveAt = now; isNew = false; }
    if (testNow && !app.dirty) { app.player.play(SHOW_SELFTEST, app.cfg, false, now); testNow = false; }
    saveTask(now);
    if (app.reboot && (!app.dirty || storeFailed >= 3) && !replyPending() && now - replySince > 50 && !showing()) NVIC_SystemReset();

    uint32_t wake = listening ? listenEnd : nextCheck;
    if (showing()) wake = sooner(wake, now + FRAME_MS);
    if (app.reboot || replyPending()) wake = sooner(wake, now + FRAME_MS);
    wake = sooner(wake, now + (app.facts.usb ? 500 : 4000));  // the watchdog wants to be fed
    if (!tud_task_event_ready() && !(tud_cdc_available() && !replyPending())) hwSleepUntil(wake);
  }
}
