#!/usr/bin/env python3
"""Build the TONEX Pedal dual boot flash image: your own verified full 16 MiB flash backup with
  * IK's IVT entry word (0x1004) changed 0x60002000 -> 0x60E00000 (nothing else of IK changes),
  * the loader dualboot.bin at 0xE00000 (its config word "mode" patched in),
  * optionally the OpenRig payload: header 0xE10000, firmware 0xE11000, a2lite.namb 0xE34000, cold 0xE38000.

  python3 -I make_dualboot_image.py MODE BACKUP.bin [--no-openrig]    MODE = probe | select | ik | openrig
  python3 -I make_dualboot_image.py selftest

Output pedal_dualboot_MODE.bin (16 MiB) + .sha256 next to the backup, and the list of 64 KiB blocks a
flash writer has to write: blocks 0..3 (IK's start; also undoes a single-boot OpenRig install) plus every
block that differs from the backup. 0xE00000..0xEFFFFF must be empty (0xFF) in the backup. The loader is
built by build.sh. The backup is only read, and it never leaves your machine: do not share it.
"""
import hashlib
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
LOADER = os.path.join(HERE, "dualboot.bin")
NAM_A2 = os.path.join(HERE, "..")
FW = os.path.join(NAM_A2, "fw", "build_pedal", "openrig_pedal.bin")
COLD = os.path.join(NAM_A2, "fw", "build_pedal", "openrig_pedal.cold.bin")
NAMB = os.path.join(NAM_A2, "deps", "tone3000-embedded", "weights", "a2lite.namb")

MODES = {"probe": 0, "select": 1, "ik": 2, "openrig": 3}
LOADER_OFF, META_OFF, FW_OFF, NAMB_OFF, COLD_OFF = 0xE00000, 0xE10000, 0xE11000, 0xE34000, 0xE38000
REGION_END = 0xF00000
FW_MAX, NAMB_MAX, COLD_MAX = 0x21800 - 0x40, 0x2000, 0x2027D000 - 0x20260000
IK_ENTRY, DB_ENTRY = 0x60002000, 0x60E00000
BLOCK = 0x10000


def a4(b):
    return b + bytes(-len(b) % 4)


def sum32(b):
    return sum(struct.unpack(f"<{len(b) // 4}I", b)) & 0xFFFFFFFF


def build(backup, loader, mode, fw=None, namb=None, cold=None):
    img = bytearray(backup)
    if len(img) != 0x1000000 or img[:4] != b"FCFB":
        raise SystemExit("backup is not a 16 MiB flash image with an FCB")
    hdr, entry = struct.unpack_from("<2I", img, 0x1000)
    if hdr & 0xFF != 0xD1 or entry != IK_ENTRY:
        raise SystemExit(f"IVT at 0x1000 is not IK's (hdr {hdr:#x}, entry {entry:#x})")
    if img[LOADER_OFF:REGION_END] != b"\xff" * (REGION_END - LOADER_OFF):
        raise SystemExit("0xE00000..0xEFFFFF is not empty in the backup")
    if len(loader) > META_OFF - LOADER_OFF or struct.unpack_from("<I", loader, 0x100)[0] != 0x46434244:
        raise SystemExit("loader too large or without its DBCF config at 0x100")
    vec_sp, vec_pc = struct.unpack_from("<2I", loader, 0)
    if vec_sp != 0x2027FF00 or vec_pc & 0xFFFF0001 != 0x60E00001:
        raise SystemExit(f"loader vectors look wrong: {vec_sp:#x} {vec_pc:#x}")
    ld = bytearray(loader)
    struct.pack_into("<I", ld, 0x104, MODES[mode])
    if struct.unpack_from("<I", ld, 0x10C)[0] != IK_ENTRY or struct.unpack_from("<I", ld, 0x110)[0] != 0x60000000 + META_OFF:
        raise SystemExit("loader config does not match this layout")
    struct.pack_into("<I", img, 0x1004, DB_ENTRY)
    img[LOADER_OFF:LOADER_OFF + len(ld)] = ld
    if fw is not None:
        fw, namb, cold = a4(fw), a4(namb), a4(cold)
        if len(fw) > FW_MAX or len(namb) > NAMB_MAX or len(cold) > COLD_MAX or cold[:4] != b"COLD":
            raise SystemExit("OpenRig payload too large or cold blob without 'COLD'")
        if FW_OFF + len(fw) > NAMB_OFF or NAMB_OFF + len(namb) > COLD_OFF or COLD_OFF + len(cold) > REGION_END:
            raise SystemExit("OpenRig payload parts overlap")
        a = lambda off: 0x60000000 + off
        meta = struct.pack("<11I", 0x524F4244, a(FW_OFF), 0x20220040, len(fw), a(NAMB_OFF), 0x2027D000, len(namb),
                           0x20220041, a(COLD_OFF), len(cold), (sum32(fw) + sum32(namb) + sum32(cold)) & 0xFFFFFFFF)
        img[META_OFF:META_OFF + len(meta)] = meta
        img[FW_OFF:FW_OFF + len(fw)] = fw
        img[NAMB_OFF:NAMB_OFF + len(namb)] = namb
        img[COLD_OFF:COLD_OFF + len(cold)] = cold
    blocks = sorted(set(range(0, 4 * BLOCK, BLOCK)) |
                    {o for o in range(0, len(img), BLOCK) if img[o:o + BLOCK] != backup[o:o + BLOCK]})
    return bytes(img), blocks


def selftest():
    bk = bytearray(b"\xff" * 0x1000000)
    bk[:4] = b"FCFB"
    struct.pack_into("<2I", bk, 0x1000, 0x412000D1, IK_ENTRY)
    bk[0x2000:0x89000] = bytes((i * 13) & 0xFF for i in range(0x87000))
    ld = bytearray(0x300)
    struct.pack_into("<2I", ld, 0, 0x2027FF00, 0x60E00115)
    struct.pack_into("<5I", ld, 0x100, 0x46434244, 0, 1500, IK_ENTRY, 0x60E10000)
    img, blocks = build(bytes(bk), bytes(ld), "select", b"\x11" * 1000, b"\x22" * 99, b"COLD" + b"\x33" * 50)
    ok = struct.unpack_from("<I", img, 0x1004)[0] == DB_ENTRY and struct.unpack_from("<I", img, 0xE00104)[0] == 1
    diff = [i for i in range(len(img)) if img[i] != bk[i]]
    ok &= all(0x1004 <= i < 0x1008 or i >= LOADER_OFF for i in diff)      # IK touched only in the entry word
    ok &= blocks == [0, 0x10000, 0x20000, 0x30000, 0xE00000, 0xE10000, 0xE30000]
    m = struct.unpack_from("<11I", img, META_OFF)
    ok &= m[0] == 0x524F4244 and m[3] == 1000 and m[6] == 100 and m[9] == 56
    ok &= m[10] == (sum32(img[FW_OFF:FW_OFF + 1000]) + sum32(img[NAMB_OFF:NAMB_OFF + 100]) + sum32(img[COLD_OFF:COLD_OFF + 56])) & 0xFFFFFFFF
    img2, blocks2 = build(bytes(bk), bytes(ld), "probe")
    ok &= blocks2 == [0, 0x10000, 0x20000, 0x30000, 0xE00000] and img2[META_OFF:META_OFF + 4] == b"\xff" * 4
    for bad in ("entry", "region"):                                       # refusals
        b2 = bytearray(bk)
        if bad == "entry":
            struct.pack_into("<I", b2, 0x1004, DB_ENTRY)
        else:
            b2[0xE80000] = 0
        try:
            build(bytes(b2), bytes(ld), "probe")
            ok = False
        except SystemExit:
            pass
    print("make_dualboot_image self-test:", "ok" if ok else "FAIL")
    return ok


if __name__ == "__main__":
    args = sys.argv[1:]
    if args == ["selftest"]:
        sys.exit(0 if selftest() else 1)
    paths = [a for a in args[1:] if not a.startswith("--")]
    if not args or args[0] not in MODES or len(paths) != 1:
        raise SystemExit(__doc__)
    mode = args[0]
    backup = open(paths[0], "rb").read()
    payload = None if "--no-openrig" in args else [open(p, "rb").read() for p in (FW, NAMB, COLD)]
    img, blocks = build(backup, open(LOADER, "rb").read(), mode, *(payload or []))
    out = os.path.join(os.path.dirname(os.path.abspath(paths[0])), f"pedal_dualboot_{mode}.bin")
    sha = hashlib.sha256(img).hexdigest()
    with open(out, "wb") as f:
        f.write(img)
    with open(out + ".sha256", "w") as f:
        f.write(f"{sha}  {os.path.basename(out)}\n")
    print(f"{out}: sha256 {sha}")
    if payload:
        print("OpenRig payload: fw {} B (sha {}), namb {} B, cold {} B".format(
            len(payload[0]), hashlib.sha256(payload[0]).hexdigest()[:12], len(payload[1]), len(payload[2])))
    print("blocks to write: " + ",".join(f"0x{b:06X}" for b in blocks))
