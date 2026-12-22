/* The glibc functions do not check the buffer. This is the layout of Android 12: rbx, rbp, r12-r15, rsp, the return
 * address, the cookie with the save flag, the kernel signal mask, and the checksum of the first eight words.
 * The cookie hides the registers. */
	.text

	.set PC, 56
	.set SIGFLAG, 64
	.set SIGMASK, 72
	.set CHECKSUM, 80

	.macro function name
	.global \name
	.type \name, @function
\name:
	.endm

	.macro checksum to, from
	xorl %e\to, %e\to
	.irp offset, 0, 8, 16, 24, 32, 40, 48, 56
	xorq \offset(\from), %r\to
	.endr
	.endm

	.macro change_mask how, new, old
	movl $14, %eax
	movl \how, %edi
	\new
	\old
	movl $8, %r10d
	syscall
	.endm

	function bionic_setjmp
	movl $1, %esi
	jmp sigsetjmp_common
	.size bionic_setjmp, .-bionic_setjmp

	function bionic__setjmp
	xorl %esi, %esi
	jmp sigsetjmp_common
	.size bionic__setjmp, .-bionic__setjmp

	function bionic_sigsetjmp
sigsetjmp_common:
	movq %rdi, %r8
	movl setjmp_cookie(%rip), %ecx
	movq %rcx, %rax
	testl %esi, %esi
	setne %dl
	movzbl %dl, %edx
	orq %rdx, %rax
	movq %rax, SIGFLAG(%r8)

	.set offset, 0
	.irp register, rbx, rbp, r12, r13, r14, r15, rsp
	movq %\register, %rax
	xorq %rcx, %rax
	movq %rax, offset(%r8)
	.set offset, offset + 8
	.endr
	movq (%rsp), %rax
	xorq %rcx, %rax
	movq %rax, PC(%r8)
	checksum ax, %r8
	movq %rax, CHECKSUM(%r8)

	testl %esi, %esi
	jz 1f
	/* the kernel overwrites rcx and r11 */
	change_mask $0, "xorl %esi, %esi", "leaq SIGMASK(%r8), %rdx"
1:
	xorl %eax, %eax
	ret
	.size bionic_sigsetjmp, .-bionic_sigsetjmp

	function bionic_siglongjmp
	movq %rdi, %r8
	movl %esi, %r9d
	checksum ax, %r8
	cmpq CHECKSUM(%r8), %rax
	jne 3f
	movq SIGFLAG(%r8), %rax
	movl setjmp_cookie(%rip), %ecx
	movq %rax, %rdx
	andq $-2, %rdx
	cmpq %rcx, %rdx
	jne 4f
	testb $1, %al
	jz 1f
	change_mask $2, "leaq SIGMASK(%r8), %rsi", "xorl %edx, %edx"
	movl setjmp_cookie(%rip), %ecx
1:
	.set offset, 0
	/* A signal can arrive here, so rsp must never have a hidden value. */
	.irp register, rbx, rbp, r12, r13, r14, r15, rsp
	movq offset(%r8), %rax
	xorq %rcx, %rax
	movq %rax, %\register
	.set offset, offset + 8
	.endr
	movq PC(%r8), %rdx
	xorq %rcx, %rdx
	movl %r9d, %eax
	testl %eax, %eax
	jnz 2f
	incl %eax
2:
	movq %rdx, (%rsp)
	ret
3:
	andq $-16, %rsp
	call setjmp_checksum_mismatch
4:
	andq $-16, %rsp
	call setjmp_cookie_mismatch
	.size bionic_siglongjmp, .-bionic_siglongjmp

	.irp alias, bionic_longjmp, bionic__longjmp
	.global \alias
	.type \alias, @function
	.set \alias, bionic_siglongjmp
	.endr

	.section .note.GNU-stack, "", @progbits
