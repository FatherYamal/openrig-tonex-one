#!/usr/bin/env python3
"""Host test: the TONEX Pedal SEMC settings in sdram_pedal.c, decoded and checked against the part.

Part: Winbond W9825G6KH-6I, 4 M x 4 banks x 16 bit = 32 MB, 13 row / 9 column address bits, CL 3 up to
166 MHz, 8192 refresh cycles per 64 ms.

Checks:
  - BR0 maps exactly 32 MB at 0x80000000 (the One's 16 MB window would hide the upper half);
  - SDRAMCR0: 16-bit port, burst 8, 9 column bits, CAS latency 3; mode register (IPTXDAT) agrees;
  - the SEMC clock from PLL2 PFD2 / SEMC_PODF is within the -6 grade's 166 MHz;
  - the refresh rate (SDRAMCR3 prescaler, timer, burst) meets 8192 rows / 64 ms with margin;
  - every other SEMC / pad value equals the One's sdram.c (same controller set-up, only the size differs);
  - if the local dump of the Pedal's own flash is present (probe/fwdump/flash_0_2M.bin, never shared), its
    boot DCD's SEMC writes equal sdram_pedal.c's. Skipped without the dump.
"""
import os
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
FW = os.path.abspath(os.path.join(HERE, "..", ".."))
DUMP = os.environ.get("PEDAL_FLASH_DUMP", os.path.abspath(os.path.join(FW, "..", "..", "..", "..", "probe",
                                                                       "fwdump", "flash_0_2M.bin")))
SEMC_MHZ_MAX = 166.0
SEMC_BASE = 0x402F0000
REGS = {"MCR": 0x00, "IOCR": 0x04, "BMCR0": 0x08, "BMCR1": 0x0C, "BR0": 0x10, "SDRAMCR0": 0x40,
        "SDRAMCR1": 0x44, "SDRAMCR2": 0x48, "SDRAMCR3": 0x4C, "DBICR0": 0x80, "DBICR1": 0x84,
        "IPCR1": 0x94, "IPCR2": 0x98}

fails = 0


def check(cond, msg):
    global fails
    print(("ok   " if cond else "FAIL ") + msg)
    fails += not cond


def semc_writes(path):
    """SEMC_<reg> = value assignments in a C file (the first one: the init order comes before any
    shut-down path), with names resolved through the file's #defines."""
    src = open(path).read()
    defs = {m[0]: int(m[1], 16) for m in re.findall(r"#define\s+(\w+)\s+(0x[0-9A-Fa-f]+)u", src)}
    out = {}
    for reg, val in re.findall(r"SEMC_(\w+)\s*=\s*(0x[0-9A-Fa-f]+u|\w+)\s*;", src):
        v = int(val.rstrip("u"), 16) if val.startswith("0x") else defs.get(val)
        if v is not None:
            out.setdefault(reg, v)
    m = re.search(r"SEMC_IPTXDAT\s*=\s*(0x[0-9A-Fa-f]+)u", src)
    out["IPTXDAT"] = int(m[1], 16) if m else None
    m = re.search(r"\(29u << PFD2_FRAC_SHIFT\)|\((\d+)u << PFD2_FRAC_SHIFT\)", src)
    out["PFD2_FRAC"] = 29 if m and m[1] is None else int(m[1]) if m else None
    m = re.search(r"CCM_CBCDR_SEMC_PODF\((\d)\);", src) or re.search(r"\|=.*CCM_CBCDR_SEMC_PODF\((\d)\)", src)
    out["SEMC_PODF"] = int(m[1]) if m else None
    out["_SDRAMCR3_last"] = [int(v, 16) for v in re.findall(r"SEMC_SDRAMCR3\s*=\s*(0x[0-9A-Fa-f]+)u", src)]
    return out


def bits(v, lo, n):
    return (v >> lo) & ((1 << n) - 1)


def main():
    p = semc_writes(os.path.join(FW, "sdram_pedal.c"))
    one = semc_writes(os.path.join(FW, "sdram.c"))
    one["BR0"] = 0x80000019   # SDRAM_BR0_16MB

    # BR0: base, memory size field MS (4 KB << MS), valid.
    br0 = p["BR0"]
    size = 4096 << bits(br0, 1, 5)
    check(br0 & 0xFFFFF000 == 0x80000000 and br0 & 1, f"BR0 0x{br0:08X}: base 0x80000000, valid")
    check(size == 32 << 20, f"BR0 window {size >> 20} MB = W9825G6KH 32 MB")
    sdram_h = open(os.path.join(FW, "sdram.h")).read()
    check("0x02000000u /* TONEX Pedal" in sdram_h, "sdram.h SDRAM_SIZE is 32 MB in the Pedal SDRAM build")

    cr0 = p["SDRAMCR0"]
    ps, bl, col, cl = bits(cr0, 0, 1), bits(cr0, 4, 3), bits(cr0, 8, 2), bits(cr0, 10, 2)
    check(ps == 1, "SDRAMCR0 port size 16 bit")
    check(bl == 3, "SDRAMCR0 burst length 8")
    check({0: 12, 1: 11, 2: 10, 3: 9}[col] == 9, "SDRAMCR0 9 column bits (512 columns)")
    check(cl == 3, "SDRAMCR0 CAS latency 3")
    mode = p["IPTXDAT"]
    check(bits(mode, 0, 3) == 3 and bits(mode, 4, 3) == 3, f"mode register 0x{mode:X}: burst 8, CL 3")

    pfd = 528.0 * 18 / p["PFD2_FRAC"]
    semc = pfd / (p["SEMC_PODF"] + 1)
    check(semc <= SEMC_MHZ_MAX, f"SEMC clock {semc:.1f} MHz <= {SEMC_MHZ_MAX} MHz (-6 grade at CL 3)")

    cr3 = p["_SDRAMCR3_last"]
    check(len(cr3) == 2 and cr3[0] & 1 == 0 and cr3[1] & 1 == 1, "refresh off during init, on after the mode set")
    cr3 = cr3[-1]
    rebl, prescale, rt = bits(cr3, 1, 3), bits(cr3, 8, 8), bits(cr3, 16, 8)
    period_cycles = (prescale or 256) * 16
    interval_us = (rt + 1) * period_cycles / semc       # +1: the slower reading of the reference manual
    per_row_us = interval_us / (rebl + 1)
    need_us = 64000.0 / 8192
    check(per_row_us <= need_us * 0.9,
          f"refresh: {rebl + 1} rows every {interval_us:.1f} us = {per_row_us:.2f} us/row <= {need_us:.2f} us - 10 %")

    same = [r for r in REGS if r != "BR0" and p.get(r) == one.get(r)]
    diff = [r for r in REGS if r != "BR0" and p.get(r) != one.get(r)]
    check(not diff, f"all SEMC registers but BR0 equal the One's sdram.c ({len(same)} compared)" +
          (f"; differ: {diff}" if diff else ""))
    check(p["PFD2_FRAC"] == one["PFD2_FRAC"] and p["SEMC_PODF"] == one["SEMC_PODF"], "SEMC clock as the One")

    if os.path.exists(DUMP):
        d = open(DUMP, "rb").read()
        ivt = struct.unpack_from("<8I", d, 0x1000)
        dcd = ivt[3] - 0x60000000
        writes = {}
        if d[dcd] == 0xD2:
            end = dcd + struct.unpack_from(">H", d, dcd + 1)[0]
            q = dcd + 4
            while q < end:
                tag, ln = d[q], struct.unpack_from(">H", d, q + 1)[0]
                if tag == 0xCC:
                    for i in range(q + 4, q + ln, 8):
                        a, v = struct.unpack_from(">II", d, i)
                        writes.setdefault(a, []).append(v)
                q += ln
        mism = []
        for r, off in REGS.items():
            got = writes.get(SEMC_BASE + off)
            if not got or got[0] != p[r]:
                mism.append((r, got))
        check(not mism, f"Pedal boot DCD SEMC writes equal sdram_pedal.c ({len(REGS)} registers)" +
              (f"; differ: {mism}" if mism else ""))
        emc_mux = [writes.get(0x401F8014 + 4 * i, [None])[0] for i in range(42)]
        check(emc_mux[:39] == [0] * 39 and emc_mux[39] == 0x10 and emc_mux[40] == 0 and emc_mux[41] is None,
              "Pedal DCD: EMC_00..40 to SEMC (EMC_39 with SION), EMC_41 (blue B light) untouched")
    else:
        print(f"skip  Pedal DCD comparison (no local dump at {DUMP})")

    print("test_sdram_cfg: " + (f"{fails} FAILED" if fails else "ok"))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
