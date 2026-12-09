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
test_dualboot.c       the dual boot decisions (pedal_dualboot.h): flash layout, installed, what the app's flash
                      writer may write (payload or full restore only, never IK, the loader or the presets),
                      which reads go around IK's BEE, and the payload header check.
test_nosdram_fx.c     delay time curve without SDRAM (40..435 ms) and with it (20..2000 ms), and the app's
                      tempo-sync inverse for the former.
test_cab_background.c a built-in cab needed outside a preset switch (live CAB model change) is built in background
                      slices, never inside cab_ir_process; the result equals the old synchronous load.
test_ocram_delay.c    the delay line without SDRAM (shared OCRAM line): a delay starting after a reset or a
                      tidy clears nothing inside the audio block, no old echo is ever gained (random walk).
test_nosdram_freeze.c Audio Freeze is a clean pass-through without SDRAM, and freezes with it.
test_onoff_ramp.c     Delay / Reverb input ramps over 5 ms when the block goes off or on (Trails on, Bypass):
                      no step comes back in the echoes (OPENRIG_CLICKLESS_BLOCKS, Pedal build only).
test_looper_32mb.c    looper memory on the Pedal's 32 MB after the other SDRAM users; not ready without SDRAM.
app constants         the app's no-SDRAM delay curve (app/src/tonex.rs) still matches fx.c.
dual boot constants   pedal_dualboot.h, the app (app/src/flash_ops.rs) and, when the TonexPedal checkout is
                      around this one, its loader (probe/fw/dualboot.c) and image builder agree on the layout.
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
HEADER_ONLY = {"test_dualgain.c", "test_sdram.c", "test_cold_src.c", "test_dualboot.c"}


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


def dualboot_constants_ok():
    """pedal_dualboot.h, the app's dual boot install and (when there) the TonexPedal loader and image builder agree."""
    hdr = open(os.path.join(FW, "pedal_dualboot.h")).read()
    want = {k: int(v, 16) for k, v in re.findall(r"#define (PEDAL_\w+)\s+0x([0-9A-Fa-f]+)u", hdr)}
    ok = (want["PEDAL_DUAL_LOADER_ENTRY"] == 0x60E00000 and want["PEDAL_DUAL_META_OFF"] == 0xE10000 and
          want["PEDAL_DUAL_PAYLOAD_END"] == 0xF00000 and want["PEDAL_DUAL_META_MAGIC"] == 0x524F4244)
    rs_path = os.path.join(os.path.dirname(APP_TONEX_RS), "flash_ops.rs")
    if os.path.exists(rs_path):
        rs = open(rs_path).read()
        ok &= "const PEDAL_DUAL_LOADER_ENTRY: u32 = 0x60E0_0000;" in rs and "const DUAL_META_OFF: u32 = 0xE1_0000;" in rs
        ok &= "const DUAL_FW_OFF: usize = 0x1000;" in rs and "const DUAL_NAMB_OFF: usize = 0x2_4000;" in rs
        ok &= "const DUAL_COLD_OFF: usize = 0x2_8000;" in rs and "const DUAL_COLD_MAX_LEN: usize = 0x1_D000;" in rs
    probe = os.path.abspath(os.path.join(FW, "..", "..", "..", "..", "probe"))
    tool, loader = os.path.join(probe, "make_dualboot_image.py"), os.path.join(probe, "fw", "dualboot.c")
    if os.path.exists(tool) and os.path.exists(loader):
        t, c = open(tool).read(), open(loader).read()
        ok &= ("LOADER_OFF, META_OFF, FW_OFF, NAMB_OFF, COLD_OFF = 0xE00000, 0xE10000, 0xE11000, 0xE34000, 0xE38000" in t
               and "REGION_END = 0xF00000" in t and "DB_ENTRY = 0x60002000, 0x60E00000" in t)
        ok &= "0x60E10000u }" in c and "lo = 0x60E00000u, hi = 0x60F00000u" in c and "m->magic != 0x524F4244u" in c
    else:
        print("(no TonexPedal probe/ next to this checkout: loader check skipped)")
    print(("ok   " if ok else "FAIL ") + "dual boot layout: pedal_dualboot.h, flash_ops.rs, dualboot.c, make_dualboot_image.py")
    return bool(ok)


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
    print("== dual boot constants")
    failed += not dualboot_constants_ok()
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
