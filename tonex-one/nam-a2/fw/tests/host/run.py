#!/usr/bin/env python3
"""Build and run the host-side tests of the TONEX Pedal port (no hardware needed).

  python3 tests/host/run.py          # from nam-a2/fw/

test_dualgain.c   the PCM1863 dual-gain merge (pedal_dualgain.h, the code codec_pedal.c runs)
                  against a model of the Pedal's input: calibration, pass-through, look-ahead, release,
                  recalibration, overflow. Known gap: the model has no preamp overload recovery, so the
                  "skip calibration during hold" rule is not exercised (an equivalent mutant there survives).
pedal_cold.py     the cold-window call-graph check, run on the last build_pedal/openrig_pedal.elf
"""
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
FW = os.path.abspath(os.path.join(HERE, "..", ".."))


def main():
    failed = 0
    with tempfile.TemporaryDirectory() as tmp:
        exe = os.path.join(tmp, "test_dualgain")
        subprocess.run(["cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-I", FW,
                        os.path.join(HERE, "test_dualgain.c"), "-lm", "-o", exe], check=True)
        print("== test_dualgain")
        failed += subprocess.run([exe]).returncode != 0
    elf = os.path.join(FW, "build_pedal", "openrig_pedal.elf")
    if os.path.exists(elf):
        print("== pedal_cold.py report")
        failed += subprocess.run([sys.executable, os.path.join(FW, "pedal_cold.py"), "report", elf]).returncode != 0
    else:
        print("(no build_pedal/openrig_pedal.elf: run build_pedal.py --build-only for the cold check)")
    print("\nHOST TESTS FAILED" if failed else "\nhost tests ok")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
