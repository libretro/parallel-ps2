.set noreorder
.set noat
.text
.globl _start
_start:
    /* The stage pass optimizer has not established equivalent ordering
     * for the mode-8 cutscene path. Keep that path in the game's order. */
    lui $v0,0x005f
    lhu $v0,0x5c20($v0)
    li $v1,8
    beq $v0,$v1,original_order
    nop
    j 0x000ff060
    nop
original_order:
    jr $ra
    nop
