#!/usr/bin/env python3
"""Build and run the host-side tests of the TONEX Pedal port, and the firmware's shared host tests
(no hardware needed; macOS clang or Linux gcc).

  python3 tests/host/run.py          # from nam-a2/fw/

Pedal port (tests/host/):
test_dualgain.c       the PCM1863 dual-gain merge (pedal_dualgain.h, the code codec_pedal.c runs) against
                      a model of the Pedal's input: calibration, pass-through, look-ahead, release,
                      recalibration, overflow. Known gap: the model has no preamp overload recovery, so the
                      "skip calibration during hold" rule is not exercised (an equivalent mutant there survives).
test_sdram.c          the SDRAM boot self-test (pedal_sdram_test.h, run by sdram_pedal.c) against memory
                      models: good 32 MB part, a 16 MB part, stuck / bridged address lines, stuck / shorted
                      data bits, no part, bad cells.
test_sdram_cfg.py     sdram_pedal.c's SEMC settings decoded against the W9825G6KH (32 MB window, geometry,
                      CL, clock, refresh), equal to the One's sdram.c but BR0, and to the Pedal's own boot DCD
                      when the local flash dump is there.
test_cold_src.c       where the cold blob comes from: RAM boot (preload flag) or flash boot ("FLSH", flash
                      0x28000), the flash never read without "FLSH".
test_nosdram_fx.c     delay time curve without SDRAM (40..435 ms) and with it (20..2000 ms), and the app's
                      tempo-sync inverse for the former.
test_nosdram_freeze.c Audio Freeze is a clean pass-through without SDRAM, and freezes with it.
test_onoff_ramp.c     Delay / Reverb input ramps over 5 ms when the block goes off or on (Trails on, Bypass):
                      no step comes back in the echoes (OPENRIG_CLICKLESS_BLOCKS, Pedal build only).
test_looper_32mb.c    looper memory on the Pedal's 32 MB after the other SDRAM users; not ready without SDRAM.
app constants         the app's no-SDRAM delay curve (app/src/tonex.rs) still matches fx.c.
pedal_cold.py         the cold-window call-graph check, run on the last build_pedal/openrig_pedal.elf

Shared (tests/test_*.c, also run by tests/run_host_tests.sh with gcc): delay memory, gate handover, looper,
ALT taps, pedalboard LEDs, switch fade. `-Dsection(x)=used` drops the firmware's ".dtcm" / ".itcm" section
attributes, which Apple clang rejects (Mach-O wants "segment,section"); the code under test is unchanged.
"""
import glob
import os
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
FW = os.path.abspath(os.path.join(HERE, "..", ".."))
APP_TONEX_RS = os.path.abspath(os.path.join(FW, "..", "..", "software", "app", "src", "tonex.rs"))

STRICT = ["cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-I", FW]
FIRMWARE = ["cc", "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Wno-unused-function", "-Wno-attributes",
            "-Dsection(x)=used", "-fsanitize=address,undefined", "-ffunction-sections", "-I", FW,
            # Link only what the test reaches (fx.c calls comp / acoustic code the tests do not build).
            "-Wl,-dead_strip" if sys.platform == "darwin" else "-Wl,--gc-sections"]
# Tests that include firmware .c files get the sanitiser build; the header-only Pedal tests stay -Werror.
HEADER_ONLY = {"test_dualgain.c", "test_sdram.c", "test_cold_src.c"}


def app_constants_ok():
    """fx.c's no-SDRAM curve 40 + p * 395 / 127 ms; the app's tempo sync must use the same numbers."""
    if not os.path.exists(APP_TONEX_RS):
        print("(no app source next to the firmware: app constant check skipped)")
        return True
    src = open(APP_TONEX_RS).read()
    fx = open(os.path.join(FW, "fx.c")).read()
    fw_ok = "40.0f + ((float)b->p[0] * (395.0f / 127.0f))" in fx
    app_ok = re.search(r"\(min_ms, span\) = if sub == 5 \{ \(35\.0, 115\.0\) \} else \{ \(40\.0, 395\.0\) \}", src)
    print(("ok   " if fw_ok and app_ok else "FAIL ") + "app no-SDRAM delay curve (40 + 395 ms, slapback 35 + 115 ms) matches fx.c")
    return bool(fw_ok and app_ok)


def main():
    failed = 0
    with tempfile.TemporaryDirectory() as tmp:
        tests = sorted(glob.glob(os.path.join(HERE, "test_*.c"))) + sorted(glob.glob(os.path.join(FW, "tests", "test_*.c")))
        for src in tests:
            name = os.path.basename(src)
            exe = os.path.join(tmp, name[:-2])
            cc = STRICT if name in HEADER_ONLY else FIRMWARE
            rel = os.path.relpath(src, FW)
            print(f"== {rel}")
            r = subprocess.run(cc + [src, "-lm", "-o", exe], capture_output=True, text=True)
            if r.returncode != 0:
                print(r.stdout + r.stderr)
                failed += 1
                continue
            failed += subprocess.run([exe]).returncode != 0
    print("== test_sdram_cfg.py")
    failed += subprocess.run([sys.executable, os.path.join(HERE, "test_sdram_cfg.py")]).returncode != 0
    print("== app constants")
    failed += not app_constants_ok()
    elf = os.path.join(FW, "build_pedal", "openrig_pedal.elf")
    if os.path.exists(elf):
        print("== pedal_cold.py report")
        failed += subprocess.run([sys.executable, os.path.join(FW, "pedal_cold.py"), "report", elf]).returncode != 0
    else:
        print("(no build_pedal/openrig_pedal.elf: run build_pedal.py --build-only for the cold check)")
    print(f"\nHOST TESTS FAILED ({failed})" if failed else "\nhost tests ok")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
