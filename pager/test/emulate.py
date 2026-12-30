#!/usr/bin/env python3
# SPDX-License-Identifier: FSL-1.1-ALv2
"""Runs the built image in a processor emulator, with a pretend radio, clock, battery and serial port.

  pip install unicorn==2.1.4 pycryptodome==4.8.1
  python pager/build.py && python pager/test/emulate.py [scenario ...]

It covers what the unit tests can't: start-up, sleeping, which registers get written, and that nothing is ever switched on
in the jig. It is not the chip: radio reception, USB itself (TinyUSB's functions are replaced), currents and sound need a board.
"""
import glob, os, re, struct, subprocess, sys, time, zlib
from concurrent.futures import ProcessPoolExecutor
from Crypto.Cipher import AES
from unicorn import *
from unicorn.arm_const import *

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "build", "pager")
KEY = bytes(range(16))
RADIO, RTC0, TIMERS = 0x40001000, 0x4000B000, {1: 0x40009000, 2: 0x4000A000, 3: 0x4001A000}
STOP = 0x60000000                               # where a finished interrupt handler returns to
REGS = [UC_ARM_REG_R0 + i for i in range(13)] + [UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_XPSR]
DARK = (0, 0, (False, False, False))


def load_image():
    mem, base = {}, 0
    for line in open(glob.glob(os.path.join(OUT, "humanneeded-hnp-01-*.hex"))[0]):
        r = bytes.fromhex(line.strip()[1:])
        if r[3] == 0:
            mem.update({base + (r[1] << 8 | r[2]) + i: r[4 + i] for i in range(r[0])})
        elif r[3] == 4:
            base = int.from_bytes(r[4:6], "big") << 16
    return mem


def symbols():
    """TinyUSB's functions, from the linker map."""
    text = open(os.path.join(OUT, "pager.map")).read()
    return {m[1]: int(m[0], 16) for m in re.findall(r"\.text\.(?:\w+)\s+0x0*([0-9a-f]+)\s+0x[0-9a-f]+ \S+\s+0x[0-9a-f]+\s+(\w+)", text)}


def air(needs, done, counter, needs_seq, done_seq):
    """A Windows PC's advertising packet."""
    p = AES.new(KEY, AES.MODE_ECB).encrypt(struct.pack("<BBIBB8x", 1, needs | done << 1, counter, needs_seq, done_seq))
    ad = b"\x13\xff\xff\xff" + p
    return bytes([2, 6 + len(ad)]) + b"\xaa" * 6 + ad


def record():
    """A settings page with one paired computer (pager_settings.cpp, storeEncode)."""
    cfg = struct.pack("<BBHHH", 80, 100, 60, 2000, 130) + struct.pack("<IHBB", 0xFF6A00, 5, 3, 2) + struct.pack("<IHBB", 0x00FF30, 3, 2, 1)
    cfg += b"\1" + bytes([1, 2, 3, 4]) + KEY + bytes(63)
    r = struct.pack("<III", 0x504E4801, 5, 0) + cfg
    return r[:8] + struct.pack("<I", zlib.crc32(r)) + r[12:]


class Pager:
    def __init__(self, mv=3900, jig=False, muted=False, page=None, uicr=True, hears=lambda t: None, usb=None, charging=False, crystal=True, weak=False):
        self.mv, self.muted, self.hears, self.charging, self.has_crystal = mv, muted, hears, charging, crystal
        self.weak, self.loudest, self.pin_on, self.ppi = weak, 0, 0, 0
        self.t = 0.0                            # ms
        self.log = []                           # (time, (buzzer Hz, motor share, LEDs lit)) at every change
        self.notes, self.bad = [], []           # UICR writes; rules that were broken
        self.state = None
        self.receiving = self.crystal = self.stopped = False
        self.windows = self.rx_ms = self.resets = self.next_packet = self.fed = self.longest_feed = self.nvmc = 0
        self.timers = set()
        self.commands, self.typed, self.printed, self.replies = usb, b"", b"", []
        u = self.u = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
        u.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_M4)
        for base, size in ((0, 0x40000), (0x10000000, 0x2000), (0x20000000, 0x8000), (0x40000000, 0x80000), (0x50000000, 0x1000),
                           (0xE0000000, 0x100000), (STOP, 0x1000)):
            u.mem_map(base, size)
        u.mem_write(0, b"\xff" * 0x40000)
        u.mem_write(0x10001000, b"\xff" * 0x1000)
        for addr, byte in load_image().items():
            if addr < 0x40000 or uicr:
                u.mem_write(addr, bytes([byte]))
        if page:
            u.mem_write(0x3E000, page)
        self.set(0x10000060, 0x89ABCDEF)
        self.set(0x10000064, 0x01234567)
        self.set(0x4001E400, 1)                 # flash controller ready
        self.set(0x40000640, 0 if jig else 1)   # MAINREGSTATUS
        u.hook_add(UC_HOOK_MEM_READ, self.on_read, begin=0x40000000, end=0x500FFFFF)
        u.hook_add(UC_HOOK_MEM_WRITE, self.on_write, begin=0x40000000, end=0xE00FFFFF)
        u.hook_add(UC_HOOK_MEM_WRITE, self.on_flash_write, begin=0, end=0x1FFFFFFF)
        u.hook_add(UC_HOOK_BLOCK, self.on_block)
        code = bytes(u.mem_read(0, 0x10000))
        for addr in range(0, len(code), 2):
            if code[addr:addr + 2] == b"\x30\xbf":
                u.hook_add(UC_HOOK_CODE, self.on_wfi, begin=addr, end=addr)
        if usb is not None:
            names = ("tud_task_ext", "tud_cdc_n_connected", "tud_cdc_n_available", "tud_cdc_n_read", "tud_cdc_n_write", "tud_cdc_n_write_flush", "tud_cdc_n_write_clear",
                     "tud_mounted", "tud_task_event_ready", "tusb_hal_nrf_power_event", "tusb_rhport_init")
            where = symbols()
            self.stubs = {where[n]: n for n in names if n in where}
            for addr in self.stubs:
                u.hook_add(UC_HOOK_CODE, self.on_usb_call, begin=addr, end=addr)

    def get(self, addr):
        return struct.unpack("<I", self.u.mem_read(addr, 4))[0]

    def set(self, addr, value):
        self.u.mem_write(addr, struct.pack("<I", value))

    # ---- the pretend chip ----
    def on_read(self, u, access, addr, size, value, data):
        if addr == RTC0 + 0x504:
            self.set(addr, int(self.t * 32.768) & 0xFFFFFF)
        elif addr == 0x4000040C:                # HFCLKSTAT
            self.set(addr, 0x10001 if self.crystal else 0)
        elif addr == 0x40000104:                # LFCLKSTARTED
            self.set(addr, 1)
        elif addr == 0x40000108:                # POFWARN: battery below the step that is set?
            p = self.get(0x40000510)
            self.set(addr, int(p & 1 and self.crystal and self.mv < 2700 + 100 * (p >> 8 & 15)))
        elif addr == 0x40000438:                # USBREGSTATUS
            self.set(addr, 0 if self.commands is None else 3)
        elif addr == 0x50000510:                # GPIO inputs
            self.set(addr, (0 if self.muted else 1) << 14 | (0 if self.charging else 1) << 1)
        elif addr == 0x40013100:                # COMP ready
            self.set(addr, 1)
        elif addr == 0x40013400:                # COMP: supply/5 above the threshold?
            self.set(addr, int(self.supply() / 5 > ((self.get(0x40013530) & 63) + 1) * 1200 / 64))
        elif addr == 0x40013104:                # COMP: it fell below since the last look
            pins = self.get(0x50000504) & (1 << 5 | 1 << 7)
            if self.weak and (pins and self.t - self.pin_on > 0.08 or any(self.outputs()[:2])):
                self.set(addr, 1)
        elif addr in (TIMERS[1] + 0x548, TIMERS[2] + 0x548):
            if any(self.outputs()[:2]):         # where the PWM is in its period
                self.set(addr, int(self.t * 16000) % self.get(addr - 4))
            else:                               # the load test's stopwatch
                self.set(addr, int((self.t - self.pin_on) * 1000))
        elif addr == RADIO + 0x110:
            self.set(addr, int(not self.receiving))

    def supply(self):
        if self.weak and self.t < 30:
            return min(self.mv, 2000 + 100 * self.t)    # the charger filling the capacitors, slowed down
        return self.mv

    def on_write(self, u, access, addr, size, value, data):
        value &= 0xFFFFFFFF
        if addr == 0x40000000:
            self.crystal = self.has_crystal
        elif addr == 0x40000004:
            self.crystal = False
        elif addr == RADIO + 4:
            self.receiving, self.rx_from = True, self.t
            self.next_packet = max(self.next_packet, self.t)
            self.windows += 1
        elif addr == RADIO + 0x10:
            self.rx_ms += self.t - self.rx_from if self.receiving else 0
            self.receiving = False
        elif addr == RADIO:
            self.bad.append("radio told to send")
        elif addr == 0x50000508:
            self.pin_on = self.t
            self.set(0x50000504, self.get(0x50000504) | value)
        elif addr == 0x5000050C:
            self.set(0x50000504, self.get(0x50000504) & ~value)
        elif addr == 0x4001F504:
            self.ppi |= value
        elif addr == 0x4001F508:
            self.ppi &= ~value
        elif addr == 0x4001E504:
            self.nvmc = value
        elif addr == 0x4001E508:
            u.mem_write(value, b"\xff" * 0x1000)
        elif addr == 0x40010600:
            self.longest_feed, self.fed = max(self.longest_feed, self.t - self.fed), self.t
        elif addr == 0xE000ED0C and value & 4:
            self.resets += 1
            self.stopped = True
            u.emu_stop()
        for n, base in TIMERS.items():
            if addr == base:
                self.timers.add(n)
            elif addr in (base + 4, base + 0x10):
                self.timers.discard(n)

    def on_flash_write(self, u, access, addr, size, value, data):
        if self.nvmc != 1:
            self.bad.append(f"flash write at {addr:X} without write enable")
        if self.get(0x40000510) & 1:
            self.bad.append("flash write with the battery comparator on (crashes the real chip)")
        if addr >= 0x10000000:
            self.notes.append((addr, value & 0xFFFFFFFF))

    def on_block(self, u, addr, size, data):
        self.t += size / 100000                 # about 40 million instructions a second

    def on_wfi(self, u, addr, size, data):
        u.reg_write(UC_ARM_REG_PC, addr + 2 | 1)
        self.asleep = True
        u.emu_stop()

    def on_usb_call(self, u, addr, size, data):
        name = self.stubs[addr]
        buf, n = u.reg_read(UC_ARM_REG_R1), u.reg_read(UC_ARM_REG_R2)
        ret = 1
        while self.commands and self.t >= self.commands[0][0]:
            self.typed += self.commands.pop(0)[1]
        if name == "tud_cdc_n_available":
            ret = len(self.typed)
        elif name == "tud_cdc_n_read":
            part, self.typed = self.typed[:n], self.typed[n:]
            u.mem_write(buf, part)
            ret = len(part)
        elif name == "tud_cdc_n_write":
            ret = min(n, 64)
            self.printed += bytes(u.mem_read(buf, ret))
            *lines, self.printed = self.printed.split(b"\n")
            self.replies += [line.decode() for line in lines]
        elif name == "tud_task_event_ready":
            ret = 0
        u.reg_write(UC_ARM_REG_R0, ret)
        u.reg_write(UC_ARM_REG_PC, u.reg_read(UC_ARM_REG_LR))

    def interrupt(self, number):
        saved = [self.u.reg_read(r) for r in REGS]
        self.u.reg_write(UC_ARM_REG_LR, STOP | 1)
        try:
            self.u.emu_start(self.get((16 + number) * 4), STOP)
        except UcError:
            if self.u.reg_read(UC_ARM_REG_PC) != STOP:
                raise
        for r, v in zip(REGS, saved):
            self.u.reg_write(r, v)

    def outputs(self):
        pin = lambda ch, timer: self.get(0x40006510 + 4 * ch) & 3 == 3 and timer in self.timers
        hz = round(16e6 / self.get(TIMERS[1] + 0x544)) if pin(3, 1) else 0
        motor = round(self.get(TIMERS[2] + 0x540) / self.get(TIMERS[2] + 0x544), 2) if pin(4, 2) else 0
        return hz, motor, tuple(pin(i, 3) for i in range(3))

    def run(self, seconds):
        u = self.u
        u.reg_write(UC_ARM_REG_SP, self.get(0))
        pc = self.get(4)
        while self.t < seconds * 1000 and not self.stopped:
            self.asleep = False
            u.emu_start(pc, STOP, count=4000000)
            if self.stopped:
                break
            if not self.asleep:
                raise RuntimeError(f"never sleeps: stuck near {u.reg_read(UC_ARM_REG_PC):X}")
            pc = u.reg_read(UC_ARM_REG_PC) | 1
            out = self.outputs()
            if out[0]:
                self.loudest = max(self.loudest, self.get(TIMERS[1] + 0x540) / self.get(TIMERS[1] + 0x544))
            if out != self.state:
                self.log.append((round(self.t), out))
                self.state = out
            if out[0] and out[1]:
                self.bad.append("buzzer and motor on together")
            # Sleep until the clock's alarm, or the next packet of a computer that sends every 105 ms.
            ticks = int(self.t * 32.768)
            wake = self.t + (self.get(RTC0 + 0x540) - ticks & 0xFFFFFF) / 32.768
            packet = None
            if self.receiving:
                at = max(self.next_packet, self.t)
                if at < wake:
                    self.next_packet = at + 105
                    packet = self.hears(at)
                    wake = at if packet else wake
            if int(wake * 32.768) >> 24 != ticks >> 24:
                self.set(RTC0 + 0x104, 1)       # the 24-bit clock wrapped
            self.t = wake
            if packet:
                u.mem_write(self.get(RADIO + 0x504), packet)
                self.set(RADIO + 0x400, 1)
                self.set(RADIO + 0x548, 60)
                self.set(RADIO + 0x10C, 1)
                self.interrupt(1)
            else:
                self.set(RTC0 + 0x140, 1)
                self.interrupt(11)
        if self.longest_feed > 4500:
            self.bad.append(f"watchdog not fed for {self.longest_feed:.0f} ms")
        assert not self.bad, self.bad[:3]
        return self

    def alerts(self):
        """Start times, in seconds, of the separate alerts with sound."""
        starts, last = [], -1e9
        for t, out in self.log:
            if out[0]:
                if t - last > 5000:
                    starts.append(round(t / 1000))
                last = t
        return starts


# ---- Scenarios ----

def silence():
    p = Pager(page=record()).run(60)
    assert not p.alerts() and p.windows == 31 and 55 < p.rx_ms / 60 < 75, (p.windows, p.rx_ms)

def unpaired():
    assert Pager().run(20).windows == 1         # only the battery reading at power-on

def done():
    p = Pager(page=record(), hears=lambda t: air(0, 1, 100, 0, 1) if 5000 < t < 35000 else None).run(45)
    assert len(p.alerts()) == 1 and sum(1 for _, o in p.log if o[1]) == 1, p.log

def needs_until_cleared():
    p = Pager(page=record(), hears=lambda t: air(1, 0, 10, 1, 0) if t < 200000 else air(0, 0, 11, 1, 0) if t < 230000 else None).run(330)
    assert p.alerts() == [0, 60, 120, 180], p.alerts()

def muted():
    p = Pager(page=record(), muted=True, hears=lambda t: air(1, 0, 10, 1, 0)).run(20)
    assert not p.alerts() and any(o[1] for _, o in p.log) and any(any(o[2]) for _, o in p.log)

def out_of_range():                             # also passes the clock's wrap at 512 s
    p = Pager(page=record(), hears=lambda t: air(1, 0, 10, 1, 0) if t < 20000 else None).run(760)
    assert 10 <= len(p.alerts()) <= 11 and p.log[-1][0] < 640000, (p.alerts(), p.log[-1])

def low_battery():
    p = Pager(page=record(), mv=3400).run(620)
    red = [t for t, o in p.log if o[2] == (True, False, False)]
    assert len(red) == 4 and red[2] - red[0] > 590000 and not p.alerts(), red

def empty_battery():
    p = Pager(page=record(), mv=3150, hears=lambda t: air(1, 0, 10, 1, 0)).run(130)
    assert not p.alerts() and p.windows <= 3, (p.alerts(), p.windows)
    assert sum(o[2] == (True, False, False) for _, o in p.log) == 2 and not any(o[1] for _, o in p.log), p.log

def no_battery_reading():                       # it must still work as a pager
    p = Pager(page=record(), mv=2000, hears=lambda t: air(0, 1, 100, 0, 1) if t > 5000 else None).run(15)
    assert len(p.alerts()) == 1 and not any(o[2] == (True, False, False) for _, o in p.log), p.log

def dead_crystal():                             # no radio, but no restarts and nothing left on
    p = Pager(page=record(), crystal=False).run(30)
    assert not p.windows and not p.resets and p.log[-1][1] == DARK, (p.windows, p.log)

def chip_settings():
    p = Pager(page=record(), uicr=False).run(5)
    assert p.resets == 1 and p.notes == [(0x10001304, 0xFFFFFFFC), (0x10001208, 0xFFFFFF5A)], p.notes

def usb_pairing():                              # a new board: tests itself once, then takes a pairing
    say = [(1000, b"HELLO\n"), (1500, b"STATUS\n"), (2000, b"SCHEMA\n"), (3000, b"PAIR 01020304 " + KEY.hex().encode() + b"\n"),
           (3500, b"SET volume 50\n"), (9000, b"STATUS\n"), (9500, b"x" * 1100 + b"\n"), (12000, b"REBOOT\n")]
    p = Pager(usb=say, charging=True, hears=lambda t: air(0, 1, 50, 0, 1) if t > 7000 else None).run(18)
    r = p.replies
    assert len(r) == 8 and '"hnp-01"' in r[0] and r[2].endswith("]}]}") and r[3] == r[4] == r[7] == "OK" and r[6].startswith("ERR"), r
    assert '"id":"01020304"' in r[5] and '"needs":false' in r[5] and '"battery_mv":3900' in r[1], r
    tones = [t for t, o in p.log if o[0]]
    assert p.resets == 1 and 8900 < tones[0] < 9400 and tones[-1] > tones[0] + 2300, (p.resets, tones[0], tones[-1])   # the test's tone, then the done
    again = Pager(page=bytes(p.u.mem_read(0x3E000, 0x2000)), hears=lambda t: air(0, 1, 51, 0, 2)).run(6)
    assert len(again.alerts()) == 1, again.log  # still paired after the restart

def jig_stays_dark():
    p = Pager(jig=True, page=record(), usb=[(1000, b"SELFTEST\n"), (5000, b"TEST needs\n")], hears=lambda t: air(1, 1, 9, 1, 1)).run(20)
    assert '"jig":true' in p.replies[0] and [o for _, o in p.log] == [DARK], p.log

def usb_without_battery():                      # always something on that keeps the charger awake
    p = Pager(page=record(), mv=4200, usb=[(130000, b"STATUS\n")], weak=True, hears=lambda t: air(1, 0, 10, 1, 0) if t > 3000 else None).run(140)
    assert len(p.alerts()) == 3 and any(o[1] == 0.76 for _, o in p.log) and p.loudest > 0.49, (p.alerts(), p.loudest)
    assert all(any(o[2]) or o[0] or o[1] for t, o in p.log if t > 50), p.log[:4]
    assert any(o[1] and not any(o[2]) for _, o in p.log) and '"tight":true' in p.replies[0], p.replies

def usb_with_battery():                         # nothing gives way: light and motor as on the battery
    p = Pager(page=record(), mv=4000, usb=[(20000, b"STATUS\n")], hears=lambda t: air(1, 0, 10, 1, 0) if t > 3000 else None).run(21)
    assert {o[1] for _, o in p.log} == {0, 0.66} and all(any(o[2]) for t, o in p.log if t > 50) and '"tight":false' in p.replies[0], (p.log[:9], p.replies)

PARTS = r'"%s":{"us":(\d+),"want":(\d+),"got":(\d+),"dipped":(\w+)}'

def force():
    p = Pager(page=record(), mv=4200, usb=[(1000, b"FORCE motor\n"), (5000, b"FORCE buzzer\n"), (9000, b"STATUS\n")], weak=True).run(10)
    on = [[t for t, o in p.log if o[k]] for k in (1, 0)]
    off = [next(t for t, o in p.log if t > on[k][-1]) for k in (0, 1)]
    assert all(2900 < off[k] - on[k][0] < 3100 for k in (0, 1)) and not p.resets, (on, off)

def self_test():                                # one part at a time, nothing else on, and a report
    for weak, share, us in ((True, 760, range(70, 200)), (False, 627, (1000,))):
        p = Pager(page=record(), mv=4200, muted=True, usb=[(1000, b"SELFTEST\n"), (12000, b"STATUS\n")], weak=weak).run(13)
        for i in range(3):
            assert any(o == (0, 0, tuple(k == i for k in range(3))) for _, o in p.log), p.log[:9]
        for k, part, want in ((1, "motor", share), (0, "buzzer", 500)):
            n = [i for i, (_, o) in enumerate(p.log) if o[k]]
            assert 1950 < p.log[n[-1] + 1][0] - p.log[n[0]][0] < 2050, (part, p.log)
            assert not weak or not any(any(p.log[i][1][2]) for i in n), (part, p.log)
            r = re.search(PARTS % part, p.replies[1])
            assert int(r[1]) in us and int(r[2]) == want and abs(int(r[3]) - want) < 40 and r[4] == str(weak).lower(), p.replies[1]

def hears_while_unpaired():                     # STATUS must show that the radio works, also with USB traffic
    p = Pager(usb=[(9000, b"STATUS\n")], hears=lambda t: air(0, 0, 1, 0, 0) if t > 3000 else None).run(10)
    assert p.rx_ms / p.windows > 100 and int(re.search(r'"packets":(\d+)', p.replies[0])[1]) >= 3, (p.rx_ms, p.windows, p.replies)


def circuit(p, ohm, henry, ms=12, farad=5e-6, charger=0.067, other=0.008, guard=True, on=None):
    """The board without a battery, driven by the timer and PPI links that the image has set up for what is on now.
    Charger, capacitors, one coil with its diode. -> (lowest supply, average current in the coil, share of time it is on)"""
    ch, timer = next((c, t) for c, t in ((3, 1), (4, 2)) if p.get(0x40006510 + 4 * c) & 3 == 3 and t in p.timers)
    T, G, PPI, COMP = TIMERS[timer], 0x40006000, 0x4001F000, 0x40013000
    links = [(p.get(PPI + 0x510 + 8 * i), {p.get(PPI + 0x514 + 8 * i), p.get(PPI + 0x910 + 4 * i)}) for i in range(20)]
    groups, enabled = [p.get(PPI + 0x800 + 4 * i) for i in range(2)], p.ppi
    th = p.get(COMP + 0x530)
    down, up = [((th >> s & 63) + 1) * 6 / 64 for s in (0, 8)]
    end, period = p.get(T + 0x540), p.get(T + 0x544)
    if on:
        end = round(on * period)
    volt, amp, pin, above, tick, low, total, high = 4.2, 0.0, False, True, 0, 9.0, 0.0, 0
    dt, steps = 4 / 16e6, int(ms * 4000)
    for step in range(steps):
        events = set()
        tick += 4
        if tick - 4 < end <= tick: events.add(T + 0x140)
        if tick >= period: tick -= period; events.add(T + 0x144)
        if guard and above and volt < down: above = False; events.add(COMP + 0x104)
        if guard and not above and volt > up: above = True; events.add(COMP + 0x108)
        if events:
            tasks = set().union(*[links[i][1] for i in range(20) if enabled >> i & 1 and links[i][0] in events])
            if G + 0x30 + 4 * ch in tasks: pin = True
            if G + 0x60 + 4 * ch in tasks: pin = False
            for n in range(2):
                if PPI + 8 * n in tasks: enabled |= groups[n]
                if PPI + 8 * n + 4 in tasks: enabled &= ~groups[n]
        amp = max(0, amp + ((volt if pin else -0.7) - amp * ohm) / henry * dt)
        volt = min(4.2, volt + (charger - other - (amp if pin else 0)) / farad * dt)
        assert not guard or pin == (above and (tick < end)) or tick < 8 or abs(tick - end) < 8 or events or step < 2 * period / 4, 'hwOnShare looks at the wrong thing'
        low, total, high = min(low, volt), total + amp, high + pin
    return low, total / steps, high / steps

def supply_loop():                              # the cut-off, with the real links and a pessimistic board
    for part, ohm, coils in (("motor", 40, (1e-4, 5e-4)), ("buzzer", 16, (3e-4, 2e-3))):
        p = Pager(page=record(), mv=4200, usb=[(1000, b"FORCE " + part.encode() + b"\n")], weak=True).run(2.5)
        for henry in coils:
            for farad in (3e-6, 9e-6):
                low, amps, share = circuit(p, ohm, henry, farad=farad)
                old = circuit(p, ohm, henry, farad=farad, other=0.019, guard=False)
                first = next(d for d in range(2, 80, 2) if circuit(p, ohm, henry, 4, farad, other=0.019, guard=False, on=d / 100)[0] < 3.28)
                print(f"     {part} {henry * 1e6:.0f} uH, {farad * 1e6:.0f} uF: supply >= {low:.2f} V, coil {amps * 1000:.0f} mA = {amps * ohm:.2f} V, on {share:.0%}; "
                      f"without the cut-off {old[0]:.2f} V, first sag at {first} %", flush=True)
                assert low > 3.1 and amps > (0.055 if part == "motor" else 0.03), (part, low, amps)

def new_board_on_power_bank():                  # waits for the supply, light on at once, tests itself, only once
    p = Pager(mv=4200, usb=[], weak=True).run(14)
    on = next(t for t, o in p.log if any(o[2]))
    assert 11 <= on <= 12 and any(o[0] for _, o in p.log) and any(o[1] for _, o in p.log) and not p.resets, (on, p.log[:4])
    again = Pager(mv=4200, usb=[], weak=True, page=bytes(p.u.mem_read(0x3E000, 132))).run(8)
    assert not any(o[0] or o[1] for _, o in again.log), again.log

def usb_after_power_dip():                      # it restarted in the middle of an alert: quieter now
    p = Pager(page=record(), mv=4200, usb=[], hears=lambda t: air(1, 0, 10, 1, 0) if t > 1000 else None)
    p.u.mem_write(0x20007FF0, struct.pack("<IHH", 0x504B4550, 1, 1000))
    p.run(70)
    normal = Pager(page=record(), mv=4200, usb=[], hears=lambda t: air(1, 0, 10, 1, 0) if t > 1000 else None).run(70)
    assert p.alerts() and 0.24 < p.loudest < 0.45 and normal.loudest > 0.45, (p.loudest, normal.loudest)


SCENARIOS = [out_of_range, low_battery, needs_until_cleared, empty_battery, silence, done, usb_pairing, self_test, jig_stays_dark, usb_without_battery, usb_with_battery, force, supply_loop, hears_while_unpaired, new_board_on_power_bank, usb_after_power_dip, muted, unpaired, chip_settings,
             no_battery_reading, dead_crystal]


def attempt(name):
    start = time.time()
    try:
        globals()[name]()
        result = "ok  "
    except Exception as e:
        result = f"FAIL {type(e).__name__} {str(e)[:600]}"
    return name, result, time.time() - start


if __name__ == "__main__":
    names = sys.argv[1:] or [s.__name__ for s in SCENARIOS]
    failed = 0
    with ProcessPoolExecutor(min(4, os.cpu_count() or 1)) as pool:
        for name, result, seconds in pool.map(attempt, names):
            failed += result[:2] != "ok"
            print(f"{result} {name} ({seconds:.1f} s)", flush=True)
    sys.exit(1 if failed else 0)
