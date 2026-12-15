#ifdef TTT_EARLY_REV200
#define EARLY_CLEAR_TARGET 0x457140
#else
#define EARLY_CLEAR_TARGET 0x456d80
#endif
#include "gates.S"
.set noreorder
.set noat
.text

.globl early_frame
.ent early_frame
early_frame:
 addiu $sp,$sp,-192
 .word 0xffa40010 /* sd $4,16($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffa50018 /* sd $5,24($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffa60020 /* sd $6,32($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffa70028 /* sd $7,40($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffb00030 /* sd $16,48($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffb10038 /* sd $17,56($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffb20040 /* sd $18,64($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffb30048 /* sd $19,72($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffb40050 /* sd $20,80($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffb50058 /* sd $21,88($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffb60060 /* sd $22,96($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffb70068 /* sd $23,104($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffbe0070 /* sd $30,112($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffbf0078 /* sd $31,120($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffbc00b0 /* sd $28,176($sp): real EE64 save, not O32 register-pair macro */
 swc1 $f20,128($sp)
 swc1 $f21,132($sp)
 swc1 $f22,136($sp)
 swc1 $f23,140($sp)
 swc1 $f24,144($sp)
 swc1 $f25,148($sp)
 swc1 $f26,152($sp)
 swc1 $f27,156($sp)
 swc1 $f28,160($sp)
 swc1 $f29,164($sp)
 swc1 $f30,168($sp)
 swc1 $f31,172($sp)
 cfc1 $v0,$31
 sw $v0,184($sp)
 jal early_step
 nop
 lw $v1,184($sp)
 ctc1 $v1,$31
 lwc1 $f20,128($sp)
 lwc1 $f21,132($sp)
 lwc1 $f22,136($sp)
 lwc1 $f23,140($sp)
 lwc1 $f24,144($sp)
 lwc1 $f25,148($sp)
 lwc1 $f26,152($sp)
 lwc1 $f27,156($sp)
 lwc1 $f28,160($sp)
 lwc1 $f29,164($sp)
 lwc1 $f30,168($sp)
 lwc1 $f31,172($sp)
 .word 0xdfa40010 /* ld $4,16($sp) */
 .word 0xdfa50018 /* ld $5,24($sp) */
 .word 0xdfa60020 /* ld $6,32($sp) */
 .word 0xdfa70028 /* ld $7,40($sp) */
 .word 0xdfb00030 /* ld $16,48($sp) */
 .word 0xdfb10038 /* ld $17,56($sp) */
 .word 0xdfb20040 /* ld $18,64($sp) */
 .word 0xdfb30048 /* ld $19,72($sp) */
 .word 0xdfb40050 /* ld $20,80($sp) */
 .word 0xdfb50058 /* ld $21,88($sp) */
 .word 0xdfb60060 /* ld $22,96($sp) */
 .word 0xdfb70068 /* ld $23,104($sp) */
 .word 0xdfbe0070 /* ld $30,112($sp) */
 .word 0xdfbf0078 /* ld $31,120($sp) */
 .word 0xdfbc00b0 /* ld $28,176($sp) */
 j 0x4175b8
 addiu $sp,$sp,192
.end early_frame

.globl early_begin
.ent early_begin
early_begin:
 addiu $sp,$sp,-192
 .word 0xffa40010 /* sd $4,16($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffa50018 /* sd $5,24($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffa60020 /* sd $6,32($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffa70028 /* sd $7,40($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffb00030 /* sd $16,48($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffb10038 /* sd $17,56($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffb20040 /* sd $18,64($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffb30048 /* sd $19,72($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffb40050 /* sd $20,80($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffb50058 /* sd $21,88($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffb60060 /* sd $22,96($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffb70068 /* sd $23,104($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffbe0070 /* sd $30,112($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffbf0078 /* sd $31,120($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffbc00b0 /* sd $28,176($sp): real EE64 save, not O32 register-pair macro */
 swc1 $f20,128($sp)
 swc1 $f21,132($sp)
 swc1 $f22,136($sp)
 swc1 $f23,140($sp)
 swc1 $f24,144($sp)
 swc1 $f25,148($sp)
 swc1 $f26,152($sp)
 swc1 $f27,156($sp)
 swc1 $f28,160($sp)
 swc1 $f29,164($sp)
 swc1 $f30,168($sp)
 swc1 $f31,172($sp)
 cfc1 $v0,$31
 sw $v0,184($sp)
 jal early_prepare
 nop
 sw $v0,188($sp)
 beq $v0,$zero,early_no_clear
 nop
 lui $v0,0xe
 lw $a0,0x716c($v0)
 .globl damage_call
damage_call:
 jal EARLY_CLEAR_TARGET
 nop
early_no_clear:
 lw $v0,188($sp)
 lw $v1,184($sp)
 ctc1 $v1,$31
 lwc1 $f20,128($sp)
 lwc1 $f21,132($sp)
 lwc1 $f22,136($sp)
 lwc1 $f23,140($sp)
 lwc1 $f24,144($sp)
 lwc1 $f25,148($sp)
 lwc1 $f26,152($sp)
 lwc1 $f27,156($sp)
 lwc1 $f28,160($sp)
 lwc1 $f29,164($sp)
 lwc1 $f30,168($sp)
 lwc1 $f31,172($sp)
 .word 0xdfa40010 /* ld $4,16($sp) */
 .word 0xdfa50018 /* ld $5,24($sp) */
 .word 0xdfa60020 /* ld $6,32($sp) */
 .word 0xdfa70028 /* ld $7,40($sp) */
 .word 0xdfb00030 /* ld $16,48($sp) */
 .word 0xdfb10038 /* ld $17,56($sp) */
 .word 0xdfb20040 /* ld $18,64($sp) */
 .word 0xdfb30048 /* ld $19,72($sp) */
 .word 0xdfb40050 /* ld $20,80($sp) */
 .word 0xdfb50058 /* ld $21,88($sp) */
 .word 0xdfb60060 /* ld $22,96($sp) */
 .word 0xdfb70068 /* ld $23,104($sp) */
 .word 0xdfbe0070 /* ld $30,112($sp) */
 .word 0xdfbf0078 /* ld $31,120($sp) */
 .word 0xdfbc00b0 /* ld $28,176($sp) */
 beq $v0,$zero,early_skip_begin
 nop
 j EARLY_MFIFO_BEGIN
 addiu $sp,$sp,192
early_skip_begin:
 j 0x4174d4
 addiu $sp,$sp,192
.end early_begin



.globl early_logic
.ent early_logic
early_logic:
 addiu $sp,$sp,-192
 .word 0xffa40010 /* sd $4,16($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffa50018 /* sd $5,24($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffa60020 /* sd $6,32($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffa70028 /* sd $7,40($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffb00030 /* sd $16,48($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffb10038 /* sd $17,56($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffb20040 /* sd $18,64($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffb30048 /* sd $19,72($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffb40050 /* sd $20,80($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffb50058 /* sd $21,88($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffb60060 /* sd $22,96($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffb70068 /* sd $23,104($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffbe0070 /* sd $30,112($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffbf0078 /* sd $31,120($sp): real EE64 save, not O32 register-pair macro */
 .word 0xffbc00b0 /* sd $28,176($sp): real EE64 save, not O32 register-pair macro */
 swc1 $f20,128($sp)
 swc1 $f21,132($sp)
 swc1 $f22,136($sp)
 swc1 $f23,140($sp)
 swc1 $f24,144($sp)
 swc1 $f25,148($sp)
 swc1 $f26,152($sp)
 swc1 $f27,156($sp)
 swc1 $f28,160($sp)
 swc1 $f29,164($sp)
 swc1 $f30,168($sp)
 swc1 $f31,172($sp)
 cfc1 $v0,$31
 sw $v0,184($sp)
 jal early_restore
 nop
 lw $v1,184($sp)
 ctc1 $v1,$31
 lwc1 $f20,128($sp)
 lwc1 $f21,132($sp)
 lwc1 $f22,136($sp)
 lwc1 $f23,140($sp)
 lwc1 $f24,144($sp)
 lwc1 $f25,148($sp)
 lwc1 $f26,152($sp)
 lwc1 $f27,156($sp)
 lwc1 $f28,160($sp)
 lwc1 $f29,164($sp)
 lwc1 $f30,168($sp)
 lwc1 $f31,172($sp)
 .word 0xdfa40010 /* ld $4,16($sp) */
 .word 0xdfa50018 /* ld $5,24($sp) */
 .word 0xdfa60020 /* ld $6,32($sp) */
 .word 0xdfa70028 /* ld $7,40($sp) */
 .word 0xdfb00030 /* ld $16,48($sp) */
 .word 0xdfb10038 /* ld $17,56($sp) */
 .word 0xdfb20040 /* ld $18,64($sp) */
 .word 0xdfb30048 /* ld $19,72($sp) */
 .word 0xdfb40050 /* ld $20,80($sp) */
 .word 0xdfb50058 /* ld $21,88($sp) */
 .word 0xdfb60060 /* ld $22,96($sp) */
 .word 0xdfb70068 /* ld $23,104($sp) */
 .word 0xdfbe0070 /* ld $30,112($sp) */
 .word 0xdfbf0078 /* ld $31,120($sp) */
 .word 0xdfbc00b0 /* ld $28,176($sp) */
 bne $v0,$zero,.Llogic_run
 addiu $sp,$sp,192
 jr $ra
 nop
.Llogic_run:
 j 0x417610
 nop
.end early_logic
.globl ttt_pose_sqrt
.ent ttt_pose_sqrt
ttt_pose_sqrt:
 .word 0x460c0004 /* R5900 SQRT.S f0,ft12; standard MIPS gas encodes Fs. */
 jr $ra
 nop
.end ttt_pose_sqrt

.section .damage,"ax"
damage_clear:
 addiu $sp,$sp,-32
 .word 0xffbf0010
 jal EARLY_CLEAR_TARGET
 nop
 jal early_damage_context
 nop
 beq $v0,$zero,damage_return
 move $a0,$v0
 jal ttt_early_damage_emit_context
 nop
damage_return:
 .word 0xdfbf0010
 jr $ra
 addiu $sp,$sp,32

/* Render only after validating the active Practice bank. */
.set noreorder
.set noat
.section .damage,"ax"

#ifdef TTT_EARLY_REV200
#define TTT_EARLY_FORMATTER 0x484158
#define TTT_TOTAL_LO 0x4be8
#define TTT_DAMAGE_LO 0x4c00
#define TTT_MODE_HIGH 0x69
#define TTT_MODE_LOW 0x7fa4
#else
#define TTT_EARLY_FORMATTER 0x483cb8
#define TTT_TOTAL_LO 0x4798
#define TTT_DAMAGE_LO 0x47b0
#define TTT_MODE_HIGH 0x69
#define TTT_MODE_LOW 0x7aa4
#endif

.globl ttt_early_damage_capture
ttt_early_damage_capture:
 addiu $sp,$sp,-32
 .word 0xffba0000 /* sd k0,0(sp) */
 .word 0xffbb0010 /* sd k1,16(sp) */
 lui $k0,0xe
 sw $s2,0x68c0($k0)
 lw $k1,0x70e0($k0)
 sw $k1,0x68c4($k0)
 lui $k0,TTT_MODE_HIGH
 lw $k1,TTT_MODE_LOW($k0)
 lui $k0,0xe
 sw $k1,0x68c8($k0)
 .word 0xdfba0000 /* ld k0,0(sp) */
 .word 0xdfbb0010 /* ld k1,16(sp) */
 j TTT_EARLY_FORMATTER
 addiu $sp,$sp,32
.macro early_total side, xpos
 lbu $10,\side($s0)
 lui $4,0x5b
 sll $10,$10,2
 addiu $4,$4,TTT_TOTAL_LO
 addu $10,$10,$s0
 addiu $5,$zero,\xpos
 addiu $6,$zero,42
 addiu $7,$zero,10
 addiu $8,$zero,4
 addiu $9,$zero,17
 jal TTT_EARLY_FORMATTER
 lw $10,16($10)
.endm

.macro early_combo offset,xpos,ypos,size,color
 lui $4,0x5b
 addiu $4,$4,\offset
 addiu $5,$zero,\xpos
 addiu $6,$zero,\ypos
 addiu $7,$zero,10
 addiu $8,$zero,\size
 jal TTT_EARLY_FORMATTER
 addiu $9,$zero,\color
.endm

.globl ttt_early_damage_emit_context
ttt_early_damage_emit_context:
 addiu $sp,$sp,-64
 .word 0xffb00020
 .word 0xffbf0030
 move $s0,$a0
 early_total 1,30
 early_total 0,350
 lhu $10,24($s0)
 lhu $v1,26($s0)
 beq $v1,$zero,1f
 move $11,$zero
 addiu $v0,$zero,100
 mult $v0,$10,$v0
 div $zero,$v0,$v1
 mflo $11
1:
 lui $4,0x5b
 sltiu $v0,$11,101
 addiu $9,$zero,7
 addiu $v1,$zero,19
 movn $9,$v1,$v0
 addiu $4,$4,TTT_DAMAGE_LO
 addiu $5,$zero,30
 addiu $6,$zero,62
 addiu $7,$zero,10
 jal TTT_EARLY_FORMATTER
 addiu $8,$zero,4
 /* Only read the retail counters. Japan 1.20 updates its timer in the
    original renderer, while 2.00 keeps it in the Practice context. */
#ifdef TTT_EARLY_REV200
 lh $v0,36($s0)
 beq $v0,$zero,damage_done
 lh $10,32($s0)
 slti $v0,$10,2
 bne $v0,$zero,damage_done
 nop
 early_combo 0x4c48,10,144,7,19
 early_combo 0x4c58,80,148,6,11
 lhu $10,34($s0)
 early_combo 0x4c68,22,181,6,19
 early_combo 0x4c78,112,188,4,9
#else
 lui $v1,0x69
 lh $v0,0x7e8e($v1)
 blez $v0,damage_done
 lb $10,0x7e8a($v1)
 slti $v0,$10,2
 bne $v0,$zero,damage_done
 nop
 early_combo 0x47f8,10,144,7,19
 early_combo 0x4808,80,148,6,11
 lui $v1,0x69
 lhu $10,0x7e8c($v1)
 early_combo 0x4818,22,181,6,19
 early_combo 0x4828,112,188,4,9
#endif
damage_done:
 /* Read only option zero, as returned by the retail Practice getter. */
#ifdef TTT_EARLY_REV200
 lbu $v0,149($s0)
#else
 lbu $v0,141($s0)
#endif
 bne $v0,$zero,freestyle_end
 lui $4,0x5b
#ifdef TTT_EARLY_REV200
 addiu $4,$4,0x4a70
#else
 addiu $4,$4,0x45f0
#endif
 addiu $5,$zero,10
 addiu $6,$zero,4
 addiu $7,$zero,5
 addiu $8,$zero,16
 jal TTT_EARLY_FORMATTER
 addiu $9,$zero,430
freestyle_end:
 .word 0xdfb00020
 .word 0xdfbf0030
 jr $ra
 addiu $sp,$sp,64
