/* SPDX-License-Identifier: GPL-3.0+ */
/* PAL SCES-50000, CRC 5BBC2F40. Numeric registers are intentional:
 * the EE uses 64-bit registers with the o32 register naming convention.
 * Mutable state follows code at 0xFE578 and is not in the write table.
 * Three gp-relative words use .sbss/.bss padding at 0x33D8E0..0x33D8E8. */
.set noreorder
.set noat
.text
.globl _start
_start:

/* Wait for display blanks; race/replay ticks run at 60 Hz, whole ticks at 50 Hz. */
 addiu	$29,$29,-16
 sd	$31,0($29)
L_fe008:
 jal	0x2c5460
 or	$4,$0,$0
 lui	$12,0x10
 addiu	$12,$12,-6792
 lw	$13,0($12)
 lw	$15,4($12)
 lw	$24,-22124($28)
 sw	$15,8($12)
 addiu	$13,$13,50
 slti	$14,$13,60
 lui	$25,0x2
 ori	$3,$25,0x4
 beq	$24,$3,L_fe09c
 ori	$3,$25,0x1
 bne	$24,$3,L_fe05c
 lui	$25,0x1dd
 lw	$3,-30400($25)
 beq	$3,$0,L_fe05c
 lw	$3,-30384($25)
 beq	$3,$0,L_fe09c
 sll	$0,$0,0x0
L_fe05c:
 bne	$14,$0,L_fe008
 sw	$13,0($12)
 addiu	$13,$13,-60
 sw	$13,0($12)
 addiu	$14,$0,1
 sw	$14,4($12)
 sw	$14,8($12)
 lui	$15,0x3ca3
 ori	$15,$15,0xd70a
 lui	$24,0x3e00
 lui	$4,0x447a
 lui	$5,0x3a83
 ori	$5,$5,0x126f
 lui	$25,0x3e29
 beq	$0,$0,L_fe0f4
 ori	$25,$25,0xfbe7
L_fe09c:
 bne	$14,$0,L_fe0ac
 or	$3,$0,$0
 addiu	$13,$13,-60
 addiu	$3,$0,1
L_fe0ac:
 sw	$3,4($12)
 sw	$13,0($12)
 lui	$15,0x3c88
 ori	$15,$15,0x8889
 lw	$3,8($12)
 bne	$3,$0,L_fe0d4
 sll	$0,$0,0x0
 lw	$3,-22160($28)
 addiu	$3,$3,-1
 sw	$3,-22160($28)
L_fe0d4:
 lui	$24,0x3dd7
 ori	$24,$24,0xabe9
 lui	$25,0x3e0f
 ori	$25,$25,0xc089
 lui	$4,0x4496
 ori	$4,$4,0x0
 lui	$5,0x3a5a
 ori	$5,$5,0x740e
L_fe0f4:
 sw	$4,80($12)
 sw	$5,84($12)
 sw	$24,-21392($28)
 sw	$25,-21388($28)
 lw	$3,4($12)
 sw	$3,-21384($28)
 sw	$15,12($12)
 sw	$15,-22280($28)
 ld	$31,0($29)
 jr	$31
 addiu	$29,$29,16

/* Rules, clock, HUD, sounds and replay storage retain the original 50-Hz step. */
 lui	$1,0x10
 addiu	$1,$1,-6792
 lw	$3,4($1)
 beq	$3,$0,L_fe170
 lui	$3,0x3ca3
 ori	$3,$3,0xd70a
 sw	$3,-22280($28)
 sd	$31,16($1)
 lui	$31,0x10
 addiu	$31,$31,-7848
 lui	$2,0x1dd
 addiu	$4,$0,3
 j	0x216240
 sll	$0,$0,0x0
 lui	$1,0x10
 addiu	$1,$1,-6792
 lw	$25,12($1)
 ld	$31,16($1)
 jr	$31
 sw	$25,-22280($28)
L_fe170:
 jr	$31
 sll	$0,$0,0x0
 lui	$1,0x10
 addiu	$1,$1,-6792
 lw	$3,4($1)
 beq	$3,$0,L_fe1c8
 lui	$3,0x3ca3
 ori	$3,$3,0xd70a
 sw	$3,-22280($28)
 sd	$31,24($1)
 lui	$31,0x10
 addiu	$31,$31,-7760
 addiu	$29,$29,-16
 sd	$31,0($29)
 j	0x221570
 sll	$0,$0,0x0
 lui	$1,0x10
 addiu	$1,$1,-6792
 lw	$25,12($1)
 ld	$31,24($1)
 jr	$31
 sw	$25,-22280($28)
L_fe1c8:
 jr	$31
 sll	$0,$0,0x0
 lui	$1,0x10
 addiu	$1,$1,-6792
 lw	$3,4($1)
 beq	$3,$0,L_fe220
 lui	$3,0x3ca3
 ori	$3,$3,0xd70a
 sw	$3,-22280($28)
 sd	$31,32($1)
 lui	$31,0x10
 addiu	$31,$31,-7672
 addiu	$29,$29,-80
 lui	$2,0x1dd
 j	0x2155c0
 sll	$0,$0,0x0
 lui	$1,0x10
 addiu	$1,$1,-6792
 lw	$25,12($1)
 ld	$31,32($1)
 jr	$31
 sw	$25,-22280($28)
L_fe220:
 jr	$31
 sll	$0,$0,0x0
 lui	$1,0x10
 addiu	$1,$1,-6792
 lw	$3,4($1)
 beq	$3,$0,L_fe278
 lui	$3,0x3ca3
 ori	$3,$3,0xd70a
 sw	$3,-22280($28)
 sd	$31,40($1)
 lui	$31,0x10
 addiu	$31,$31,-7584
 addiu	$29,$29,-80
 lui	$2,0x1dd
 j	0x2156b0
 sll	$0,$0,0x0
 lui	$1,0x10
 addiu	$1,$1,-6792
 lw	$25,12($1)
 ld	$31,40($1)
 jr	$31
 sw	$25,-22280($28)
L_fe278:
 jr	$31
 sll	$0,$0,0x0
 lui	$1,0x10
 addiu	$1,$1,-6792
 lw	$3,4($1)
 beq	$3,$0,L_fe2d0
 lui	$3,0x3ca3
 ori	$3,$3,0xd70a
 sw	$3,-22280($28)
 sd	$31,48($1)
 lui	$31,0x10
 addiu	$31,$31,-7496
 addiu	$29,$29,-48
 lui	$3,0x1dd
 j	0x212120
 sll	$0,$0,0x0
 lui	$1,0x10
 addiu	$1,$1,-6792
 lw	$25,12($1)
 ld	$31,48($1)
 jr	$31
 sw	$25,-22280($28)
L_fe2d0:
 jr	$31
 sll	$0,$0,0x0
 lui	$1,0x10
 addiu	$1,$1,-6792
 lw	$3,4($1)
 beq	$3,$0,L_fe328
 lui	$3,0x3ca3
 ori	$3,$3,0xd70a
 sw	$3,-22280($28)
 sd	$31,56($1)
 lui	$31,0x10
 addiu	$31,$31,-7408
 addiu	$29,$29,-144
 daddu	$4,$0,$0
 j	0x2a1270
 sll	$0,$0,0x0
 lui	$1,0x10
 addiu	$1,$1,-6792
 lw	$25,12($1)
 ld	$31,56($1)
 jr	$31
 sw	$25,-22280($28)
L_fe328:
 jr	$31
 sll	$0,$0,0x0

/* HUD drawing runs every race tick; its timers remain whole-tick controlled. */
 lui	$1,0x10
 addiu	$1,$1,-6792
 lui	$3,0x3ca3
 ori	$3,$3,0xd70a
 sw	$3,-22280($28)
 sd	$31,64($1)
 lui	$31,0x10
 addiu	$31,$31,-7328
 addiu	$29,$29,-176
 lui	$2,0x1dd
 j	0x2180a8
 sll	$0,$0,0x0
 lui	$1,0x10
 addiu	$1,$1,-6792
 lw	$25,12($1)
 ld	$31,64($1)
 jr	$31
 sw	$25,-22280($28)
 jr	$31
 sll	$0,$0,0x0
 lui	$1,0x10
 addiu	$1,$1,-6792
 lw	$3,8($1)
 beq	$3,$0,L_fe3d0
 lui	$3,0x3ca3
 ori	$3,$3,0xd70a
 sw	$3,-22280($28)
 sd	$31,72($1)
 lui	$31,0x10
 addiu	$31,$31,-7240
 addiu	$29,$29,-176
 sd	$30,144($29)
 j	0x20edb0
 sll	$0,$0,0x0
 lui	$1,0x10
 addiu	$1,$1,-6792
 lw	$25,12($1)
 ld	$31,72($1)
 jr	$31
 sw	$25,-22280($28)

/* A fractional tick holds pad state and clears newly pressed button bits. */
L_fe3d0:
 lui	$3,0x37
 sh	$0,2976($3)
 sh	$0,3120($3)
 sb	$0,-22292($28)
 sb	$0,-22290($28)
 jr	$31
 sll	$0,$0,0x0
 lui	$1,0x10
 lw	$3,-6788($1)
 sll	$0,$0,0x0 /* Draw on fractional ticks too; sounds have their own latch. */
 sll	$0,$0,0x0
 j	0x216940
 sll	$0,$0,0x0
L_fe404:
 jr	$31
 sll	$0,$0,0x0

/* Recorder entry resets the fractional phase, including the replay lead-in. */
 lui	$1,0x10
 addiu	$1,$1,-6792
 addiu	$3,$0,1
 sw	$3,4($1)
 beq	$5,$0,L_fe42c
 sw	$0,0($1)
 addiu	$3,$0,10
 sw	$3,0($1)
L_fe42c:
 j	0x215ef0
 sll	$0,$0,0x0

/* Frame counters decrement or increment only when a whole PAL tick completes. */
 lw	$1,-21384($28)
 j	0x218440
 subu	$2,$2,$1
 lw	$1,-21384($28)
 j	0x2184a4
 subu	$2,$2,$1
 lw	$1,-21384($28)
 j	0x218628
 subu	$2,$2,$1
 lw	$1,-21384($28)
 j	0x21851c
 addu	$3,$3,$1
 lw	$1,-21384($28)
 j	0x218688
 addu	$2,$2,$1
 lw	$1,-21384($28)
 j	0x213074
 subu	$2,$2,$1
 lw	$1,-21384($28)
 j	0x202ef8
 subu	$2,$3,$1
 lw	$1,-21384($28)
 blez	$2,L_fe498
 subu	$2,$2,$1
 sw	$2,36($17)
L_fe498:
 j	0x2127a0
 sll	$0,$0,0x0
 lw	$1,-21384($28)
 blez	$2,L_fe4b0
 subu	$2,$2,$1
 sw	$2,36($16)
L_fe4b0:
 j	0x2166a4
 sll	$0,$0,0x0
 lw	$1,-21384($28)
 xori	$1,$1,0x1
 or	$3,$3,$1
 beq	$3,$0,L_fe4d8
 sll	$0,$0,0x0
 sw	$0,-22768($28)
 j	0x23adbc
 sll	$0,$0,0x0
L_fe4d8:
 j	0x23ad54
 sll	$0,$0,0x0
 lw	$1,-21384($28)
 xori	$1,$1,0x1
 or	$3,$3,$1
 beq	$3,$0,L_fe4fc
 sll	$0,$0,0x0
 j	0x23b51c
 sll	$0,$0,0x0
L_fe4fc:
 j	0x23b510
 sll	$0,$0,0x0
 lw	$1,-21384($28)
 subu	$2,$2,$1
 j	0x203c04
 sw	$2,3164($17)
 lw	$1,-21384($28)
 xori	$1,$1,0x1
 addu	$2,$2,$1
 j	0x203e48
 sw	$2,3152($6)
 lui	$1,0x10
 lw	$1,-6788($1)
 addu	$3,$3,$1
 j	0x2188a4
 sll	$2,$3,0x10

/* Keep the original denominator for per-second engine/slip calculations. */
 lui	$1,0x10
 lwc1	$f0,-6708($1)
 j	0x207630
 lui	$1,0x3f80
 lui	$1,0x10
 lwc1	$f20,-6708($1)
 j	0x207748
 sll	$0,$0,0x0

/* Preserve yaw on fractional ticks to avoid extra arctangent-table rounding. */
 lw	$1,-21384($28)
 bne	$1,$0,L_fe570
 sll	$0,$0,0x0
 lwc1	$f0,4($30)
 swc1	$f0,148($20)
L_fe570:
 j	0x207714
 addiu	$19,$20,368
