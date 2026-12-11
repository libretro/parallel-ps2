/* USA 67454C1E reference assembly. Assemble -march=r5900 and link
 * .text at 0xFDE90. guest.c executes the actual installed per-build words.
 * Regional tables retarget engine loads and external tail jumps only. */
.set noreorder
.set noat
.text
.globl _start
_start:
    /* a0 selects the engine's draw list; a1 is its new end pointer. */
    sltu $t0,$zero,$a0
    sll $t0,$t0,3
    lui $t1,0x008c
    addiu $t1,$t1,-11504
    addu $t1,$t1,$t0
    lw $t1,0x40($t1)
    move $t8,$zero
    move $t9,$t1
tag:
    beq $t1,$a1,pass_end
    nop
    subu $t2,$a1,$t1
    addiu $t3,$t2,-16
    sltiu $t3,$t3,1009
    beqz $t3,done
    nop
    lw $v1,0($t1)
    andi $v1,$v1,0x7fff
    lw $t4,4($t1)
    srl $t5,$t4,26
    andi $t5,$t5,3
    sltiu $t3,$t5,2
    beqz $t3,done
    nop
    li $t7,16
    srlv $t7,$t7,$t5
    srl $t6,$t4,28
    li $t3,16
    movz $t6,$t3,$t6
    move $v0,$t6
    multu $t6,$v1
    mflo $v1
    sll $t3,$v1,4
    srlv $t3,$t3,$t5
    addiu $t3,$t3,16
    addu $t0,$t1,$t3
    sltu $t3,$t2,$t3
    bnez $t3,done
    nop
    beqz $t8,advance
    nop
    beqz $v1,advance
    nop
    .word 0xdd2c0008 /* Real EE64 LD; O32 gas expands ld into two LW. */
    nop /* Keep the audited helper layout stable for existing states. */
    move $at,$t4
    addiu $t1,$t1,16
loop:
    /* XYZF2/XYZ2 and their no-kick XYZF3/XYZ3 counterparts. */
    andi $t3,$t4,6
    li $t5,4
    bne $t3,$t5,next
    nop
    lhu $t5,0($t1)
    addiu $t5,$t5,-32768
    sra $t3,$t5,3
    addu $t5,$t5,$t3
    ori $t3,$zero,32768
    addu $t5,$t5,$t3
    sh $t5,0($t1)
next:
    dsrl $t4,$t4,4
    addu $t1,$t1,$t7
    addiu $v1,$v1,-1
    beqz $v1,advance
    addiu $t6,$t6,-1
    bnez $t6,loop
    nop
    move $t6,$v0
    b loop
    move $t4,$at
advance:
    addiu $t1,$t0,15
    li $t3,-16
    and $t1,$t1,$t3
    b tag
    nop
pass_end:
    bnez $t8,done
    nop
    li $t8,1
    b tag
    move $t1,$t9
done:
    bnez $a0,context1
    nop
    j 0x00399580
    move $a0,$a1
context1:
    j 0x00399650
    move $a0,$a1
.org 0x150
.globl direct1
direct1:
    move $a1,$a0
    li $a0,1
    j _start
    nop
.org 0x160
.globl movie
movie:
    srl $t2,$s3,3
    addu $t2,$t2,$s3
    j 0x0039d580
    nop
