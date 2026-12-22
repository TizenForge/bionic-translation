/* The bionic jmp_buf on 32-bit ARM is 256 bytes, and glibc writes its mask flag at byte 256 and its 128-byte
 * signal mask after it, so the glibc functions overwrite the stack of the app. This is the layout of Android 12.
 * The words are the cookie with the save flag, the kernel signal mask (2), unused, d8-d15 (16), fpscr,
 * r4-r11, lr, sp, and the checksum of all words before it. The cookie hides the core registers. */
	.syntax unified
	.arm
	.fpu vfpv3-d16
	.text

#define FLOATS 16
#define FPSCR 80
#define CORE 84
#define CHECKSUM 124

	.macro load_cookie to
	ldr \to, .Lcookie\@
.Lbase\@:
	add \to, pc, \to
	ldr \to, [\to]
	b .Lnext\@
.Lcookie\@:
	.word setjmp_cookie - (.Lbase\@ + 8)
.Lnext\@:
	.endm

	.macro checksum to, from, scratch
	mov \to, #0
	.set offset, 0
	.rept CHECKSUM / 4
	ldr \scratch, [\from, #offset]
	eor \to, \to, \scratch
	.set offset, offset + 4
	.endr
	.endm

	.global bionic_sigsetjmp
	.type bionic_sigsetjmp, %function
bionic_sigsetjmp:
	load_cookie r2
	cmp r1, #0
	orrne r3, r2, #1
	moveq r3, r2
	str r3, [r0]
	.set offset, CORE
	.irp register, r4, r5, r6, r7, r8, r9, r10, r11, lr, sp
	eor r3, \register, r2
	str r3, [r0, #offset]
	.set offset, offset + 4
	.endr
	add r3, r0, #FLOATS
	vstmia r3, {d8-d15}
	vmrs r3, fpscr
	str r3, [r0, #FPSCR]
	mov ip, r0
	cmp r1, #0
	beq 1f
	push {r7, lr}
	mov r0, #0
	mov r1, #0
	add r2, ip, #4
	mov r3, #8
	mov r7, #175
	svc #0
	pop {r7, lr}
1:
	checksum r1, ip, r2
	str r1, [ip, #CHECKSUM]
	mov r0, #0
	bx lr
	.size bionic_sigsetjmp, .-bionic_sigsetjmp

	.global bionic_siglongjmp
	.type bionic_siglongjmp, %function
bionic_siglongjmp:
	mov ip, r0
	mov lr, r1
	checksum r2, ip, r3
	ldr r3, [ip, #CHECKSUM]
	cmp r2, r3
	bne setjmp_checksum_mismatch
	load_cookie r4
	ldr r0, [ip]
	bic r3, r0, #1
	cmp r3, r4
	bne setjmp_cookie_mismatch
	tst r0, #1
	beq 1f
	mov r0, #2
	add r1, ip, #4
	mov r2, #0
	mov r3, #8
	mov r7, #175
	svc #0
1:
	add r2, ip, #FLOATS
	vldmia r2, {d8-d15}
	ldr r2, [ip, #FPSCR]
	vmsr fpscr, r2
	mov r0, lr
	mov r2, r4
	.set offset, CORE
	.irp register, r4, r5, r6, r7, r8, r9, r10, r11, lr
	ldr r3, [ip, #offset]
	eor \register, r3, r2
	.set offset, offset + 4
	.endr
	/* A signal can arrive here, so sp must never have a hidden value. */
	ldr r3, [ip, #offset]
	eor sp, r3, r2
	cmp r0, #0
	moveq r0, #1
	bx lr
	.size bionic_siglongjmp, .-bionic_siglongjmp

	.global bionic_setjmp
	.type bionic_setjmp, %function
bionic_setjmp:
	mov r1, #1
	b bionic_sigsetjmp
	.size bionic_setjmp, .-bionic_setjmp

	.global bionic__setjmp
	.type bionic__setjmp, %function
bionic__setjmp:
	mov r1, #0
	b bionic_sigsetjmp
	.size bionic__setjmp, .-bionic__setjmp

	.global bionic_longjmp
	.type bionic_longjmp, %function
	.set bionic_longjmp, bionic_siglongjmp
	.global bionic__longjmp
	.type bionic__longjmp, %function
	.set bionic__longjmp, bionic_siglongjmp

	.section .note.GNU-stack, "", %progbits
