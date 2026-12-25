/* The reset vector of both processors, the IOP's exception vector and
 * the EE's program: a display, and every vsync the IOP's results copied to
 * main RAM and shown as a grey. */
	.set noreorder
	.set noat
	.section .text.start,"ax",@progbits
	.globl _start
_start:
	mfc0	$8, $15             /* PRId: 0x1f the IOP, 0x2e20 the EE */
	srl	$8, $8, 8
	bnez	$8, ee
	nop
	lui	$29, 0x801f
	ori	$29, $29, 0xfff0
	lui	$8, 0x8002          /* g, at 0x20000 */
	ori	$9, $0, 0x400
1:	sw	$0, 0($8)
	addiu	$9, $9, -1
	bnez	$9, 1b
	addiu	$8, $8, 4
	lui	$25, %hi(guest_main)
	addiu	$25, $25, %lo(guest_main)
	jr	$25
	nop

	.org 0x180
	lui	$26, 0xa001         /* the registers, at 0x11000 */
	ori	$26, $26, 0x1000
	sw	$1, 4($26)
	sw	$2, 8($26)
	sw	$3, 12($26)
	sw	$4, 16($26)
	sw	$5, 20($26)
	sw	$6, 24($26)
	sw	$7, 28($26)
	sw	$8, 32($26)
	sw	$9, 36($26)
	sw	$10, 40($26)
	sw	$11, 44($26)
	sw	$12, 48($26)
	sw	$13, 52($26)
	sw	$14, 56($26)
	sw	$15, 60($26)
	sw	$24, 64($26)
	sw	$25, 68($26)
	sw	$31, 72($26)
	mfhi	$8
	mflo	$9
	sw	$8, 76($26)
	sw	$9, 80($26)
	mfc0	$8, $14
	sw	$8, 84($26)
	sw	$28, 88($26)
	addiu	$29, $29, -64
	lui	$25, %hi(guest_interrupt)
	addiu	$25, $25, %lo(guest_interrupt)
	jalr	$25
	nop
	addiu	$29, $29, 64
	lui	$26, 0xa001
	ori	$26, $26, 0x1000
	lw	$8, 76($26)
	lw	$9, 80($26)
	mthi	$8
	mtlo	$9
	lw	$1, 4($26)
	lw	$2, 8($26)
	lw	$3, 12($26)
	lw	$4, 16($26)
	lw	$5, 20($26)
	lw	$6, 24($26)
	lw	$7, 28($26)
	lw	$8, 32($26)
	lw	$9, 36($26)
	lw	$10, 40($26)
	lw	$11, 44($26)
	lw	$12, 48($26)
	lw	$13, 52($26)
	lw	$14, 56($26)
	lw	$15, 60($26)
	lw	$24, 64($26)
	lw	$25, 68($26)
	lw	$31, 72($26)
	lw	$28, 88($26)
	lw	$27, 84($26)
	jr	$27
	.word	0x42000010          /* rfe */

ee:	/* The GS's registers are doublewords: dsll32 and sd by their codes. */
	lui	$8, 0xb200
	ori	$9, $0, 0xff25
	.word	0xfd090000          /* sd $9, 0x00($8)  PMODE: circuit 1 */
	lui	$9, 0x4083
	ori	$9, $9, 0x4504
	ori	$10, $0, 7
	.word	0x000a503c          /* dsll32 $10, $10, 0 */
	or	$9, $9, $10
	.word	0xfd090010          /* SMODE1: NTSC */
	ori	$9, $0, 1
	.word	0xfd090020          /* SMODE2: interlaced */
	ori	$9, $0, 0x1400
	.word	0xfd090070          /* DISPFB1 */
	lui	$9, 0x0183          /* DISPLAY1: 640x448 */
	ori	$9, $9, 0x227c
	lui	$10, 0x001b
	ori	$10, $10, 0xf9ff
	.word	0x000a503c          /* dsll32 $10, $10, 0 */
	or	$9, $9, $10
	.word	0xfd090080
	lui	$11, %hi(packet)    /* the packet to main RAM, 1 MiB up */
	addiu	$11, $11, %lo(packet)
	lui	$12, 0xa010
	ori	$14, $0, 44
1:	lw	$9, 0($11)
	addiu	$11, $11, 4
	sw	$9, 0($12)
	addiu	$14, $14, -1
	bnez	$14, 1b
	addiu	$12, $12, 4
	lui	$10, 0xb000         /* D_CTRL: DMAE */
	ori	$10, $10, 0xe000
	ori	$9, $0, 1
	sw	$9, 0($10)
	lui	$13, 0xb000         /* the GIF's DMA channel */
	ori	$13, $13, 0xa000
	lui	$24, 0xb200
	ori	$24, $24, 0x1000    /* CSR */
2:	ori	$9, $0, 8
	sw	$9, 0($24)
3:	lw	$9, 0($24)
	nop
	andi	$9, $9, 8
	beqz	$9, 3b
	nop
	lui	$10, 0xbc01         /* IOP RAM 0x10000 */
	lui	$11, 0xa018         /* main RAM 0x180000 */
	ori	$12, $0, 16
4:	lw	$9, 0($10)
	addiu	$10, $10, 4
	sw	$9, 0($11)
	addiu	$12, $12, -1
	bnez	$12, 4b
	addiu	$11, $11, 4
	lui	$12, 0xa010         /* the frame's colour: blocks taken */
	lw	$9, -44($11)
	nop
	sw	$9, 0x80($12)
	lui	$14, 0x0010
	sw	$14, 0x10($13)      /* MADR */
	ori	$14, $0, 11
	sw	$14, 0x20($13)      /* QWC  */
	ori	$14, $0, 0x101
	sw	$14, 0($13)         /* CHCR */
5:	lw	$9, 0($13)
	nop
	andi	$9, $9, 0x100
	bnez	$9, 5b
	nop
	b	2b
	nop

	/* A+D: a sprite over the 640x448 frame. */
	.balign 16
packet:	.word	0x800a, 0x10000000, 0xe, 0
	.word	1, 0, 0x1a, 0             /* PRMODECONT */
	.word	0xa0000, 0, 0x4c, 0       /* FRAME_1 */
	.word	0, 1, 0x4e, 0             /* ZBUF_1: masked */
	.word	0x30000, 0, 0x47, 0       /* TEST_1 */
	.word	0, 0, 0x18, 0             /* XYOFFSET_1 */
	.word	0x27f0000, 0x1bf0000, 0x40, 0 /* SCISSOR_1 */
	.word	6, 0, 0, 0                /* PRIM */
	.word	0, 0x3f800000, 1, 0       /* RGBAQ */
	.word	0, 0, 5, 0                /* XYZ2 */
	.word	0x1c002800, 0, 5, 0

	.org 0x1000
	.ascii	"RESET\0\0\0\0\0"
	.short	0
	.word	0x1000
	.ascii	"ROMDIR\0\0\0\0"
	.short	0
	.word	0x40
	.ascii	"ROMVER\0\0\0\0"
	.short	0
	.word	0x10
	.word	0, 0, 0, 0
	.org 0x1040
	.ascii	"0160AC20020207"
	.org 0x2000
