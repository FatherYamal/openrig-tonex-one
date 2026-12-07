#!/usr/bin/env python3
"""TONEX Pedal port, step 1: build the OpenRig DSP firmware for the Pedal and boot it into RAM over SDP.

No flash access anywhere (no qspi_ro / autosave in the image, SDP WRITE_FILE to OCRAM only).
Toolchain: arm-none-eabi-gcc on PATH (Homebrew; no newlib needed, see pedal_sysinc/).

  python3 build_pedal.py --build-only
  python3 build_pedal.py            # build, then boot (pedal must be in SDP mode: B held while 9 V goes on)
  python3 build_pedal.py --status   # read the status / fault blocks over SDP (pedal back in SDP mode)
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
STATUS_ADDR, FAULT_ADDR = 0x2027C900, 0x2027C800

COMMON_FLAGS = [
    "-mcpu=cortex-m7", "-mthumb", "-mfpu=fpv5-sp-d16", "-mfloat-abi=hard",
    "-ffreestanding", "-fno-builtin", "-fno-tree-loop-distribute-patterns",
    "-DNAM_A2LITE_MAX_BUFFER_SIZE=48", "-DOPENRIG_NO_COLD", "-DOPENRIG_BOARD_PEDAL",
    "-isystem", os.path.join(SCRIPT_DIR, "pedal_sysinc"),
    "-Wall", "-Wextra", "-ffunction-sections",
]

D = lambda n: os.path.join(SCRIPT_DIR, n)
ENG = os.path.join(ROOT_DIR, "deps", "tone3000-embedded")
SOURCES = [
    ("main_pedal.c",  D("main_pedal.c"),  ["-Os"]),
    ("board_pedal.c", D("board_pedal.c"), ["-Os"]),
    ("codec_pedal.c", D("codec_pedal.c"), ["-O2"]),
    ("usb_dev.c",     D("usb_dev.c"),     ["-Os"]),
    ("fx.c",          D("fx.c"),          ["-O3", "-ffast-math"]),
    ("comp.c",        D("comp.c"),        ["-O2", "-ffast-math"]),
    ("amp_sim.c",     D("amp_sim.c"),     ["-O3", "-ffast-math"]),
    ("cab_ir.c",      D("cab_ir.c"),      ["-O3", "-ffast-math"]),
    ("tuner.c",       D("tuner.c"),       ["-O3", "-ffast-math"]),
    ("dsp.c",         D("dsp.c"),         ["-O3", "-ffast-math"]),
    ("freeze.c",      D("freeze.c"),      ["-O3", "-ffast-math"]),
    ("acoustic.c",    D("acoustic.c"),    ["-O3", "-ffast-math"]),
    ("looper.c",      D("looper.c"),      ["-Os"]),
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
    for name, src, extra in SOURCES:
        obj = os.path.join(build_dir, name.replace(".c", ".o"))
        inc = ["-I", build_dir] if name == "nam_loader.c" else []
        print(f"CC {name}")
        run([GCC] + COMMON_FLAGS + extra + inc + ["-c", src, "-o", obj])
        objs.append(obj)
    elf = os.path.join(build_dir, "openrig_pedal.elf")
    bin_path = os.path.join(build_dir, "openrig_pedal.bin")
    # Pedal linker script: link_fw.ld with namb_reader in OCRAM instead of the SDRAM cold window
    # (no SDRAM on this build), so nothing may land in .text.cold except its magic word.
    ld = open(LINK_LD).read()
    ld = ld.replace(" *namb_reader.o)", ")").replace("    *namb_reader.o(.text* .rodata*)\n", "")
    if "namb_reader" in ld:
        raise SystemExit("link_fw.ld changed shape: update the Pedal linker-script patch")
    pedal_ld = os.path.join(build_dir, "link_pedal.ld")
    open(pedal_ld, "w").write(ld)
    print("LD openrig_pedal.elf")
    run([GCC] + COMMON_FLAGS + ["-nostdlib", "-Wl,--gc-sections", "-T", pedal_ld] + objs + ["-o", elf])
    cold = [l for l in subprocess.run(["arm-none-eabi-nm", elf], capture_output=True, text=True).stdout.splitlines()
            if l.startswith("8000") and not l.endswith(("__cold_start", "__cold_end"))]
    if cold:
        raise SystemExit("code landed in the SDRAM cold window:\n" + "\n".join(cold))
    syms = subprocess.run(["arm-none-eabi-nm", elf], capture_output=True, text=True).stdout.split()
    if "_start" not in syms or syms[syms.index("_start") - 2] != f"{BASE_ADDR + 0x40:08x}":
        raise SystemExit("_start is not at BASE + 0x40 (the IVT entry)")
    run([OBJCOPY, "-O", "binary", "--remove-section=.text.cold", elf, bin_path])
    run([SIZE, "-A", elf])
    print(f"OCRAM image {os.path.getsize(bin_path)} bytes (max {OCRAM_IMAGE_MAX - 0x40})")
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
    s.write_file(NAMB_ADDR, namb)
    s.write_file(BASE_ADDR, img)
    print(f"uploaded a2lite.namb ({len(namb)} B) and firmware ({len(img)} B) to OCRAM; jumping")
    s.jump(BASE_ADDR)
    s.close()


def status():
    sys.path.insert(0, PROBE_DIR)
    from sdp import Sdp
    s = Sdp()
    f = s.read_regs(FAULT_ADDR, 8)
    st = s.read_regs(STATUS_ADDR, 16)
    s.close()
    if f[0] == 0x544C4650:
        kind = {1: "CPU fault", 2: "unexpected IRQ"}.get(f[1], f[1])
        print(f"FAULT: {kind}, IPSR {f[2]} (IRQ {f[2] - 16 if f[2] >= 16 else '-'}), CFSR 0x{f[3]:08X}, "
              f"HFSR 0x{f[4]:08X}, BFAR 0x{f[5]:08X}, MSP 0x{f[6]:08X}")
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
    if "--build-only" not in sys.argv:
        boot(b)
