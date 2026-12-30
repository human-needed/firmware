# Pager firmware (HNP-01 rev K, nRF52820)

The key-fob version of the puck: it listens for the computer's Bluetooth broadcast every 2 s and beeps, vibrates and glows when an agent is done or needs you. Broadcast and USB commands: [docs/pager-protocol.md](../docs/pager-protocol.md), **a proposal**.

**Never run on a real board yet.** See the list at the end.

## Build and test

```powershell
python pager/build.py          # build/pager/humanneeded-hnp-01-X.Y.Z.hex
python pager/build.py --test   # unit tests on this PC (needs g++)
```

The first build fetches TinyUSB, Nordic's nrfx and CMSIS 6 at pinned commits into `build/pager/deps`. It needs git and an Arm GCC with Cortex-M4 libraries: on the PATH, in `ARM_GCC`, or from an Arduino nRF52 board package.

`pager/test/emulate.py` runs the finished image in a processor emulator with a pretend radio, battery and serial port (15 s; its first lines say what to install).

| File | What |
|---|---|
| `src/air.*` | Finds and decrypts our 16 bytes |
| `src/alerts.*` | When to alert, remind and give up; light, tune and motor over time; current limits |
| `src/pager_settings.*`, `src/commands.*` | Settings, paired computers, USB commands |
| `src/hw.*`, `src/usb.c`, `src/main.cpp` | The chip and the main loop |
| `tools/pager-bench.ps1` | Pairs a pager and sends broadcasts from a Windows PC, until the app can |

`Buf`, `LineReader`, the parsers and the CRC come unchanged from the puck (`humanneeded/core.cpp`).

## The image

One hex with the program and the chip settings: REGOUT0 = 3.0 V, APPROTECT open (so the jig can always flash again), reset pin on. At boot the firmware sets the first two itself if they are missing. Settings live in the last two 4 KB pages; a full flash in the jig erases them, pairings included.

The version is `PAGER_FW_VERSION` in `src/version.h`, separate from the puck's.

**Releasing (only when the user says so, after a test on a real board):** PagerFlasher takes the newest normal release that has this file. Use its own tag, and `--latest=false` so the puck's release stays "Latest":

```powershell
gh release create pager-v0.0.3 build/pager/humanneeded-hnp-01-0.0.3.hex --repo human-needed/firmware --title "Pager firmware 0.0.3" --latest=false
```

## Rules in the code that protect the hardware

- **In the jig every output stays off.** The jig feeds the battery rail through the buzzer's coil, so switching the buzzer on would short the programmer's 3.3 V. The chip knows: it runs in normal voltage mode there, and in high voltage mode on a battery.
- Buzzer and motor are never on together, and only one LED colour is on at any moment.
- **On USB power it must work without a battery.** Then everything runs from the charger chip: 67 mA at most, about 9 µF behind it, and it stops for some milliseconds when less than ~7 mA is drawn. So on USB:
  - a white light stays on, to keep the charger awake;
  - the comparator switches motor or buzzer off below 3.28 V and on again above 3.56 V, in hardware, many times a millisecond. So they get all the current there is, and the supply never collapses;
  - once the supply has sagged, the light goes out while they run. The motor (40 Ω) needs up to 2.3 V to start, which is 58 mA;
  - if the pager restarts in the middle of an alert anyway, it starts at half level and works its way up again.
- The motor's share is set from the battery reading, so it gets 2.7 V at most.
- Below 3.2 V the pager stops listening and alerting until it is charged; only the red glow is left. The highest of three readings counts, and no reading at all changes nothing.

## Short glows

| Glow | Means |
|---|---|
| White, once | Switched on |
| White, steady | On USB power (also hides the two glows below) |
| White, soft, every 30 s | Charging |
| White, twice | Charged |
| Red, twice, every 10 min | Battery low (below about 3.5 V) |
| Blue, twice | Paired |
| Violet, once, long | Lost touch with the computer that needed you |

## First board: flash and test

No battery needed.

1. Put the board in the jig and flash it with PagerFlasher (it finds the release by itself), or `python flash.py <path>\humanneeded-hnp-01-0.0.3.hex`. Expect `PASS`, `mainregstatus=normal` and `approtect=FFFFFF5A`. The board stays dark and silent in the jig: that is right.
2. Take it out and plug it into a **PC** with USB-C. White light, then once, by itself, one part at a time: red, green, blue, motor (2 s), buzzer (2 s). If one is missing, see "Motor or buzzer silent or weak". A COM port appears, say COM7. All following commands run in `pager/tools`.
3. `.\pager-bench.ps1 usb COM7 STATUS`. Check `"jig":false`, and `packets` going up between two calls (the radio hears Bluetooth; before 0.0.3 it hardly counted until paired). `SELFTEST` instead of `STATUS` repeats the test of step 2.
4. Slide the mute switch and ask again. **Towards USB-C must say `"muted":true`.** If it is the wrong way round, change `MUTE_LEVEL` in `src/hw.h`.
5. `.\pager-bench.ps1 pair COM7`.
6. Move the cable to the power bank: the white light must come on and stay on. Then on the PC `.\pager-bench.ps1 done` and `.\pager-bench.ps1 needs`. Press Enter to clear it.
7. **If the light goes out after a while, the power bank has switched itself off:** the pager draws only about 15-25 mA, and many power banks stop below about 50-100 mA. Use one with a low-current mode, or a USB wall charger.
8. Flash it in the jig a second time, to prove that it isn't locked.

## Motor or buzzer silent or weak

`.\pager-bench.ps1 hardware COM7` (0.0.3 or newer) runs the self-test and reports. Each part runs alone, with the light out, as strongly as the supply allows. No current: solder joint, part or transistor. Current, but no movement or sound: the supply is too weak, try with the battery; if it is still dead then, the part is broken.

## Not tested on a real board

- **Start-up on the battery** (high voltage mode, 3.0 V supply, DC/DC) and the crystal.
- **USB without a battery.** 0.0.1 was tried on a board: light fine, motor dead, buzzer very quiet. Its limiter went down at every dip and never up again. 0.0.3 replaces it, and has only run in a simulation of the circuit (`emulate.py supply_loop`): motor 2.45 V or more, buzzer at more than half of its rated current. The charger's 67 mA varies from chip to chip, so a motor may still not start without a battery. A capacitor doesn't help the motor: 0.3 s of it is far more than one can hold.
- **Radio:** reception, range, pocket, both the Windows and the Mac packet.
- **USB:** that a PC sees the port, charging, plugging and unplugging while it listens. Nordic erratum 223 (USB may act up after a reset) has no workaround in TinyUSB; Nordic never reproduced it.
- **Battery reading:** the chip has no ADC. Its comparator is ±5 %, and Nordic gives no settling time.
- **Mute direction**, read from the board layout.
- **Sleep current and battery life.** Estimate: listening 130 ms every 2 s averages 0.3–0.4 mA, so 2–3 weeks on 150 mAh. The board notes assumed 250 ms (about 10 days); 130 ms still covers one Windows packet per check. Both are settings, so this can be tuned without a new image.
- **Loudness, motor feel, colours, LED flicker.**
- **Flashing:** that probe-rs writes the chip settings, and flashing a second time.
