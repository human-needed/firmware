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
gh release create pager-v0.1.0 build/pager/humanneeded-hnp-01-0.1.0.hex --repo human-needed/firmware --title "Pager firmware 0.1.0" --latest=false
```

## Rules in the code that protect the hardware

- **In the jig every output stays off.** The jig feeds the battery rail through the buzzer's coil, so switching the buzzer on would short the programmer's 3.3 V. The chip knows: it runs in normal voltage mode there, and in high voltage mode on a battery.
- Buzzer and motor are never on together, and only one LED colour is on at any moment.
- The motor's share is set from the battery reading, so it gets 2.7 V at most.
- Below 3.2 V the pager stops listening and alerting until it is charged; only the red glow is left. The highest of three readings counts, and no reading at all changes nothing.

## Short glows

| Glow | Means |
|---|---|
| White, once | Switched on |
| White, soft, every 30 s | Charging |
| White, twice | Charged |
| Red, twice, every 10 min | Battery low (below about 3.5 V) |
| Blue, twice | Paired |
| Violet, once, long | Lost touch with the computer that needed you |

## First board: flash and test

1. Battery out. Put the board in the jig and flash the hex from the folder with `flash.py`: `python flash.py <path>\humanneeded-hnp-01-0.1.0.hex`. Expect `PASS`, `mainregstatus=normal` and `approtect=FFFFFF5A`. The board stays dark and silent in the jig: that is right.
2. Take it out and plug in the battery (red on J2 pin 1). One white glow.
3. Plug in USB-C. A soft white glow (charging) and a new COM port, say COM7. All following commands run in `pager/tools`:
   `.\pager-bench.ps1 usb COM7 STATUS`. Check `"jig":false`, `battery_mv` near a multimeter's reading, and `packets` going up between two calls (the radio hears Bluetooth).
4. Slide the mute switch and ask again. **Towards USB-C must say `"muted":true`.** If it is the wrong way round, change `MUTE_LEVEL` in `src/hw.h`.
5. `.\pager-bench.ps1 usb COM7 SELFTEST`: red, green, blue, motor, rising tone.
6. `.\pager-bench.ps1 pair COM7`, unplug the cable, then `.\pager-bench.ps1 done` and `.\pager-bench.ps1 needs`. Press Enter to clear it.
7. Flash it in the jig a second time, to prove that it isn't locked.

## Not tested on a real board

- **Start-up on the battery** (high voltage mode, 3.0 V supply, DC/DC) and the crystal.
- **Radio:** reception, range, pocket, both the Windows and the Mac packet.
- **USB:** that a PC sees the port, charging, plugging and unplugging while it listens. Nordic erratum 223 (USB may act up after a reset) has no workaround in TinyUSB; Nordic never reproduced it.
- **Battery reading:** the chip has no ADC. Its comparator is ±5 %, and Nordic gives no settling time.
- **Mute direction**, read from the board layout.
- **Sleep current and battery life.** Estimate: listening 130 ms every 2 s averages 0.3–0.4 mA, so 2–3 weeks on 150 mAh. The board notes assumed 250 ms (about 10 days); 130 ms still covers one Windows packet per check. Both are settings, so this can be tuned without a new image.
- **Loudness, motor feel, colours, LED flicker.**
- **Flashing:** that probe-rs writes the chip settings, and flashing a second time.
