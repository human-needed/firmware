// SPDX-License-Identifier: FSL-1.1-ALv2
#include "commands.h"
#include "version.h"
#include <initializer_list>

static char *word(char *&s) {
  while (*s == ' ') s++;
  char *start = s;
  while (*s && *s != ' ') s++;
  if (*s) *s++ = 0;
  return start;
}

static void changed(App &app, uint32_t now) {
  app.dirty = true;
  app.saveAt = now + SAVE_DELAY_MS;
}

static const char *yes(bool b) { return b ? "true" : "false"; }

static void status(const App &app, Buf &out, uint32_t now) {
  const Facts &f = app.facts;
  out.addf("{\"proto\":%d,\"shown\":\"%s\",\"muted\":%s,\"mute_pin\":%d,\"battery_mv\":%u,\"low\":%s,\"charging\":%s,\"usb\":%s,\"jig\":%s",
           PAGER_PROTO, SHOW_NAMES[app.player.showing()], yes(f.muted), f.mutePin, f.batteryMv, yes(f.low),
           yes(f.charging), yes(f.usb), yes(f.jig));
  out.addf(",\"supply\":{\"mv\":%u,\"tight\":%s,\"limit\":%u}", f.supplyMv, yes(f.tight), f.limit);
  for (const PartTest *p : {&f.motor, &f.buzzer})
    out.addf(",\"%s\":{\"us\":%u,\"want\":%u,\"got\":%u,\"dipped\":%s}", p == &f.motor ? "motor" : "buzzer", p->us, p->want, p->got, yes(p->dipped));
  out.addf(",\"reset\":%lu,\"saved\":%s,\"radio\":{\"checks\":%lu,\"packets\":%lu,\"frames\":%lu,\"stale\":%lu},\"hosts\":[",
           (unsigned long)app.resetReason, yes(!app.dirty), (unsigned long)f.checks, (unsigned long)f.packets,
           (unsigned long)f.frames, (unsigned long)f.stale);
  bool first = true;
  for (int i = 0; i < MAX_HOSTS; i++) {
    const Host &h = app.cfg.host[i];
    if (!h.used) continue;
    const Tracker::Seen &s = app.tracker.seen[i];
    out.addf("%s{\"id\":\"%02x%02x%02x%02x\",\"heard_s\":%ld,\"needs\":%s,\"rssi\":%d}", first ? "" : ",",
             h.id[0], h.id[1], h.id[2], h.id[3], s.known ? (long)((now - s.heardMs) / 1000) : -1L, yes(s.needs),
             s.known ? f.rssi[i] : 0);
    first = false;
  }
  out.add("]}");
}

void runCommand(App &app, char *line, Buf &out, uint32_t now) {
  char *rest = line;
  char *cmd = word(rest), *a = word(rest), *b = word(rest);
  bool extra = *word(rest);
  auto is = [&](const char *name, int args) {
    return !strcasecmp(cmd, name) && !extra && (args > 0) == (*a != 0) && (args > 1) == (*b != 0);
  };

  if (is("HELLO", 0)) {
    out.addf("{\"name\":\"HumanNeeded Pager\",\"fw\":\"%s\",\"board\":\"%s\",\"serial\":\"%s\",\"proto\":%d}",
             PAGER_FW_VERSION, PAGER_BOARD_ID, app.facts.serial, PAGER_PROTO);
  } else if (is("STATUS", 0)) {
    status(app, out, now);
  } else if (is("SCHEMA", 0)) {
    configSchema(out);
  } else if (is("GET", 1)) {
    size_t start = out.len;
    if (!configGetJson(app.cfg, a, out)) { out.len = start; out.add("ERR unknown key"); }
  } else if (is("SET", 2)) {
    if (configSet(app.cfg, a, b)) { changed(app, now); out.add("OK"); }
    else out.add("ERR bad key or value");
  } else if (is("RESET", 0)) {
    configResetSettings(app.cfg);
    changed(app, now);
    out.add("OK");
  } else if (is("PAIR", 2)) {
    uint8_t id[4], key[16];
    if (!parseHex(a, id, 4) || !parseHex(b, key, 16)) { out.add("ERR usage: PAIR <8 hex id> <32 hex key>"); return; }
    int slot = configPair(app.cfg, id, key);
    if (slot < 0) { out.addf("ERR full (%d computers); UNPAIR one first", MAX_HOSTS); return; }
    if (app.tracker.forget(slot) & EV_CLEAR) app.player.stop(SHOW_NEEDS);
    changed(app, now);
    app.player.play(SHOW_PAIRED, app.cfg, app.facts.muted, now);
    out.add("OK");
  } else if (is("UNPAIR", 1)) {
    uint8_t id[4];
    bool all = !strcasecmp(a, "all");
    if (!all && !parseHex(a, id, 4)) { out.add("ERR usage: UNPAIR <8 hex id|all>"); return; }
    bool found = all;
    for (int i = 0; i < MAX_HOSTS; i++) {
      Host &h = app.cfg.host[i];
      if (!h.used || (!all && memcmp(h.id, id, 4))) continue;
      memset(&h, 0, sizeof(h));
      if (app.tracker.forget(i) & EV_CLEAR) app.player.stop(SHOW_NEEDS);
      found = true;
    }
    if (!found) { out.add("ERR not paired"); return; }
    changed(app, now);
    out.add("OK");
  } else if (is("TEST", 1)) {
    int s = parseShow(a);
    if (s < 0) { out.add("ERR usage: TEST <needs|done|paired|lost|low|charging|full|hello>"); return; }
    app.player.play((Show)s, app.cfg, app.facts.muted, now);
    out.add("OK");
  } else if (is("SELFTEST", 0)) {
    status(app, out, now);
    app.player.play(SHOW_SELFTEST, app.cfg, app.facts.muted, now);
  } else if (is("FORCE", 1)) {
    int part = !strcasecmp(a, "motor") ? FORCE_MOTOR : !strcasecmp(a, "buzzer") ? FORCE_BUZZER : 0;
    if (!part) { out.add("ERR usage: FORCE <motor|buzzer>"); return; }
    if (app.facts.jig) { out.add("ERR not in the jig"); return; }
    app.force = part;
    app.forceEnd = now + 3000;
    out.add("OK");
  } else if (is("REBOOT", 0)) {
    app.reboot = true;
    out.add("OK");
  } else {
    out.add("ERR unknown command");
  }
}
