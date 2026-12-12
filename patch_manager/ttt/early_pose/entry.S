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
