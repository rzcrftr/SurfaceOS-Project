// 24H241 AMD RenderVertexArray, before the first instruction of a new draw.
// Preserve all integer arguments, including stack arguments and the caller's
// stack alignment. No rotation from a partially encoded writer.
.text
.globl _arrayEntry
_arrayEntry:
 cmpl $0,0x3284(%rdi)             // managed
 je Lresume
 cmpl $0,0x327c(%rdi)             // invalid
 jne Lstop
 // Bound the array inputs before emitting the first command. The native
 // loop at 45ab6 and 45af6 uses the count from 1c00. Include the index
 // and indirect slots 24 and 25. Keep actual charges in the native list.
 movzwl 0x3080(%rdi),%r11d
 movl 0x1c00(%rdi),%r10d
 leaq 2(%r11,%r10),%r11
 cmpq $256,%r11
 jbe Lresume
 // Reuse the driver's checked submit and renewal path at an array boundary.
 // An empty segment has no work to retire. Existing handles can be reused.
 testb $0x10,0x30ef(%rdi)         // native path suppresses new header
 jne Lresume
 movq 0xd68(%rdi),%r11
 cmpq 0x3100(%rdi),%r11
 jne Lrotate
 movq 0x1168(%rdi),%r11
 cmpq 0x3108(%rdi),%r11
 je Lresume
Lrotate:
 pushq %rbp
 movq %rsp,%rbp
 pushq %rdi
 pushq %rsi
 pushq %rdx
 pushq %rcx
 pushq %r8
 pushq %r9
 movl $2,%esi
 callq _submit
 popq %r9
 popq %r8
 popq %rcx
 popq %rdx
 popq %rsi
 popq %rdi
 popq %rbp
 cmpl $0,0x327c(%rdi)
 jne Lstop
Lresume:
 pushq %rbp
 movq %rsp,%rbp
 pushq %r15
 jmp _drawRest
Lstop:
 xorl %eax,%eax
 retq
