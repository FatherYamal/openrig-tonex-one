#!/usr/bin/env python3
"""TONEX Pedal: move code out of the full OCRAM image into the ITCM cold window, and prove it is safe.

The Pedal's OCRAM image (code + .itcm load image) is capped at 0x21800 bytes and was ~96 % full. The
cold window (ITCM 0x14000..0x1FFFF, copied by board_pedal.c's sdram_init() from the staging blob the
host parks at COLD_STAGING_ADDR) had ~22 KB free. build_pedal.py links once, calls choose() to pick
OCRAM functions that are never run before that copy, renames their sections to .coldtext.* (which
link_fw.ld puts in the cold window), links again and calls verify().

"Never run before the copy" is proven on the final ELF, from the disassembly:
  * pre-copy roots: _start, the fault / unexpected-IRQ handlers of the early vector table, and the
    calls fw_main() makes before its `bl sdram_init` (which must be exactly the expected list);
  * closure over direct calls (bl / b.w / b to another function, veneers resolved) and over literal
    words that hold a function address (function pointers loaded by that code);
  * nothing in that closure may sit in the cold window, and fw_main itself stays in OCRAM.
IRQs are first enabled in codec_init(), after the copy, so ISRs are not pre-copy roots.

  python3 pedal_cold.py report build_pedal/openrig_pedal.elf   # analysis only
"""
import re
import subprocess
import sys

COLD_LO, COLD_HI = 0x00014000, 0x00020000
OCRAM_LO, OCRAM_HI = 0x20220040, 0x20241800
FAULT_ROOTS = ("_start", "board_fault_isr", "board_unexpected_isr", "pedal_fault_c", "pedal_fault_record")
PRE_COPY_CALLS = {"board_init_clocks_600mhz", "board_init_io"}   # what fw_main may call before sdram_init
COPY_FN = "sdram_init"
NEVER_MOVE = {"fw_main", "_start", "memcpy", "memset", "memcmp"}
COLD_MARGIN = 3072        # left free in the cold window for veneers and alignment

FN_RE = re.compile(r"^([0-9a-f]{8}) <([^>]+)>:$")
INS_RE = re.compile(r"^\s*([0-9a-f]+):\s+((?:[0-9a-f]{4} ?){1,2}|[0-9a-f]{8})\s+(\S+)\s*(.*)$")
TARGET_RE = re.compile(r"^([0-9a-f]+) <([^>+]+)(\+0x[0-9a-f]+)?>")


def _veneer_target(name):
    m = re.match(r"^__(.+)_veneer$", name)
    return m.group(1) if m else None


def analyze(elf):
    """-> (funcs, sizes, symbols). funcs[name] = {'addr', 'calls': [(addr, callee)], 'words': set()}."""
    nm = subprocess.run(["arm-none-eabi-nm", "-S", elf], capture_output=True, text=True, check=True).stdout
    sizes, by_addr, symbols = {}, {}, {}
    for line in nm.splitlines():
        p = line.split()
        if len(p) == 4 and p[2] in "tTwW":
            a, s = int(p[0], 16), int(p[1], 16)
            sizes[p[3]] = s
            by_addr[a & ~1] = p[3]
        if len(p) >= 3:
            symbols[p[-1]] = int(p[0], 16)
    dis = subprocess.run(["arm-none-eabi-objdump", "-d", elf], capture_output=True, text=True, check=True).stdout
    funcs, cur = {}, None
    for line in dis.splitlines():
        m = FN_RE.match(line)
        if m:
            cur = {"addr": int(m.group(1), 16), "calls": [], "words": set()}
            funcs[m.group(2)] = cur
            continue
        if cur is None:
            continue
        m = INS_RE.match(line)
        if not m:
            continue
        addr, op, args = int(m.group(1), 16), m.group(3), m.group(4)
        if op == ".word":
            try:
                w = int(args.split()[0], 16)
            except ValueError:
                continue
            if (w & ~1) in by_addr:
                cur["words"].add(by_addr[w & ~1])
            continue
        if op in ("ldr.w",) and "pc, [pc]" in args:          # veneer body: target follows as .word
            continue
        if op.startswith(("b", "cb")) and not op.startswith(("bic", "bfi", "bfc", "bkpt")):
            t = TARGET_RE.match(args)       # any branch (incl. conditional tail calls) to another symbol
            if t and not t.group(3):
                cur["calls"].append((addr, t.group(2)))
    # veneers: their literal word is the real target
    for name, f in funcs.items():
        tgt = _veneer_target(name)
        if tgt:
            f["calls"].append((f["addr"], tgt))
    return funcs, sizes, symbols


def _resolve(name):
    return _veneer_target(name) or name


def pre_copy_set(funcs):
    """Functions that can run before sdram_init() has copied the cold window."""
    fw = funcs.get("fw_main")
    if fw is None:
        raise SystemExit("pedal_cold: fw_main not found")
    copy_calls = [a for a, c in fw["calls"] if _resolve(c) == COPY_FN]
    if len(copy_calls) != 1:
        raise SystemExit(f"pedal_cold: fw_main must call {COPY_FN} exactly once (found {len(copy_calls)})")
    before = {_resolve(c) for a, c in fw["calls"] if a < copy_calls[0]}
    if before != PRE_COPY_CALLS:
        raise SystemExit(f"pedal_cold: fw_main calls {sorted(before)} before {COPY_FN}; expected "
                         f"{sorted(PRE_COPY_CALLS)}. Review what runs before the cold copy, then update PRE_COPY_CALLS.")
    todo = [r for r in FAULT_ROOTS if r in funcs] + sorted(before) + [COPY_FN]
    seen = {"fw_main"}
    while todo:
        n = _resolve(todo.pop())
        if n in seen or n not in funcs:
            continue
        seen.add(n)
        f = funcs[n]
        todo += [c for _, c in f["calls"]] + list(f["words"])
    return seen


def choose(elf, budget, ocram_hi=OCRAM_HI):
    """Pick OCRAM functions (largest first) that may move into the cold window, within budget bytes.
    ocram_hi: the end of OCRAM code in this ELF (build_pedal.py's pass 1 links with a roomier OCRAM)."""
    funcs, sizes, _ = analyze(elf)
    hot = pre_copy_set(funcs)
    cands = []
    for n, f in funcs.items():
        if not (OCRAM_LO <= f["addr"] < ocram_hi) or n in hot or n in NEVER_MOVE or _veneer_target(n):
            continue
        s = sizes.get(n, 0)
        if s >= 64:                      # tiny functions: veneers would eat the gain
            cands.append((s, n))
    cands.sort(reverse=True)
    picked, used = [], 0
    for s, n in cands:
        cost = s + 8 + 7                 # one veneer back to OCRAM, alignment slack
        if used + cost <= budget:
            picked.append(n)
            used += cost
    return picked, used


def section_map(objs):
    """function name -> [(obj, section)] for every defined function in the objects."""
    out = {}
    for o in objs:
        t = subprocess.run(["arm-none-eabi-objdump", "-t", o], capture_output=True, text=True, check=True).stdout
        for line in t.splitlines():
            p = line.split()
            if len(p) >= 6 and p[2] == "F" and p[3].startswith(".text."):
                out.setdefault(p[-1], []).append((o, p[3]))
    return out


def rename(objs, names):
    smap = section_map(objs)
    per_obj, moved = {}, []
    for n in names:
        hits = smap.get(n, [])
        if len(hits) != 1 or hits[0][1] != ".text." + n:
            continue                     # static name clash or merged section: leave it where it is
        o, sec = hits[0]
        per_obj.setdefault(o, []).append(sec)
        moved.append(n)
    for o, secs in per_obj.items():
        cmd = ["arm-none-eabi-objcopy"]
        for sec in secs:
            cmd += ["--rename-section", f"{sec}=.coldtext.pedal{sec[len('.text'):]}"]
        subprocess.run(cmd + [o], check=True)
    return moved


def verify(elf, cold_max):
    funcs, sizes, sym = analyze(elf)
    hot = pre_copy_set(funcs)
    bad = [n for n in sorted(hot) if n in funcs and COLD_LO <= funcs[n]["addr"] < COLD_HI]
    if bad:
        raise SystemExit(f"pedal_cold: runs before the cold copy but lives in the cold window: {bad}")
    if not (OCRAM_LO <= funcs["fw_main"]["addr"] < OCRAM_HI):
        raise SystemExit("pedal_cold: fw_main must stay in OCRAM")
    hdr = subprocess.run(["arm-none-eabi-objdump", "-h", elf], capture_output=True, text=True, check=True).stdout.split()
    i = hdr.index(".text.cold")
    sec_end = int(hdr[i + 2], 16) + int(hdr[i + 1], 16)
    if sym["__cold_end"] != sec_end:     # sdram_init copies __cold_start..__cold_end: veneers must be inside
        raise SystemExit(f"pedal_cold: __cold_end 0x{sym['__cold_end']:X} != .text.cold end 0x{sec_end:X}")
    if sec_end - COLD_LO > cold_max:
        raise SystemExit(f"pedal_cold: cold window overflow ({sec_end - COLD_LO} > {cold_max})")
    i = hdr.index(".itcm")
    if sym["__itcm_end"] != int(hdr[i + 2], 16) + int(hdr[i + 1], 16):
        raise SystemExit("pedal_cold: __itcm_end is not the .itcm end (veneers outside the copy)")
    return len(hot)


if __name__ == "__main__":
    if len(sys.argv) != 3 or sys.argv[1] != "report":
        raise SystemExit(__doc__)
    funcs, sizes, _ = analyze(sys.argv[2])
    hot = pre_copy_set(funcs)
    print(f"pre-copy functions ({len(hot)}): {', '.join(sorted(hot))}")
    cold = sorted((sizes.get(n, 0), n) for n, f in funcs.items() if COLD_LO <= f["addr"] < COLD_HI)
    print(f"cold window: {len(cold)} functions, {sum(s for s, _ in cold)} bytes")
    print(f"verify: ok ({verify(sys.argv[2], COLD_HI - COLD_LO)} pre-copy functions, none cold)")
