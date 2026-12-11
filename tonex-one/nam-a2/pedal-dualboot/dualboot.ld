/* TONEX Pedal dual boot loader: XIP at flash 0xE00000 (AHB 0x60E00000), RAM only for .bss / stack in the
 * top of OCRAM2 (0x2027F000..0x2027FF00; NAMB ends at 0x2027F000, "FLSH" sits at 0x2027FFE0). */
MEMORY {
  FLASH (rx) : ORIGIN = 0x60E00000, LENGTH = 0x8000
  RAM (rw)   : ORIGIN = 0x2027F000, LENGTH = 0x0F00
}
ENTRY(dualboot_entry)
SECTIONS {
  .vectors : { KEEP(*(.vectors)) } > FLASH
  .dbcfg 0x60E00100 : { KEEP(*(.dbcfg)) } > FLASH
  .text : { KEEP(*(.text.entry)) *(.text*) *(.rodata*) . = ALIGN(4); } > FLASH
  .data : { *(.data*) } > FLASH
  .bss (NOLOAD) : { *(.bss*) *(COMMON) } > RAM
  /DISCARD/ : { *(.ARM.exidx*) *(.comment) }
}
