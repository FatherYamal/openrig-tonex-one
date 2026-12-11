# TONEX Pedal dual boot (prototype)

OpenRig boots by default, and the stock IK firmware stays in flash as a second boot option that needs
no computer. Tested on one full-size TONEX Pedal (main PCB RT1061, 16 MB W25Q128JV boot flash).

This is a prototype taken from my own probe tools. It is here so the idea can be reviewed and reused,
not as a finished installer.

## How it works

- The stock flash stays as it is, except for **one word**: the IVT entry at flash `0x1004` changes from
  `0x60002000` to `0x60E00000`. The FCB, the key blobs, the DCD and the stock code are not touched.
- The boot ROM runs the stock boot header as before and then jumps to the stub in `dualboot.c`
  (about 2.5 KB, runs in place from flash `0xE00000`).
- In `select` mode the stub blinks the blue LED above Footswitch B (`GPIO_EMC_41`) for 1.5 s.
  - Footswitch B held for 50 ms inside that window: the stock firmware starts, entered the same way
    the ROM enters it.
  - Otherwise: OpenRig is copied to RAM and started, as `boot_stub.c` and `build_pedal.py` do it.
- A damaged OpenRig payload falls back to the stock firmware. If neither target looks usable, the stub
  enters the ROM serial downloader (SDP).
- Nothing is written to flash at boot.

## Flash layout

| Offset | Content |
|---|---|
| `0x000000`..`0xADFFFF` | stock image, unchanged except the entry word |
| `0xE00000` | boot stub (`dualboot.c`), config word at `0xE00104` |
| `0xE10000` | OpenRig payload header (`DBOR`: sources, targets, lengths, checksum) |
| `0xE11000` | OpenRig firmware |
| `0xE34000` | `a2lite.namb` |
| `0xE38000` | cold blob |
| `0xF00000` | OpenRig presets |

The firmware and the app detect this layout from the flash contents (`fw/pedal_dualboot.h`).

## Two things the stub has to handle

- **Clocks.** After the stock DCD the core runs at a quarter of the expected speed (AHB divider /4).
  OpenRig's `board_init` assumes the ROM's clock state, so the stub restores the dividers before it
  starts OpenRig (`undo_ik_dcd_clocks`). Without this, heavy presets break up.
- **Flash encryption stays on.** The ROM has enabled the on-the-fly decryption for the stock image's
  protected range before the stub runs. OpenRig must read that range with FlexSPI IP commands, never
  through the memory-mapped window.

## Files

- `dualboot.c`, `dualboot.ld`, `common.h`: the stub. `build.sh` builds `dualboot.bin`
  (needs `arm-none-eabi-gcc`).
- `make_dualboot_image.py MODE BACKUP.bin`: builds the 16 MiB image from **your own** flash backup and
  prints the 64 KiB blocks that differ. `selftest` checks that only the entry word of the stock image
  changes and that a wrong backup is refused.

## Not included yet

A flash writer. I wrote the image with my own SDP tools, which are not cleaned up for sharing.
Write only the listed blocks, block 0 last, and verify by reading back.

## Recovery

Hold Footswitch B while 9 V is connected: the ROM serial downloader starts whatever the flash holds.
Writing the original entry word back to `0x1004` restores a stock pedal. Keep a verified full backup
of your own flash before you try any of this, and do not share it.
