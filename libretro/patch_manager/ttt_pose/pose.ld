OUTPUT_ARCH(mips)
ENTRY(ttt_pose_entry)
SECTIONS {
 . = 0x000FA408;
 .text : { *(.text*) }
 .rodata : { *(.rodata*) *(.lit4*) }
 .data : { *(.data*) }
 . = ALIGN(16);
 __pose_code_end = .;
 .bss (NOLOAD) : { *(.bss*) *(COMMON) }
 __pose_end = .;
 /DISCARD/ : { *(.comment) *(.pdr) *(.reginfo) *(.MIPS.abiflags) *(.gnu.attributes) *(.eh_frame*) }
 ASSERT(__pose_end <= 0xFE000, "pose code/cache overlaps Code Optimizations")
}
