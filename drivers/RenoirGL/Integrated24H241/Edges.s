.text
.globl _originalBind,_originalSubmit,_check,_limit,_listStorage,_constStorage,_textureStorage
_originalBind:
 pushq %rbp
 movq %rsp,%rbp
 pushq %r14
 jmp _bindRest
_originalSubmit:
 pushq %rbp
 movq %rsp,%rbp
 pushq %r15
 jmp _submitRest
// 5926..592d, with original aligned frame and five callee-saved values.
_check:
 movq %rbx,%rdi
 movl %r12d,%esi
 movl %r15d,%edx
 movq -56(%rbp),%rcx
 movq %r14,%r8
 callq _reserve
 testl %eax,%eax
 jnz 1f
 movl $65535,%eax
 jmp _reject
1:
 // Original uses the ID vector at +8, not the object vector.
 movq 8(%rbx),%rax
 movl %r12d,(%rax,%r13,4)
 jmp _commitRest
_limit:
 movq %rdi,%r11
 movq %rsi,%rdi
 movl %eax,%esi
 pushq %r11
 callq _budget
 popq %rdi
 retq
_listStorage:
 movq 16(%rbx),%rax
 movq 0x3200(%rax),%rax
 retq
_constStorage:
 movq 0x3208(%rbx,%r14,8),%rax
 retq
_textureStorage:
 imulq $48,%r14,%rax
 movq 0x3230(%rbx,%rax),%rax
 retq
.globl _client
_client:
 testq %rax,%rax
 jz 1f
 cmpq $0,-56(%rbp)
 je 1f
 movl 256(%rax),%r12d
 jmp _clientRest
1:
 movl $65535,%eax
 jmp _reject
// gldClearFramebufferData, single incoming edge from 4b085. Before writes to
// the surface and context. Live inputs EAX and RSI, callee-saved registers,
// and stack locals. The original cmp below defines the outgoing flags.
.globl _clearAdmission
_clearAdmission:
 cmpl $0,0x3284(%rbx)
 je 1f
 pushq %rax
 pushq %rsi
 leaq 0x3080(%rbx),%rdi
 movq 24(%r15),%rsi
 movl $28,%edx
 callq _earlyClear
 testl %eax,%eax
 popq %rsi
 popq %rax
 je _clearExit
1:
 cmpq $0,0xb0(%r15)
 jmp _clearRest
.globl _ringEdge
_ringEdge:
 cmpl $0,0x3284(%rbx)
 jne 1f
 movq (%r14),%rdi
 testq %rdi,%rdi
 jmp _ringStock
1:
 movd %xmm0,%r12d
 vzeroupper
 movq %rbx,%rdi
 movq %r14,%rsi
 movl %r12d,%edx
 callq _stageRing
 testq %rax,%rax
 je _ringExit
 movq %rax,%r15
 jmp _ringReady

// CopyBufferData originally marked the destination valid before Hwl_Memcpy.
// Save the exact combined flag/serial word, keep the stack aligned, and
// restore it if either binding or the underlying UBM operation failed.
.globl _copyEdge
_copyEdge:
 pushq %rdi
 pushq %rdx
 pushq 24(%rdx)
 pushq %rax
 movl $-1,28(%rdx)
 orl $0x2401,%r10d
 movl %r10d,24(%rdx)
 movq 16(%rsi),%rax
 movq (%rax),%rsi
 movq 16(%rdx),%rax
 movq (%rax),%rdx
 callq _copyBody
 popq %rax
 popq %rcx
 popq %rdx
 popq %rdi
 cmpl $0,0x327c(%rdi)
 je _copySuccess
 movq %rcx,24(%rdx)
 xorl %eax,%eax
 jmp _copyExit
// Duplicate ID must be backed by the same held object before write upgrade.
.globl _duplicate
_duplicate:
 movq 24(%rbx),%rsi
 cmpq %r14,(%rsi,%rax,8)
 jne 1f
 cmpl $0,-44(%rbp)
 je _reject
 jmp _upgrade
1:
 movl $65535,%eax
 jmp _reject
.globl _stockSpace
_stockSpace:
 pushq %rbp
 movq %rsp,%rbp
 pushq %r15
 jmp _spaceRest

// Compare callback identity without a new imported pointer.
.globl _ownsSpace
_ownsSpace:
 leaq _spaceEntry(%rip),%rax
 cmpq %rax,0x5070(%rdi)
 sete %al
 movzbl %al,%eax
 retq

// Each edge runs with its original frame. A failed Mercury handoff cannot
// establish a new buffer or release the previous list on this path.
.globl _afterSubmit,_afterRenew,_afterHeader,_initialHeader
_afterSubmit:
 cmpl $0,0x327c(%rbx)
 jne _submitExit
 incl 0x94(%rbx)
 jmp _submitTest
_afterRenew:
 cmpl $0,0x327c(%rbx)
 jne 1f
 cmpq $0,0xd58(%rbx)
 jmp _headerTest
1:
 addq $8,%rsp
 popq %rbx
 popq %rbp
 retq
_afterHeader:
 cmpl $0,0x327c(%rbx)
 jne _submitExit
 testq %r15,%r15
 je _submitSave
 jmp _segmentStart
_initialHeader:
 cmpl $0,0x327c(%rbx)
 jne _initialExit
 movq %rbx,%rdi
 callq _startSegment
 jmp _initialSave
// Native fresh-ID path. Round managed resident bytes up in KiB without
// overflowing even at UINT64_MAX. The stock 64-bit limit check follows.
.globl _price
_price:
 movq 16(%rbx),%rax
 cmpl $0,0x3284(%rax)
 je 1f
 testq $1023,%r15
 jz 1f
 shrq $10,%r15
 incq %r15
 jmp 2f
1:
 shrq $10,%r15
2:
 movl 32(%rbx),%ecx
 jmp _priceRest
