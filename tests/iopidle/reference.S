/* The existing emitted WaitLoop arithmetic, with register allocation
 * adapted to a pointer to {cycle,budget,deadline}. No C model is used. */
#ifdef __APPLE__
#define REF _iop_idle_reference
#else
#define REF iop_idle_reference
#endif
.text
.p2align 4
.globl REF
#if !defined(__APPLE__) && !defined(_WIN32)
.type REF,@function
#endif
REF:
#ifdef _WIN32
 movq %rcx,%r11
#else
 movq %rdi,%r11
#endif
 movl (%r11),%eax
 movl %eax,%ecx
 movl 4(%r11),%edx
 addl $7,%edx
 shrl $3,%edx
 addl %edx,%eax
 cmpl 8(%r11),%eax
 cmovnsl 8(%r11),%eax
 movl %eax,(%r11)
 subl %ecx,%eax
 shll $3,%eax
 subl %eax,4(%r11)
 setle %al
 movzbl %al,%eax
 ret
#if !defined(__APPLE__) && !defined(_WIN32)
.size REF,.-REF
.section .note.GNU-stack,"",@progbits
#endif
