OUTPUT_ARCH(mips)
ENTRY(early_frame)
SECTIONS { . = 0xE1000; .text : { *(.text*) } .rodata : { *(.rodata*) *(.lit4*) } .data : { *(.data*) } . = ALIGN(4096); __code_end = .; .bss (NOLOAD) : { *(.bss*) *(COMMON) } __end = .;
 .damage 0xE6000 : { *(.damage) *(.damage_guard) }
 ASSERT(SIZEOF(.damage) <= 0x8C0, "damage extension overflow")
 /DISCARD/ : { *(.comment) *(.pdr) *(.reginfo) *(.MIPS.abiflags) *(.gnu.attributes) *(.eh_frame*) } ASSERT(__end <= 0xE6000, "early guest overflow") }
