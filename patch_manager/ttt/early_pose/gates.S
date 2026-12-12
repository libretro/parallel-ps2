.set noreorder
.set noat
.text
/* Exact early Japanese retail call targets; no inferred address delta. */
#if defined(TTT_EARLY_REV200)
#define EARLY_PRE_FRAME 0x41b0f8
#define EARLY_MFIFO_BEGIN 0x41d650
#define EARLY_SCANOUT_CONTINUE 0x4561e0
#define EARLY_SCANOUT_CLOCK 0x456248
#define EARLY_PUBLISH_RETURN 0x4567f8
#define EARLY_RESEED_TARGET 0x41c178
#define EARLY_RNG_RESUME 0x41b12c
#define EARLY_RNG_SKIP 0x41b160
#define EARLY_COUNT_RESUME 0x41b180
#define EARLY_COUNT_SKIP 0x41b190
#define EARLY_IRQ_TAIL 0x45bae0
#define EARLY_FIELD_TARGET 0x454cf0
#define EARLY_PAD_TARGET 0x478888
#define EARLY_STAGE_TARGET 0x433548
#define EARLY_POST_TARGET 0x41eb20
#else
#define EARLY_PRE_FRAME 0x41b0c8
#define EARLY_MFIFO_BEGIN 0x41d620
#define EARLY_SCANOUT_CONTINUE 0x455e20
#define EARLY_SCANOUT_CLOCK 0x455e88
#define EARLY_PUBLISH_RETURN 0x456438
#define EARLY_RESEED_TARGET 0x41c148
#define EARLY_RNG_RESUME 0x41b0fc
#define EARLY_RNG_SKIP 0x41b130
#define EARLY_COUNT_RESUME 0x41b150
#define EARLY_COUNT_SKIP 0x41b160
#define EARLY_IRQ_TAIL 0x45b720
#define EARLY_FIELD_TARGET 0x454930
#define EARLY_PAD_TARGET 0x4783f8
#define EARLY_STAGE_TARGET 0x433518
#define EARLY_POST_TARGET 0x41eaf0
#endif

/* Every gate preserves the full EE64 k0/k1 values and tail-call ABI. */
.macro early_gate name, target, n
.globl \name
\name:
 addiu $sp,$sp,-32
 .word 0xffba0000
 .word 0xffbb0010
 lui $k0,0xe
 lw $k1,0x7140($k0)
 beq $k1,$zero,1f
 nop
 lw $k1,(0x70e0+4*\n)($k0)
 addiu $k1,$k1,1
 sw $k1,(0x70e0+4*\n)($k0)
 .word 0xdfba0000
 .word 0xdfbb0010
 addiu $sp,$sp,32
 j \target
 nop
1:
 .word 0xdfba0000
 .word 0xdfbb0010
 addiu $sp,$sp,32
 jr $ra
 nop
.endm

early_gate early_field_gate, EARLY_FIELD_TARGET, 3
early_gate early_prelogic_gate, 0x4183b8, 4
early_gate early_pad_gate, EARLY_PAD_TARGET, 5
early_gate early_stage_gate, EARLY_STAGE_TARGET, 6
early_gate early_post_gate, EARLY_POST_TARGET, 7
early_gate early_reseed_gate, EARLY_RESEED_TARGET, 8

.globl early_rng_gate
early_rng_gate:
 addiu $sp,$sp,-32
 .word 0xffba0000
 .word 0xffbb0010
 lui $k0,0xe
 lw $k1,0x7140($k0)
 beq $k1,$zero,1f
 nop
 .word 0xdfba0000
 .word 0xdfbb0010
 addiu $sp,$sp,32
 lw $v1,-29680($gp) /* original 8C10 */
 lui $v0,1
 j EARLY_RNG_RESUME
 nop
1:
 .word 0xdfba0000
 .word 0xdfbb0010
 addiu $sp,$sp,32
 j EARLY_RNG_SKIP
 nop

.globl early_count_gate
early_count_gate:
 addiu $sp,$sp,-32
 .word 0xffba0000
 .word 0xffbb0010
 lui $k0,0xe
 lw $k1,0x7140($k0)
 beq $k1,$zero,1f
 nop
 addiu $v0,$v0,1
 lw $v1,-25440($gp) /* original 9CA0 */
 .word 0xdfba0000
 .word 0xdfbb0010
 addiu $sp,$sp,32
 j EARLY_COUNT_RESUME
 nop
1:
 .word 0xdfba0000
 .word 0xdfbb0010
 addiu $sp,$sp,32
 j EARLY_COUNT_SKIP
 nop

.globl early_parity_gate
early_parity_gate:
 addiu $sp,$sp,-32
 .word 0xffba0000
 .word 0xffbb0010
 lui $k0,0xe
 lw $k1,0x7140($k0)
 addu $v0,$v0,$k1
 sh $v0,-29908($gp) /* original 8B2C */
 .word 0xdfba0000
 .word 0xdfbb0010
 addiu $sp,$sp,32
 j 0x4175e8
 nop

.globl early_irq_gate
early_irq_gate:
 lui $t4,0xe
 lw $t5,0x7144($t4)
 addiu $t5,$t5,60
 lw $t6,0x7158($t4)
 sltu $t7,$t5,$t6
 bne $t7,$zero,1f
 nop
 subu $t5,$t5,$t6
 sw $t5,0x7144($t4)
 lw $t7,0x7148($t4)
 xori $t7,$t7,1
 sw $t7,0x7148($t4)
 addiu $sp,$sp,-96
 j EARLY_IRQ_TAIL
 lui $v1,0x1200
1:
 sw $t5,0x7144($t4)
 sync
 .word 0x42000038 /* EI, matching SDK callback skip ABI. */
 jr $ra
 move $v0,$zero

/* Only a completed EOF publication may change the display bank. The raw
 * physical interrupt clock remains in the original shared IRQ tail. */
.globl early_scanout_gate
early_scanout_gate:
 addiu $sp,$sp,-32
 .word 0xffba0000
 .word 0xffbb0010
 lui $k0,0xe
 lw $k1,0x70e4($k0)
 addiu $k1,$k1,1
 sw $k1,0x70e4($k0)
 lw $k1,0x7164($k0)
 beq $k1,$zero,1f
 nop
 lw $k1,0x7104($k0)
 addiu $k1,$k1,1
 sw $k1,0x7104($k0)
 sw $zero,0x7164($k0)
 .word 0xdfba0000
 .word 0xdfbb0010
 addiu $sp,$sp,32
 addiu $sp,$sp,-32
 lw $v0,-25112($gp)
 j EARLY_SCANOUT_CONTINUE
 nop
1:
 .word 0xdfba0000
 .word 0xdfbb0010
 addiu $sp,$sp,32
 addiu $sp,$sp,-32
 .word 0xffb00000
 .word 0xffbf0010
 lui $s0,0x89
 j EARLY_SCANOUT_CLOCK-4
 nop

.globl early_publish_gate
early_publish_gate:
 addiu $sp,$sp,-32
 .word 0xffba0000
 .word 0xffbb0010
 .word 0x42000039 /* DI: publish ready and completion atomically. */
 sw $v0,-25112($gp)
 lui $k0,0xe
 lw $k1,0x7108($k0)
 addiu $k1,$k1,1
 sw $k1,0x7108($k0)
 lw $k1,0x7168($k0)
 sw $k1,0x7164($k0)
 sync
 .word 0x42000038 /* EI */
 .word 0xdfba0000
 .word 0xdfbb0010
 j EARLY_PUBLISH_RETURN
 addiu $sp,$sp,32

/* EOF prepares its clear packet only after the next render was accepted. */
.globl early_defer_clear
early_defer_clear:
 lui $v0,0xe
 sw $a0,0x716c($v0)
 jr $ra
 nop
