ENTRY(_start)
SECTIONS
{
	. = 0xbfc00000;
	.text : { *(.text.start) *(.text*) *(.rodata*) }
	g = 0x80020000;
	/DISCARD/ : { *(.reginfo) *(.MIPS.abiflags) *(.comment) *(.pdr) *(.gnu.attributes) *(.data*) *(.bss*) }
}
