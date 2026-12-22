/* A guest calls the copy of the unwinder in this library, because the copy of the host does not know the guest libraries.
 * A jump adds no frame to the backtrace. */

#if defined(__arm__)
	.syntax unified
	.arm
#define JUMP(name) b name
#define TYPE %function
#elif defined(__aarch64__)
#define JUMP(name) b name
#define TYPE %function
#else
#define JUMP(name) jmp name
#define TYPE @function
#endif

.macro guest_export name
	.globl bionic_\name
	.type bionic_\name, TYPE
bionic_\name:
	JUMP(\name)
	.size bionic_\name, . - bionic_\name
.endm

	.text
	.p2align 4
	guest_export _Unwind_Backtrace
	guest_export _Unwind_DeleteException
	guest_export _Unwind_ForcedUnwind
	guest_export _Unwind_GetCFA
	guest_export _Unwind_GetDataRelBase
	guest_export _Unwind_GetLanguageSpecificData
	guest_export _Unwind_GetRegionStart
	guest_export _Unwind_GetTextRelBase
	guest_export _Unwind_RaiseException
	guest_export _Unwind_Resume
	guest_export _Unwind_Resume_or_Rethrow
#if defined(__arm__)
	guest_export _Unwind_Complete
	guest_export _Unwind_VRS_Get
	guest_export _Unwind_VRS_Pop
	guest_export _Unwind_VRS_Set
	guest_export __aeabi_unwind_cpp_pr0
	guest_export __aeabi_unwind_cpp_pr1
	guest_export __aeabi_unwind_cpp_pr2
	guest_export __gnu_unwind_frame
#else
	guest_export _Unwind_FindEnclosingFunction
	guest_export _Unwind_Find_FDE
	guest_export _Unwind_GetGR
	guest_export _Unwind_GetIP
	guest_export _Unwind_GetIPInfo
	guest_export _Unwind_SetGR
	guest_export _Unwind_SetIP
#endif

	.section .note.GNU-stack, "", %progbits
