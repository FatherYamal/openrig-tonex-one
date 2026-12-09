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
test_sdram_clk.c      when sdram_pedal.c leaves the SEMC clock alone (pedal_sdram_clk.h): only for the clock IK's
                      boot DCD leaves on a flash boot (SDRAM already running) or the one it would set itself.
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
test_freeze_chunks.c  the Pedal's Audio Freeze copies its snapshot 480 samples per block (15 blocks, uncached SDRAM;
                      one block took 127 % CPU), exactly the 150 ms before the trigger; early second press /
                      release cancels it.
test_onoff_ramp.c     Delay / Reverb input ramps over 5 ms when the block goes off or on (Trails on, Bypass):
                      no step comes back in the echoes (OPENRIG_CLICKLESS_BLOCKS, Pedal build only).
test_looper_32mb.c    looper memory on the Pedal's 32 MB after the other SDRAM users; not ready without SDRAM.
test_dsp_merge.c      dsp.c where upstream v1.4.81+ meets the port: background order (switch, cab build, late
                      NAM warm-up, tidy), a NAM switched on while warming waits unheard then fades in, the
                      Feedbacker fades out on its own when off, the ping's CPU peak.
app constants         the app's no-SDRAM delay curve (app/src/tonex.rs) still matches fx.c.
Pedal SysEx / ping    main.c (not buildable on the host): the 0x04 / 0x05 filter heads handle_sysex_cmd, the
                      controller protocol (v1.3.46) adds no 0x04 / 0x05, the ping keeps the peak at bytes 23, 24.
Pedal SDRAM default   build_pedal.py brings SDRAM up unless --no-sdram and --assets refuses a build without it;
                      sdram_pedal.c checks the clock (pedal_sdram_clk.h) before touching it and records the entry state.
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
HEADER_ONLY = {"test_dualgain.c", "test_sdram.c", "test_sdram_clk.c", "test_cold_src.c", "test_dualboot.c"}
# Tests that compile a whole firmware file with fakes for only what they reach: the rest stays unresolved.
UNRESOLVED_OK = {"test_dsp_merge.c": ["-Wl,-undefined,dynamic_lookup"] if sys.platform == "darwin"
                 else ["-Wl,--unresolved-symbols=ignore-all"]}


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


def pedal_sysex_ok():
    """main.c (ARM asm, not built on the host): the Pedal's SysEx filter sits at the top of handle_sysex_cmd
    (upstream v1.3.46 split handle_sysex, the gate calls it for every command), the controller protocol's
    own commands (handle_proto_cmd) never use 0x04 / 0x05, and the ping keeps its 26 bytes with the CPU
    peak and its switch state at 23 / 24 (the app reads them there)."""
    src = open(os.path.join(FW, "main.c")).read()
    proto = open(os.path.join(FW, "controller_proto.h")).read()
    ok = True
    m = re.search(r"static void handle_sysex_cmd\(uint8_t cmd, const uint8_t \*p, int plen\) \{\n(.*?)\n    if \(cmd == 0x01u\)",
                  src, re.S)
    filt = "#ifdef OPENRIG_BOARD_PEDAL" in (m.group(1) if m else "") and \
        "if (cmd == 0x04u || cmd == 0x05u) return;\n#endif" in (m.group(1) if m else "")
    ok &= bool(filt)
    calls = re.findall(r"handle_sysex_cmd\(cmd, p, plen\)", src)
    ok &= len(calls) >= 1 and "static void handle_sysex(const uint8_t *buf, int len)" in src
    cmds = {int(v, 16) for v in re.findall(r"PROTO_CMD_\w+\s*=\s*0x([0-9A-Fa-f]+)", proto)}
    ok &= not ({0x04, 0x05} & cmds)
    ping = re.search(r"static void send_ping_reply\(void\) \{(.*?)\n\}", src, re.S)
    body = ping.group(1) if ping else ""
    fields = re.search(r"uint8_t msg\[26\] = \{(.*?)\};", body, re.S)
    items = [l.split("/*")[0].strip() for l in fields.group(1).splitlines()] if fields else []
    items = [x for it in items for x in it.split(",") if x.strip()] if items else []
    ok &= len(items) == 26 and items[23].strip() == "(uint8_t)peak" and items[24].strip() == "peak_sw & 7u" \
        and items[25].strip() == "0xF7"
    print(("ok   " if ok else "FAIL ") + "main.c: Pedal SysEx filter (0x04, 0x05) on every path, ping 26 bytes (peak at 23, 24)")
    return bool(ok)


def pedal_quiet_flash_ok():
    """main.c: on the Pedal every preset-bank and header write fades the output out and back in
    (QUIET_FLASH_BEGIN / END around the writes, balanced). PRESET_SET_NAME, CLEAR_SLOT and SLOT_DRAFT 0
    schedule one bank save instead of writing at once (the One keeps the immediate saves and SLOT_DRAFT
    writes nothing), only on firmware run from flash, and the 100 Hz tick writes it."""
    src = open(os.path.join(FW, "main.c")).read()
    ok = True
    save = re.search(r"COLD_TEXT static int persist_save_to_flash\(void\) \{(.*?)\n\}\n", src, re.S)
    body = save.group(1) if save else ""
    ok &= body.count("QUIET_FLASH_BEGIN();") == 1 and body.count("QUIET_FLASH_END();") == 1
    ok &= body.find("QUIET_FLASH_BEGIN();") < body.find("qspi_write_sector_verified") < body.rfind("QUIET_FLASH_END();")
    ok &= "g_bank_save_pending = 0u;" in body
    hdr = re.search(r"COLD_TEXT static uint8_t persist_save_header_settings\(void\) \{(.*?)\n\}\n", src, re.S)
    hb = hdr.group(1) if hdr else ""
    ok &= re.search(r"QUIET_FLASH_BEGIN\(\);\s*res = qspi_write_sector_verified\([^;]*;\s*QUIET_FLASH_END\(\);", hb, re.S) is not None
    name = re.search(r"case PROTO_CMD_PRESET_SET_NAME: \{(.*?)\n    \}", src, re.S)
    nb = name.group(1) if name else ""
    ped = re.search(r"#ifdef OPENRIG_BOARD_PEDAL(.*?)#else(.*?)#endif", nb, re.S)
    ok &= bool(ped) and "bank_save_later();" in ped.group(1) and "persist_save_to_flash" not in ped.group(1) \
        and "persist_save_to_flash()" in ped.group(2)
    later = re.search(r"static void bank_save_later\(void\) \{(.*?)\n\}", src, re.S)
    lb = later.group(1) if later else ""
    ok &= lb.find("if (!g_booted_from_flash) return;") != -1 \
        and lb.find("if (!g_booted_from_flash) return;") < lb.find("g_bank_save_pending = 1u;")
    ok &= "#define BANK_SAVE_LATER()   bank_save_later()" in src and "#define BANK_SAVE_LATER()   ((void)0)" in src
    clr = re.search(r"cmd == 0x4Du && plen >= 1\) \{(.*?)\n    \} else if", src, re.S)
    cb = clr.group(1) if clr else ""
    cped = re.search(r"#ifdef OPENRIG_BOARD_PEDAL(.*?)#else(.*?)#endif", cb, re.S)
    ok &= bool(cped) and "bank_save_later();" in cped.group(1) and "persist_save_to_flash" not in cped.group(1) \
        and "persist_save_to_flash()" in cped.group(2)
    drf = re.search(r"cmd == 0x3Eu && plen >= 2\) \{(.*?)\n    \} else if", src, re.S)
    db = drf.group(1) if drf else ""
    ok &= re.search(r"if \(p\[1\] & 1u\) g_draft_mask \|= [^;]*;\s*else \{ g_draft_mask &= [^;]*; BANK_SAVE_LATER\(\); \}", db) is not None
    ok &= re.search(r"if \(g_bank_save_pending && \(uint32_t\)\(tick_count - g_bank_save_tick\) >= BANK_SAVE_SETTLE\) \{\s*"
                    r"\(void\)persist_save_to_flash\(\);", src) is not None
    ok &= "#define QUIET_FLASH_BEGIN() ((void)0)" in src  # the One: no fade, no change
    print(("ok   " if ok else "FAIL ") + "main.c: Pedal bank / header writes fade out and in; names, clears, saved presets: one save once they settle")
    return bool(ok)


def pedal_sdram_default_ok():
    """The installed Pedal firmware (app Step 3, built by --assets) brings SDRAM up: SDRAM is the default build,
    --no-sdram leaves it out, --assets refuses that. sdram_pedal.c samples the clock state before anything is
    written, the first thing sdram_clock() does is keep a ready clock, and the record carries the entry state."""
    bp = open(os.path.join(FW, "build_pedal.py")).read()
    sd = open(os.path.join(FW, "sdram_pedal.c")).read()
    ok = 'SDRAM_BUILD = "--no-sdram" not in sys.argv' in bp
    ok &= '(["-DOPENRIG_PEDAL_SDRAM"] if SDRAM_BUILD else [])' in bp
    ok &= '([("sdram_pedal.c", D("sdram_pedal.c"), ["-Os"])] if SDRAM_BUILD else [])' in bp
    ok &= re.search(r'if "--assets" in sys\.argv:\s*if "--minimal" in sys\.argv or not SDRAM_BUILD:\s*raise SystemExit', bp) is not None
    ok &= '#include "pedal_sdram_clk.h"' in sd
    clk = re.search(r"static uint32_t sdram_clock\(void\) \{\n(.*?)\n", sd)
    ok &= bool(clk) and clk.group(1).strip() == "if (g_pre & PRE_CLOCK_READY) return ST_OK;"
    up = re.search(r"int pedal_sdram_up\(void\) \{(.*?)\n\}", sd, re.S)
    ub = up.group(1) if up else ""
    sample = ub.find("if (pedal_semc_clock_ready(CCM_ANALOG_PLL_SYS, CCM_ANALOG_PFD_528, CCM_CBCDR, CCM_CCGR3)) "
                     "g_pre |= PRE_CLOCK_READY;")
    ok &= 0 <= ub.find("g_pre = PRE_RECORD;") < sample < ub.find("sdram_clock()")
    ok &= "r[7] = g_pre;" in sd
    print(("ok   " if ok else "FAIL ") + "Pedal SDRAM by default (build_pedal.py, --assets), clock checked before it is touched")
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
            r = subprocess.run(cc + [src, "-lm", "-o", exe] + UNRESOLVED_OK.get(name, []), capture_output=True, text=True)
            if r.returncode != 0:
                print(r.stdout + r.stderr)
                failed += 1
                continue
            failed += subprocess.run([exe]).returncode != 0
    print("== test_sdram_cfg.py")
    failed += subprocess.run([sys.executable, os.path.join(HERE, "test_sdram_cfg.py")]).returncode != 0
    print("== app constants")
    failed += not app_constants_ok()
    print("== Pedal SysEx filter and ping")
    failed += not pedal_sysex_ok()
    print("== Pedal quiet flash writes")
    failed += not pedal_quiet_flash_ok()
    print("== Pedal SDRAM default")
    failed += not pedal_sdram_default_ok()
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
