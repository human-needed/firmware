#!/usr/bin/env python3
# SPDX-License-Identifier: FSL-1.1-ALv2
"""Builds and tests the pager firmware. No hardware needed. Python 3.8+, no packages.

  python pager/build.py          build/pager/humanneeded-hnp-01-X.Y.Z.hex, the whole image for PagerFlasher
  python pager/build.py --test   the unit tests, on this PC (needs g++)

Needs git (the first build fetches the three libraries below) and an Arm GCC with newlib: `arm-none-eabi-gcc` on the
PATH, ARM_GCC=<folder>, or the one an Arduino nRF52 board package brought along.
"""
import argparse, glob, hashlib, os, re, shutil, stat, subprocess, sys
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
OUT = os.path.join(ROOT, "build", "pager")
DEPS = os.path.join(OUT, "deps")

# Pinned: the tag is what gets fetched, the commit is what must arrive.
LIBS = {
    "tinyusb": ("https://github.com/hathach/tinyusb", "0.21.0", "dae3f9a366bfcddbf9dcf1b48d7500286a849539"),
    "nrfx": ("https://github.com/NordicSemiconductor/nrfx", "v3.14.0", "11f57e578c7feea13f21c79ea0efab2630ac68c7"),
    "CMSIS_6": ("https://github.com/ARM-software/CMSIS_6", "v6.4.0", "af1b110e46a1720349f6f125e386e126767699bd"),
}

FLASH_END = 0x3E000                      # the settings pages start here (hnp01.ld)
UICR = {                                 # chip settings that are part of the image
    0x10001200: 0x00000012,              # PSELRESET[0], [1]: P0.18 is the reset pin (test pad TP4)
    0x10001204: 0x00000012,
    0x10001208: 0xFFFFFF5A,              # APPROTECT = HwDisabled: the jig can always flash again
    0x10001304: 0xFFFFFFFC,              # REGOUT0 = 3.0 V
}

LOGIC = ["air", "alerts", "pager_settings", "commands"]


def run(cmd, **kw):
    p = subprocess.run(cmd, **kw)
    if p.returncode:
        sys.exit(f"failed ({p.returncode}): {' '.join(cmd[:3])} ...")
    return p


def fetch():
    for name, (url, tag, commit) in LIBS.items():
        d = os.path.join(DEPS, name)
        head = lambda: subprocess.run(["git", "-C", d, "rev-parse", "HEAD"], capture_output=True, text=True).stdout.strip()
        if os.path.isdir(os.path.join(d, ".git")) and head() == commit:
            continue
        if os.path.isdir(d):
            def writable(func, path, _):
                os.chmod(path, stat.S_IWRITE)
                func(path)
            shutil.rmtree(d, onerror=writable)
        print(f"fetching {name} {tag}")
        run(["git", "-c", "advice.detachedHead=false", "clone", "-q", "--depth", "1", "-b", tag, url, d])
        if head() != commit:
            sys.exit(f"{name} {tag} is commit {head()}, not the pinned {commit}")


def compiler():
    dirs = [os.environ.get("ARM_GCC", "")]
    found = shutil.which("arm-none-eabi-gcc")
    if found:
        dirs.append(os.path.dirname(found))
    for base in (os.environ.get("LOCALAPPDATA", ""), os.path.expanduser("~/.arduino15"), os.path.expanduser("~/Library/Arduino15")):
        for sub in ("Arduino15/packages", "packages"):
            dirs += glob.glob(os.path.join(base, sub, "*", "tools", "arm-none-eabi-gcc", "*", "bin"))
    for d in filter(None, dirs):
        gcc = os.path.join(d, "arm-none-eabi-gcc" + (".exe" if os.name == "nt" else ""))
        if os.path.exists(gcc):
            libs = subprocess.run([gcc, "-print-multi-lib"], capture_output=True, text=True).stdout
            if "v7e-m/nofp" in libs:     # some builds (arduino-pico's) lack the Cortex-M4 libraries
                return gcc
    sys.exit("No Arm GCC with Cortex-M4 libraries found: put arm-none-eabi-gcc on the PATH or set ARM_GCC")


def version():
    return re.search(r'PAGER_FW_VERSION "(\d+\.\d+\.\d+)"', open(os.path.join(HERE, "src", "version.h")).read()).group(1)


def write_hex(mem, path):
    lines, upper, addrs, i = [], None, sorted(mem), 0

    def record(typ, addr, data):
        r = bytes([len(data), addr >> 8 & 0xFF, addr & 0xFF, typ]) + bytes(data)
        lines.append(":" + (r + bytes([-sum(r) & 0xFF])).hex().upper())

    while i < len(addrs):
        a = addrs[i]
        if a >> 16 != upper:
            upper = a >> 16
            record(4, 0, upper.to_bytes(2, "big"))
        n = 1
        while n < 16 and i + n < len(addrs) and addrs[i + n] == a + n and (a + n) >> 16 == upper:
            n += 1
        record(0, a & 0xFFFF, [mem[a + k] for k in range(n)])
        i += n
    record(1, 0, b"")
    with open(path, "w", newline="\n") as f:
        f.write("\n".join(lines) + "\n")


def build():
    gcc = compiler()
    fetch()
    src, usb, nrfx = os.path.join(HERE, "src"), os.path.join(DEPS, "tinyusb", "src"), os.path.join(DEPS, "nrfx")
    mdk = os.path.join(nrfx, "mdk")
    includes = [src, os.path.join(ROOT, "humanneeded")]
    system = [usb, nrfx, mdk, os.path.join(nrfx, "templates"), os.path.join(nrfx, "drivers", "include"), os.path.join(DEPS, "CMSIS_6", "CMSIS", "Core", "Include")]
    cpu = ["-mcpu=cortex-m4", "-mthumb", "-mfloat-abi=soft"]
    flags = cpu + ["-Os", "-g", "-ffunction-sections", "-fdata-sections", "-DNRF52820_XXAA", "-DCFG_TUSB_MCU=OPT_MCU_NRF5X",
                   "-DNRFX_POWER_ENABLED=1",      # only so that a header TinyUSB includes compiles
                   "-U__ARM_FEATURE_DSP",  # not used here, and CMSIS 6's DSP part needs GCC 10
                   "-D__STACK_SIZE=4096", "-D__HEAP_SIZE=0", f"-ffile-prefix-map={ROOT}=."]
    flags += [f"-I{d}" for d in includes] + [a for d in system for a in ("-isystem", d)]
    own = ["-Wall", "-Wextra", "-Werror"]
    cpp = ["-std=gnu++17", "-fno-exceptions", "-fno-rtti", "-fno-threadsafe-statics", "-fno-use-cxa-atexit"]
    sources = [(os.path.join(src, n + ".cpp"), own + cpp) for n in LOGIC + ["hw", "main"]]
    sources += [(os.path.join(src, "usb.c"), own), (os.path.join(ROOT, "humanneeded", "core.cpp"), own + cpp)]
    sources += [(os.path.join(usb, f), []) for f in (
        "tusb.c", "common/tusb_fifo.c", "device/usbd.c", "class/cdc/cdc_device.c",
        "portable/nordic/nrf5x/dcd_nrf5x.c")]
    sources += [(os.path.join(mdk, "system_nrf52820.c"), []), (os.path.join(mdk, "gcc_startup_nrf52820.S"), [])]

    def compile_one(source):
        path, extra = source
        obj = os.path.join(OUT, os.path.basename(path) + ".o")
        return obj, subprocess.run([gcc, *flags, *extra, "-c", path, "-o", obj]).returncode
    with ThreadPoolExecutor(min(4, os.cpu_count() or 1)) as pool:
        done = list(pool.map(compile_one, sources))
    if any(code for _, code in done):
        sys.exit("compile errors, see above")
    objects = [obj for obj, _ in done]
    elf, raw = os.path.join(OUT, "pager.elf"), os.path.join(OUT, "pager.bin")
    run([gcc, *cpu, "-Wl,--gc-sections", f"-Wl,-Map={os.path.join(OUT, 'pager.map')}", f"-L{mdk}", "-T", os.path.join(HERE, "hnp01.ld"),
         "--specs=nano.specs", "--specs=nosys.specs", *objects, "-o", elf])
    tool = lambda name: os.path.join(os.path.dirname(gcc), "arm-none-eabi-" + name)
    run([tool("objcopy"), "-O", "binary", elf, raw])
    data = open(raw, "rb").read()
    if len(data) > FLASH_END:
        sys.exit("image too big")
    mem = dict(enumerate(data))
    for addr, word in UICR.items():
        mem.update({addr + i: b for i, b in enumerate(word.to_bytes(4, "little"))})
    path = os.path.join(OUT, f"humanneeded-hnp-01-{version()}.hex")
    for old in glob.glob(os.path.join(OUT, "humanneeded-hnp-01-*.hex")):
        os.remove(old)                   # the emulator and a release must not pick up an older version
    write_hex(mem, path)
    run([tool("size"), elf])
    print(f"{path}\n{len(data)} bytes of flash, SHA-256 {hashlib.sha256(open(path, 'rb').read()).hexdigest()}")


def test():
    exe = os.path.join(OUT, "pager_test.exe" if os.name == "nt" else "pager_test")
    extra = [] if os.name == "nt" else ["-fsanitize=address,undefined", "-fno-sanitize-recover"]
    run([os.environ.get("CXX", "g++"), "-std=gnu++17", "-g", "-Wall", "-Wextra", "-Werror", *extra, f"-I{os.path.join(HERE, 'src')}",
         f"-I{os.path.join(ROOT, 'humanneeded')}", os.path.join(HERE, "test", "pager_test.cpp"),
         *[os.path.join(HERE, "src", n + ".cpp") for n in LOGIC], os.path.join(ROOT, "humanneeded", "core.cpp"), "-o", exe])
    schema = os.path.join(OUT, "schema.json")
    run([exe, schema])
    import json
    json.load(open(schema))              # what SCHEMA sends must be real JSON


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--test", action="store_true")
    a = ap.parse_args()
    os.makedirs(OUT, exist_ok=True)
    test() if a.test else build()
