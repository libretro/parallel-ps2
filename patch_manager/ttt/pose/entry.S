.set noreorder
.set noat
.text

.globl ttt_pose_entry
.ent ttt_pose_entry
ttt_pose_entry:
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
 jal ttt_pose_prepare
 nop
 lw $v0,184($sp)
 ctc1 $v0,$31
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
 j 0x000f8410
 addiu $sp,$sp,192
.end ttt_pose_entry

.globl ttt_pose_post
.ent ttt_pose_post
ttt_pose_post:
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
 jal ttt_pose_apply
 nop
 lw $v0,184($sp)
 ctc1 $v0,$31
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
 j 0x00357bd0
 addiu $sp,$sp,192
.end ttt_pose_post

.globl ttt_pose_sqrt
.ent ttt_pose_sqrt
ttt_pose_sqrt:
 .word 0x460c0004 /* R5900 SQRT.S f0,ft12; standard MIPS gas encodes Fs. */
 jr $ra
 nop
.end ttt_pose_sqrt

.globl ttt_pose_restore_bridge
.ent ttt_pose_restore_bridge
ttt_pose_restore_bridge:
 addiu $sp,$sp,-64
 .word 0xffa80000 /* sd $8,0($sp) */
 .word 0xffa90008 /* sd $9,8($sp) */
 .word 0xffaa0010 /* sd $10,16($sp) */
 .word 0xffab0018 /* sd $11,24($sp) */
 .word 0xffac0020 /* sd $12,32($sp) */
 .word 0xffad0028 /* sd $13,40($sp) */
 .word 0xffae0030 /* sd $14,48($sp) */
 lui $t0,%hi(ttt_pose_restores+0)
 addiu $t0,$t0,%lo(ttt_pose_restores+0)
 lw $t1,0($t0)
 li $t6,0x504f5345
 bne $t1,$t6,.Lskip0
 nop
 li $t1,0x879ba0
 li $t2,0xba450
 li $t3,16
.Lroot0:
 lw $t4,0($t2)
 lw $t6,0($t1)
 beq $t4,$t6,.Lrootnext0
 nop
 sw $t4,0($t1)
.Lrootnext0:
 addiu $t1,$t1,4
 addiu $t2,$t2,4
 addiu $t3,$t3,-1
 bne $t3,$zero,.Lroot0
 nop
 li $t1,0x87a3f0
 li $t2,0xbaca0
 lui $t5,%hi(ttt_pose_counts+0)
 lw $t5,%lo(ttt_pose_counts+0)($t5)
 addiu $t6,$t5,-98
 sltiu $t6,$t6,65
 bne $t6,$zero,.Lcount0
 nop
 lui $t5,%hi(ttt_pose_counts+4)
 lw $t5,%lo(ttt_pose_counts+4)($t5)
 addiu $t6,$t5,-98
 sltiu $t6,$t6,65
 bne $t6,$zero,.Lcount1
 nop
 li $t5,98
.Lcount1:
.Lcount0:
.Ljoint0:
 li $t3,44
.Lword0:
 lw $t4,0($t2)
 lw $t6,0($t1)
 beq $t4,$t6,.Lwordnext0
 nop
 sw $t4,0($t1)
.Lwordnext0:
 addiu $t1,$t1,4
 addiu $t2,$t2,4
 addiu $t3,$t3,-1
 bne $t3,$zero,.Lword0
 nop
 addiu $t1,$t1,16
 addiu $t2,$t2,16
 addiu $t5,$t5,-1
 bne $t5,$zero,.Ljoint0
 nop
 sw $zero,0($t0)
.Lskip0:
 lui $t0,%hi(ttt_pose_restores+4)
 addiu $t0,$t0,%lo(ttt_pose_restores+4)
 lw $t1,0($t0)
 li $t6,0x504f5345
 bne $t1,$t6,.Lskip1
 nop
 li $t1,0x885440
 li $t2,0xc2c30
 li $t3,16
.Lroot1:
 lw $t4,0($t2)
 lw $t6,0($t1)
 beq $t4,$t6,.Lrootnext1
 nop
 sw $t4,0($t1)
.Lrootnext1:
 addiu $t1,$t1,4
 addiu $t2,$t2,4
 addiu $t3,$t3,-1
 bne $t3,$zero,.Lroot1
 nop
 li $t1,0x885c90
 li $t2,0xc3480
 li $t5,98
.Ljoint1:
 li $t3,44
.Lword1:
 lw $t4,0($t2)
 lw $t6,0($t1)
 beq $t4,$t6,.Lwordnext1
 nop
 sw $t4,0($t1)
.Lwordnext1:
 addiu $t1,$t1,4
 addiu $t2,$t2,4
 addiu $t3,$t3,-1
 bne $t3,$zero,.Lword1
 nop
 addiu $t1,$t1,16
 addiu $t2,$t2,16
 addiu $t5,$t5,-1
 bne $t5,$zero,.Ljoint1
 nop
 sw $zero,0($t0)
.Lskip1:
 .word 0xdfa80000 /* ld $8,0($sp) */
 .word 0xdfa90008 /* ld $9,8($sp) */
 .word 0xdfaa0010 /* ld $10,16($sp) */
 .word 0xdfab0018 /* ld $11,24($sp) */
 .word 0xdfac0020 /* ld $12,32($sp) */
 .word 0xdfad0028 /* ld $13,40($sp) */
 .word 0xdfae0030 /* ld $14,48($sp) */
 lui $v0,0x000f
 ori $v0,$v0,0xff0c
 j 0x000fa130
 addiu $sp,$sp,64
.end ttt_pose_restore_bridge
