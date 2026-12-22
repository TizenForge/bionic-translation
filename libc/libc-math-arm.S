/* One instruction converts with the rounding mode of FPSCR. The host library takes the generic path, and audio code
 * calls these for each sample. libc-math.c has llrint(), because VFP has no 64-bit conversion. */
	.syntax unified
	.arm
	.fpu vfpv3-d16
	.text

	.global bionic_lrint
	.type bionic_lrint, %function
bionic_lrint:
	vmov d0, r0, r1
	vcvtr.s32.f64 s0, d0
	vmov r0, s0
	bx lr
	.size bionic_lrint, . - bionic_lrint

	.global bionic_lrintf
	.type bionic_lrintf, %function
bionic_lrintf:
	vmov s0, r0
	vcvtr.s32.f32 s0, s0
	vmov r0, s0
	bx lr
	.size bionic_lrintf, . - bionic_lrintf

	.section .note.GNU-stack, "", %progbits
