#!/bin/sh
# Builds dualboot.c -> dualboot.bin (XIP at flash 0xE00000). Needs arm-none-eabi-gcc.
set -e
cd "$(dirname "$0")"
arm-none-eabi-gcc -mcpu=cortex-m7 -mthumb -mfloat-abi=soft -O2 -ffreestanding -fno-builtin \
  -fno-tree-loop-distribute-patterns -nostdlib -Wall -Wextra -T dualboot.ld dualboot.c -o dualboot.elf 2>&1 | grep -v "RWX" || true
arm-none-eabi-objcopy -O binary -j .vectors -j .dbcfg -j .text -j .data dualboot.elf dualboot.bin
arm-none-eabi-size dualboot.elf
arm-none-eabi-nm dualboot.elf | grep -E " (g_cfg|g_db_vectors|dualboot_entry|g_vtab)$"
