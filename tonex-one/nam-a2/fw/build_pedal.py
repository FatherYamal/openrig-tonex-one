#!/usr/bin/env python3
"""TONEX Pedal port, step 1: build the OpenRig DSP firmware for the Pedal and boot it into RAM over SDP.

This script itself never writes flash: SDP only writes OCRAM 0x2022xxxx-0x2027xxxx. The full build links
qspi_ro.c, so the firmware it boots can back up the flash (SysEx 0x40-0x44, 0x49), install / restore it from the
OpenRig app (0x45-0x48, 0x4A) and save presets (to 0xF00000.., clear of IK's data; see qspi_ro.h).
--minimal keeps pedal_stubs.c's "no flash" qspi stand-in. The One's SDRAM "cold" code window
is linked at ITCM 0x14000 (free top of ITCM; board_pedal.c copies it there at boot).
Toolchain: arm-none-eabi-gcc on PATH (Homebrew; no newlib needed, see pedal_sysinc/).

  python3 build_pedal.py --build-only
  python3 build_pedal.py            # build, then boot (pedal must be in SDP mode: B held while 9 V goes on)
  python3 build_pedal.py --minimal  # audio path only (main_pedal.c), see --status
  python3 build_pedal.py --status   # read the status / fault / SDRAM blocks over SDP (pedal back in SDP mode)
  --no-sdram                        # leave the 32 MB SDRAM off. By default the firmware brings it up at boot
                                    # (sdram_pedal.c: self-tested, falls back to "no SDRAM" on any failure, audio
                                    # carries on; looper, Freeze, NAM align, 2 s delays). --sdram is accepted (default).
  --no-cold-move                    # keep the link as it was (no pedal_cold.py section moves)
  --assets                          # also copy the build into the app (software/assets/firmware/tonex_pedal*.bin),
                                    # the image the app's Step 3 installs on a Pedal (full build, with SDRAM)
"""
import os, struct, subprocess, sys, time

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
ROOT_DIR   = os.path.abspath(os.path.join(SCRIPT_DIR, ".."))
PROBE_DIR  = os.environ.get("PEDAL_PROBE_DIR", os.path.abspath(os.path.join(ROOT_DIR, "..", "..", "..", "probe")))

GCC, OBJCOPY, SIZE = "arm-none-eabi-gcc", "arm-none-eabi-objcopy", "arm-none-eabi-size"
BASE_ADDR = 0x20220000
NAMB_ADDR = 0x2027D000
NAMB_PATH = os.path.join(ROOT_DIR, "deps", "tone3000-embedded", "weights", "a2lite.namb")
FMAXF_H   = os.path.join(ROOT_DIR, "bench", "inline_fmaxf.h")
LINK_LD   = os.path.join(SCRIPT_DIR, "link_fw.ld")
OCRAM_IMAGE_MAX = 0x21800
PASS1_OCRAM_LEN = 0x30000   # pass 1 only (see build()): the final link keeps OCRAM_IMAGE_MAX
STATUS_ADDR, FAULT_ADDR = 0x2027C900, 0x2027C800
SDRAM_REC_ADDR, SDRAM_REC_MAGIC = 0x2027C880, 0x52445350   # sdram_pedal.c boot record ("PSDR")
SDRAM_BUILD = "--no-sdram" not in sys.argv   # default since 2026-12-10 (flash boot with SDRAM)
if SDRAM_BUILD is False and "--sdram" in sys.argv:
    raise SystemExit("--sdram and --no-sdram together")
# Must match cold.h / board_pedal.c
COLD_WIN_BASE, COLD_WIN_SIZE = 0x00014000, 0xC000
COLD_STAGING_ADDR, COLD_STAGING_MAX = 0x20260000, 0x2027D000 - 0x20260000
COLD_PRELOAD_FLAG_ADDR, COLD_MAGIC = 0x2027C020, 0x444C4F43

COMMON_FLAGS = [
    "-mcpu=cortex-m7", "-mthumb", "-mfpu=fpv5-sp-d16", "-mfloat-abi=hard",
    "-ffreestanding", "-fno-builtin", "-fno-tree-loop-distribute-patterns",
    "-DNAM_A2LITE_MAX_BUFFER_SIZE=48", "-DOPENRIG_BOARD_PEDAL",
    "-isystem", os.path.join(SCRIPT_DIR, "pedal_sysinc"),
    "-Wall", "-Wextra", "-ffunction-sections",
] + (["-DOPENRIG_PEDAL_SDRAM"] if SDRAM_BUILD else [])

D = lambda n: os.path.join(SCRIPT_DIR, n)
ENG = os.path.join(ROOT_DIR, "deps", "tone3000-embedded")
# Full build: the One's main.c (editor SysEx, presets, MIDI map) with pedal_stubs.c standing in for the
# flash / UI / USB-host modules. --minimal: main_pedal.c (audio path + REBOOT_TO_SDP only, SDP status block).
MAIN_FULL = [("main.c", D("main.c"), ["-Os"]), ("pedal_stubs.c", D("pedal_stubs.c"), ["-Os", "-DPEDAL_QSPI_RO"]),
             ("qspi_ro.c", D("qspi_ro.c"), ["-Os"]), ("autosave.c", D("autosave.c"), ["-Os"])]
MAIN_MIN = [("main_pedal.c", D("main_pedal.c"), ["-Os"]), ("pedal_stubs.c", D("pedal_stubs.c"), ["-Os"])]
SOURCES = [
    ("board_pedal.c", D("board_pedal.c"), ["-Os"]),
] + ([("sdram_pedal.c", D("sdram_pedal.c"), ["-Os"])] if SDRAM_BUILD else []) + [
    ("cold_stub.c",   D("cold_stub.c"),   ["-Os"]),
    ("codec_pedal.c", D("codec_pedal.c"), ["-O2"]),
    ("usb_dev.c",     D("usb_dev.c"),     ["-Os"]),
    ("controller_proto.c", D("controller_proto.c"), ["-Os", "-fno-tree-switch-conversion"]),
    ("fx.c",          D("fx.c"),          ["-O3", "-ffast-math", "-mfp16-format=ieee"]),  # half-float delay / reverb storage
    ("comp.c",        D("comp.c"),        ["-O2", "-ffast-math"]),
    ("amp_sim.c",     D("amp_sim.c"),     ["-O3", "-ffast-math"]),
    ("cab_ir.c",      D("cab_ir.c"),      ["-O3", "-ffast-math"]),
    ("tuner.c",       D("tuner.c"),       ["-O3", "-ffast-math"]),
    ("dsp.c",         D("dsp.c"),         ["-O3", "-ffast-math"]),
    ("freeze.c",      D("freeze.c"),      ["-O3", "-ffast-math"]),
    ("acoustic.c",    D("acoustic.c"),    ["-O3", "-ffast-math"]),
    ("looper.c",      D("looper.c"),      ["-Os"]),
    ("feedback.c",    D("feedback.c"),    ["-O2", "-ffast-math"]),
    ("nam_loader.c",  D("nam_loader.c"),  ["-Os"]),
    ("namb_reader.c", os.path.join(ENG, "namb", "namb_reader.c"), ["-Os"]),
    ("nam_a2lite.c",  os.path.join(ENG, "engines", "cortex-m7", "a2lite", "nam_a2lite.c"),
     ["-O3", "-ffast-math", "-include", FMAXF_H]),
]


def run(cmd):
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    out = "\n".join(l for l in r.stdout.splitlines() if "RWX" not in l)
    if out.strip():
        print(out.strip())
    if r.returncode != 0:
        raise SystemExit(r.returncode)


def build():
    sys.path.insert(0, SCRIPT_DIR)
    import build_and_boot as bb                       # reuse the loader-table generator only
    build_dir = os.path.join(SCRIPT_DIR, "build_pedal")
    os.makedirs(build_dir, exist_ok=True)
    bb.gen_nam_loader_table(build_dir)
    objs = []
    for name, src, extra in (MAIN_MIN if "--minimal" in sys.argv else MAIN_FULL) + SOURCES:
        obj = os.path.join(build_dir, name.replace(".c", ".o"))
        inc = ["-I", build_dir] if name == "nam_loader.c" else []
        print(f"CC {name}")
        run([GCC] + COMMON_FLAGS + extra + inc + ["-c", src, "-o", obj])
        objs.append(obj)
    elf = os.path.join(build_dir, "openrig_pedal.elf")
    bin_path = os.path.join(build_dir, "openrig_pedal.bin")
    # Pedal linker script: link_fw.ld with the cold window moved from SDRAM to low OCRAM.
    ld = open(LINK_LD).read()
    old = "SDRAM (rwx) : ORIGIN = 0x80000000, LENGTH = 0x10000"
    if old not in ld:
        raise SystemExit("link_fw.ld changed shape: update the Pedal linker-script patch")
    ld = ld.replace(old, f"SDRAM (rwx) : ORIGIN = 0x{COLD_WIN_BASE:08X}, LENGTH = 0x{COLD_WIN_SIZE:X}")
    pedal_ld = os.path.join(build_dir, "link_pedal.ld")
    open(pedal_ld, "w").write(ld)
    # Pass 1 only feeds pedal_cold.choose(): a roomier OCRAM (USB DMA moved out of its way) so it links
    # even when the code still has to move into the cold window to fit (upstream v1.4.81+).
    old_oc, old_usb = "OCRAM (rwx) : ORIGIN = 0x20220000, LENGTH = 0x21800", "USBDMA(rwx) : ORIGIN = 0x20241800"
    if old_oc not in ld or old_usb not in ld:
        raise SystemExit("link_fw.ld changed shape: update the Pedal pass-1 linker-script patch")
    pass1_ld = os.path.join(build_dir, "link_pedal_pass1.ld")
    open(pass1_ld, "w").write(ld.replace(old_oc, f"OCRAM (rwx) : ORIGIN = 0x20220000, LENGTH = 0x{PASS1_OCRAM_LEN:X}")
                                .replace(old_usb, f"USBDMA(rwx) : ORIGIN = 0x{0x20220000 + PASS1_OCRAM_LEN:08X}"))
    # Link, then move OCRAM functions that never run before the cold copy into the ITCM cold window
    # (pedal_cold.py proves that on the final ELF) and link again.
    import pedal_cold
    link = lambda ld_path=pedal_ld: run([GCC] + COMMON_FLAGS + ["-nostdlib", "-Wl,--gc-sections", "-T", ld_path]
                                        + objs + ["-o", elf])
    print("LD openrig_pedal.elf (pass 1)")
    link(pedal_ld if "--no-cold-move" in sys.argv else pass1_ld)
    if "--no-cold-move" not in sys.argv:
        cold_now = int(subprocess.run(["arm-none-eabi-nm", elf], capture_output=True, text=True).stdout
                       .split(" T __cold_end")[0].split()[-1], 16) - COLD_WIN_BASE
        budget = min(COLD_WIN_SIZE, COLD_STAGING_MAX) - cold_now - pedal_cold.COLD_MARGIN
        names, _ = pedal_cold.choose(elf, budget, ocram_hi=0x20220000 + PASS1_OCRAM_LEN)
        moved = pedal_cold.rename(objs, names)
        print(f"cold move: {len(moved)} functions into the ITCM cold window: {', '.join(moved)}")
        print("LD openrig_pedal.elf (pass 2)")
        link()
    n_hot = pedal_cold.verify(elf, min(COLD_WIN_SIZE, COLD_STAGING_MAX))
    print(f"cold check: ok, {n_hot} functions run before the cold copy and none of them is in the window")
    syms = subprocess.run(["arm-none-eabi-nm", elf], capture_output=True, text=True).stdout.split()
    if "_start" not in syms or syms[syms.index("_start") - 2] != f"{BASE_ADDR + 0x40:08x}":
        raise SystemExit("_start is not at BASE + 0x40 (the IVT entry)")
    if syms[syms.index("__cold_start") - 2] != f"{COLD_WIN_BASE:08x}":
        raise SystemExit("cold window is not at the ITCM base")
    hdr = subprocess.run(["arm-none-eabi-objdump", "-h", elf], capture_output=True, text=True).stdout.split()
    for sec in (".itcm", ".noinit_itcm"):                 # the cold window must sit above both
        i = hdr.index(sec)
        if int(hdr[i + 2], 16) + int(hdr[i + 1], 16) > COLD_WIN_BASE:
            raise SystemExit(f"{sec} reaches into the ITCM cold window")
    cold_path = bin_path.replace(".bin", ".cold.bin")
    run([OBJCOPY, "-O", "binary", "--remove-section=.text.cold", elf, bin_path])
    run([OBJCOPY, "-O", "binary", "--only-section=.text.cold", elf, cold_path])
    run([SIZE, "-A", elf])
    cold_len = os.path.getsize(cold_path)
    print("SDRAM: " + ("brought up at boot, falls back to none on failure (--no-sdram leaves it off)" if SDRAM_BUILD
                       else "not used (--no-sdram)"))
    print(f"OCRAM image {os.path.getsize(bin_path)} bytes (max {OCRAM_IMAGE_MAX - 0x40}), "
          f"cold {cold_len} bytes (max {min(COLD_WIN_SIZE, COLD_STAGING_MAX)})")
    if cold_len > min(COLD_WIN_SIZE, COLD_STAGING_MAX):
        raise SystemExit("cold blob too big")
    return bin_path


def build_ivt(code):
    sz = ((0x40 + len(code) + 0xFF) // 0x100) * 0x100
    img = bytearray(sz)
    img[0:0x20] = struct.pack("<8I", 0x402000D1, BASE_ADDR + 0x41, 0, 0, BASE_ADDR + 0x20, BASE_ADDR, 0, 0)
    img[0x20:0x2C] = struct.pack("<3I", BASE_ADDR, sz, 0)
    img[0x40:0x40 + len(code)] = code
    return bytes(img)


def boot(bin_path):
    sys.path.insert(0, PROBE_DIR)
    from sdp import Sdp
    img = build_ivt(open(bin_path, "rb").read())
    namb = open(NAMB_PATH, "rb").read()
    if len(img) > OCRAM_IMAGE_MAX:
        raise SystemExit(f"refusing RAM boot: image {len(img)} > {OCRAM_IMAGE_MAX}")
    assert NAMB_ADDR + len(namb) <= 0x2027F000, "NAM blob would reach the ROM stack area"
    s = Sdp()
    hab, stat = s.error_status()
    print(f"SDP: HAB 0x{hab:08X}, status 0x{stat:08X}")
    s.write32(FAULT_ADDR, 0)
    s.write32(STATUS_ADDR, 0)
    s.write32(SDRAM_REC_ADDR, 0)
    cold = open(bin_path.replace(".bin", ".cold.bin"), "rb").read()
    assert cold[:4] == struct.pack("<I", COLD_MAGIC) and len(cold) <= COLD_STAGING_MAX
    s.write32(COLD_PRELOAD_FLAG_ADDR, 0)
    s.write_file(COLD_STAGING_ADDR, cold + bytes(-len(cold) % 4))
    s.write_file(NAMB_ADDR, namb)
    s.write_file(BASE_ADDR, img)
    s.write32(COLD_PRELOAD_FLAG_ADDR, COLD_MAGIC)       # last, as build_and_boot.py does
    print(f"uploaded cold ({len(cold)} B), a2lite.namb ({len(namb)} B) and firmware ({len(img)} B) to OCRAM; jumping")
    s.jump(BASE_ADDR)
    s.close()


SDRAM_STAGES = {0: "up", 1: "PLL2 did not lock", 2: "SEMC clock divider stayed busy", 3: "SEMC never idle",
                4: "precharge command failed", 5: "auto-refresh command failed", 6: "mode-register command failed",
                7: "data bus test (detail = wrong bits)",
                8: "address test (detail = address line offset; a part that mirrors gives its real size, "
                   "0x1000000 = 16 MB)", 9: "pattern test (detail = offset)",
                0x81: "stopped during pad setup / IP commands (hang or fault there)",
                0x82: "stopped during the self-test (hang or fault there)"}


def sdram_pre_text(pre):
    """sdram_pedal.c's record word 7: what the firmware found at entry (bit 31 = the field is there)."""
    if not pre & (1 << 31):
        return ""
    clock = "SEMC clock already set, left alone" if pre & 1 else "SEMC clock set by the firmware"
    semc = "SDRAM already running (boot DCD)" if pre & 2 else "SEMC off"
    return f" [at entry: {clock}; {semc}]"


def sdram_record_text(sd):
    """One line for sdram_pedal.c's boot record (magic, ok, stage, detail, size, test us, SEMC_INTR, entry)."""
    if sd[0] != SDRAM_REC_MAGIC:
        return "SDRAM: no record (--no-sdram build, or the pedal did not get that far)"
    ok, stage, detail, size, us, intr = sd[1:7]
    pre = sdram_pre_text(sd[7])
    if ok == 1:
        return f"SDRAM: up, {size >> 20} MB, self-test {us} us{pre}"
    what = SDRAM_STAGES.get(stage, f"stage {stage}")
    extra = f", detail 0x{detail:X}" if 7 <= stage < 0x80 else ""
    if stage >= 0x80:
        return f"SDRAM: boot stopped there ({what}); SEMC_INTR 0x{intr:X}{pre}. Use build_pedal.py --no-sdram."
    return f"SDRAM: DOWN ({what}{extra}); window {size >> 20} MB, SEMC_INTR 0x{intr:X}{pre}. Audio runs without it."


def status():
    sys.path.insert(0, PROBE_DIR)
    from sdp import Sdp
    s = Sdp()
    f = s.read_regs(FAULT_ADDR, 8)
    st = s.read_regs(STATUS_ADDR, 16)
    sd = s.read_regs(SDRAM_REC_ADDR, 8)
    s.close()
    print(sdram_record_text(sd))
    if f[0] == 0x544C4650:
        if f[1] == 3:
            why = {1: "host did not set the preload flag", 2: "linked for another window", 3: "bad length",
                   4: "no COLD magic at the staging address", 5: "copy did not verify",
                   6: "flash boot, but no cold blob at flash 0x28000"}.get(f[6], f[6])
            print(f"FAULT: cold blob missing ({why}); the Pedal build cannot run without it")
            f = None
    if f is None:
        pass
    elif f[0] == 0x544C4650:
        kind = {1: "CPU fault", 2: "unexpected IRQ"}.get(f[1], f[1])
        print(f"FAULT: {kind}, IPSR {f[2]} (IRQ {f[2] - 16 if f[2] >= 16 else '-'}), CFSR 0x{f[3]:08X}, "
              f"HFSR 0x{f[4]:08X}, BFAR 0x{f[5]:08X}, PC 0x{f[6]:08X}, LR 0x{f[7]:08X}")
    else:
        print("no fault record")
    if st[0] != 0x31445050:
        print(f"no status block (0x{st[0]:08X})")
        return
    names = ["magic", "stage", "loops", "blocks", "G_q16", "cal_n", "switches", "usb_cfg", "rx_frames",
             "rx_ovr", "i2c_ok", "pll", "in_pk_u", "out_pk_u", "slot_mask"]
    for n, v in zip(names, st):
        print(f"  {n:10s} {v} (0x{v:08X})")
    print(f"  G = {st[4] / 65536:.4f}, calibrated {st[5] >> 31}, cal samples {st[5] & 0x7FFFFFFF}")


if __name__ == "__main__":
    if "--status" in sys.argv:
        status()
        sys.exit(0)
    b = build()
    if "--assets" in sys.argv:
        if "--minimal" in sys.argv or not SDRAM_BUILD:
            raise SystemExit("--assets takes the default full build only (with SDRAM)")
        import shutil
        dst = os.path.join(ROOT_DIR, "..", "software", "assets", "firmware")
        shutil.copyfile(b, os.path.join(dst, "tonex_pedal.bin"))
        shutil.copyfile(b.replace(".bin", ".cold.bin"), os.path.join(dst, "tonex_pedal.cold.bin"))
        print("copied to software/assets/firmware/tonex_pedal.bin, tonex_pedal.cold.bin")
    if "--build-only" not in sys.argv:
        boot(b)
