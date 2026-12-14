/* SLPS-20015 CRC 844B58EE: bounded field-coordinate UI converter.
 * Assemble for R5900 and link at F0000. The region-specific engine
 * heads, scalar tail and 64-byte direct-context prologue are audited. */
.set noreorder
.set noat
.text
.globl _start
_start:
    /* a0 selects the engine's draw list; a1 is its new end pointer. */
    sltu $t0,$zero,$a0
    sll $t0,$t0,3
    lui $t1,0x008a
    addiu $t1,$t1,-22784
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
    andi $a2,$t4,15
    move $a3,$t7
    andi $t3,$a2,6
    li $t5,4
    beq $t3,$t5,vertex
    nop
    li $t3,14
    bne $a2,$t3,next
    li $t5,16
    bne $t7,$t5,next
    nop
    /* A+D contains a raw GS register, not a PACKED vertex. */
    lbu $a2,8($t1)
    addiu $t3,$a2,-64
    sltiu $t3,$t3,2
    bnez $t3,scissor
    nop
    andi $t3,$a2,0xf6
    li $t5,4
    bne $t3,$t5,next
    li $a3,8
vertex:
    lui $t3,0x0010
    lw $t5,-8568($t3) /* FDE88: bit0=X expansion, bit1=Z16->Z24. */
    andi $t5,$t5,1
    beqz $t5,field_y
    nop
    lhu $t5,0($t1)
    addiu $t5,$t5,-32768
    sra $t3,$t5,3
    addu $t5,$t5,$t3
    ori $t3,$zero,32768
    addu $t5,$t5,$t3
    sh $t5,0($t1)
field_y:
    lui $t3,0x0010
    lw $t5,-8568($t3)
    andi $t5,$t5,4
    beqz $t5,depth
    nop
    srl $t3,$a3,2
    addu $t3,$t1,$t3
    lhu $t5,0($t3)
    sll $t5,$t5,1
    addiu $t5,$t5,-32768
    sh $t5,0($t3)
depth:
    lui $t3,0x0010
    lw $t5,-8568($t3)
    andi $t5,$t5,2
    beqz $t5,next
    nop
    srl $t3,$a3,1
    addu $t3,$t1,$t3
    andi $t2,$a2,1
    bnez $t2,read_plain_z
    nop
    li $t5,16
    bne $a3,$t5,read_plain_z
    nop
    lw $t5,0($t3)
    srl $t5,$t5,4
    sll $t5,$t5,8
    srl $t5,$t5,8
    b clamp_z
    nop
read_plain_z:
    lw $t5,0($t3)
    andi $t2,$a2,1
    bnez $t2,clamp_z
    nop
    sll $t5,$t5,8
    srl $t5,$t5,8
clamp_z:
    ori $t2,$zero,65535
    sltu $t2,$t2,$t5
    beqz $t2,expand_z
    nop
    ori $t5,$zero,65535
expand_z:
    srl $t2,$t5,8
    sll $t5,$t5,8
    or $t5,$t5,$t2
    andi $t2,$a2,1
    beqz $t2,store_xyzf
    nop
    b next
    sw $t5,0($t3)
store_xyzf:
    li $t2,8
    beq $a3,$t2,reglist_xyzf
    nop
    mthi $t0
    lw $t2,0($t3)
    lui $t0,0xf000
    ori $t0,$t0,15
    and $t2,$t2,$t0
    sll $t5,$t5,4
    or $t5,$t5,$t2
    sw $t5,0($t3)
    b next
    mfhi $t0
reglist_xyzf:
    sh $t5,0($t3)
    srl $t5,$t5,16
    sb $t5,2($t3)
    b next
    nop
scissor:
    lui $t3,0x0010
    lw $t5,-8568($t3)
    andi $t5,$t5,4
    beqz $t5,next
    nop
    lw $t5,4($t1)
    andi $t3,$t5,1023
    sll $t3,$t3,1
    addiu $t3,$t3,16
    srl $t5,$t5,16
    andi $t5,$t5,1023
    sll $t5,$t5,1
    addiu $t5,$t5,17
    sll $t5,$t5,16
    or $t5,$t5,$t3
    sw $t5,4($t1)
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
    j 0x00456a78
    move $a0,$a1
context1:
    move $a0,$a1
    addiu $sp,$sp,-64
    j 0x00456b20
    lui $v1,0x0089


code_end:
/* Japan 2.00 VS artwork occupies the central 448 progressive rows.
 * Original sprite helper coordinates are field rows: -8..0 and 224..232
 * become the added 16-row borders after the existing UI conversion.
 * Preserve the original caller RA and tail-call the original filter setup. */
.org 0x740
vs_borders:
    addiu $sp,$sp,-16
    .word 0xffbf0000 /* SD ra,0(sp), exact EE64 lane. */
    daddu $a0,$zero,$zero
    li $a1,-8
    li $a2,640
    li $a3,8
    ori $t0,$zero,65534
    jal 0x004995c0
    li $t1,128
    daddu $a0,$zero,$zero
    li $a1,224
    li $a2,640
    li $a3,8
    ori $t0,$zero,65534
    jal 0x004995c0
    li $t1,128
    .word 0xdfbf0000 /* LD ra,0(sp), exact EE64 lane. */
    addiu $sp,$sp,16
    li $a0,1
    j 0x0048ab80
    li $a1,1

/* Context-1 bridge. */
.org 0x7c0
    j 0x000f0000
    li $a0,1
