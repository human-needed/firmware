# Pager protocol: PROPOSAL

Status: **proposal by PAGER-FW, for the top PM to accept, change or refuse.** The firmware in `pager/` implements it, so it can be tried on a board. Nothing in the app does yet.

Two interfaces: `hn-air/1`, what the computer broadcasts over Bluetooth, and `pager-usb/1`, the commands over the USB-C cable.

## 1. `hn-air/1`: the broadcast

The computer sends a normal Bluetooth LE advertisement (legacy, 1 Mbit) with 16 bytes in it. The pager only listens: it never answers, connects or sends.

### The 16 bytes

| Byte | What |
|---|---|
| 0 | Version, `1` |
| 1 | Flags. Bit 0 `needs`: an agent needs the user now. Bit 1 `done`: a task finished within the last 30 s. Other bits 0 |
| 2–5 | Counter, little-endian. Goes up on every change |
| 6 | `needs_seq`: +1 each time another agent starts to need the user. Wraps at 255 |
| 7 | `done_seq`: +1 on every done. Wraps at 255 |
| 8–9 | 0 (reserved, ignored by the pager) |
| 10–15 | 0 (checked by the pager) |

These bytes are encrypted as one block: AES-128 ECB, no padding, with the computer's key (section 2, `PAIR`). A stranger can't read or forge the message: the pager only accepts a block that decrypts to version 1 and six zeros.

**Counter:** `max(last + 1, Unix time in seconds)`, stored by the app. The pager ignores a lower counter than the last one it heard from that computer, so a recording can't be played back later.

**Test vector:** key `000102030405060708090a0b0c0d0e0f`, needs = 1, done = 0, counter `0x01020304`, needs_seq 7, done_seq 9 → `96a80f7c3ebc846578de438b84f62a7e`.

### Where they go

| Computer | Field | Why |
|---|---|---|
| Windows | Manufacturer data (type `0xFF`), company `0xFFFF`, then bytes 0–15 | What the bench tests used |
| Mac | One 128-bit service UUID. Bytes 0–15 are in on-air order, which is the UUID's **reverse**: byte 0 is the last byte of the written UUID | macOS drops manufacturer data (Mac test, 2026-12-02) |

The pager accepts both.

### When to send

| Situation | Broadcast |
|---|---|
| An agent needs the user | `needs` = 1, for as long as it does |
| Another agent starts to need the user | Same, with a new `needs_seq` and counter |
| No agent needs the user any more, or cleared in the app, or the app closes | `needs` = 0 for 30 s |
| Done | `done` = 1 and a new `done_seq`, for 30 s. If `needs` is also 1, both |
| Nothing going on | Nothing |

One broadcast serves every pager paired with that computer, because the key belongs to the computer.

30 s is about 15 of the pager's checks. Windows sends about every 105 ms, so nearly every check catches one. A Mac menu-bar app sends about every 215 ms, so about 6 in 10 do.

### What the pager does

- **Done:** sound, one vibration, a short glow, once per `done_seq`.
- **Needs you:** sound, two short vibrations, a glow. Again when `needs_seq` changes, and every minute (setting) until `needs` is 0.
- **Not heard for 10 minutes** while needed: it stops, with one dim violet glow. Heard again and still needed: it alerts again.
- **Several computers** (up to 4): it reminds until none of them needs the user.
- **Mute switch:** no sound. Vibration and glow stay.

## 2. `pager-usb/1`: the cable

Same line rules as the puck's `hn-usb/2`: USB serial, ASCII lines ending in `\n`, at most 1024 bytes, one reply line per command: `OK`, `ERR <reason>` or JSON. The pager sends no unsolicited lines today; hosts should skip lines starting with `!`, and discard what is already there after opening the port (up to 64 bytes of an earlier, unread reply).

| Command | Reply | Notes |
|---|---|---|
| `HELLO` | `{"name":"HumanNeeded Pager","fw":"0.0.3","board":"hnp-01","serial":"HP…","proto":1}` | |
| `PAIR <id> <key>` | `OK` / `ERR full …` | `id`: 8 hex, names the computer. `key`: 32 hex, random, made by the app and the same for all its pagers. The same id again replaces the key. Two blue glows |
| `UNPAIR <id\|all>` | `OK` / `ERR not paired` | |
| `GET <key\|all>`, `SET <key> <value>` | JSON, `OK` / `ERR …` | Saved 2 s after the last change |
| `SCHEMA` | JSON | The settings form, same layout as the puck's |
| `RESET` | `OK` | Settings to defaults. Paired computers stay |
| `TEST <needs\|done\|paired\|lost\|low\|charging\|full\|hello>` | `OK` | Preview |
| `STATUS` | JSON | Battery, mute, paired computers (when last heard, signal), radio counters. Never shows a key |
| `SELFTEST` | The `STATUS` JSON | Then one part at a time, muted or not: red, green, blue (1.5 s each), motor (2 s), buzzer (2 s). The result is in the next `STATUS` |
| `FORCE <motor\|buzzer>` | `OK` / `ERR …` | Only this part, 3 s, measured like `SELFTEST`. Not for the app |
| `REBOOT` | `OK` | |

In `STATUS`, for USB power:

- `supply`: `mv` while nothing plays; `tight`: it sagged under the motor or buzzer, so there is no good battery; `limit`: 1000, or less after a restart in the middle of an alert.
- `motor`, `buzzer`: the last `SELFTEST` or `FORCE`. `us`: after how long full current made the supply sag (1000 = never, 0 = not measured). `want`, `got`: how much of the time it should be switched on and really was, in 1/1000. `dipped`: the supply sagged and held it back.

| Setting | Values | Default |
|---|---|---|
| `brightness`, `volume` | 0–100 | 80, 100 |
| `needs.color`, `done.color` | `#RRGGBB` | `#FF6A00`, `#00FF30` |
| `needs.duration`, `done.duration` | 1–30 s of glow | 5, 3 |
| `needs.sound`, `done.sound` | none, beeps, bright, call, chime, rising, doorbell, fanfare, alarm | call, bright |
| `needs.repeat`, `done.repeat` | 1–5 times per alert | 2, 1 |
| `needs.every` | 0 (never) or 15–3600 s between reminders | 60 |
| `check_ms`, `listen_ms` | 500–10000, 20–500. For bench tests, not in `SCHEMA` | 2000, 130 |

## 3. Decisions for the PM

1. **Accept the broadcast and the commands**, or say what to change. The app then needs: pairing over USB, the broadcast, and a stored key and counter.
2. **USB id.** The firmware uses pid.codes' shared test id (`1209:0001`), which may not ship. It has to differ from the puck's so that the app doesn't open a pager as a puck.
3. **Company id `0xFFFF`** on Windows is reserved for tests and may not ship either. A real one comes with Bluetooth SIG membership, which touches the user's "no Bluetooth fee for now" decision. Not tested: whether Windows lets an app send a service UUID instead, as on the Mac.
4. **Firmware updates over USB-C** don't exist: a pager can only be flashed in the jig. Pagers for sale need a bootloader first.

## 4. Known limits

- A listener nearby can tell that a broadcast is sent and when it changes, but not what it says.
- A recording of the newest message works until the pager hears a newer one. Counters are kept in memory, so after the pager restarts one older recording could set it off once.
