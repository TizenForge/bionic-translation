#include <stddef.h>

_Thread_local int fixture_tls = 42;
static _Thread_local char local_tls[64] __attribute__((aligned(64)));
const char fixture_rodata[8192] = "rodata";
static int constructed, arguments;
static char **argument_vector, **environment;

__attribute__((constructor)) static void construct(int argc, char **argv, char **envp)
{
	constructed++;
	arguments = argc;
	argument_vector = argv;
	environment = envp;
}

int fixture_arguments(char ***argv, char ***envp)
{
	*argv = argument_vector;
	*envp = environment;
	return arguments;
}

int fixture_constructed(void)
{
	return constructed;
}

__attribute__((weak)) int fixture_weak(void)
{
	return 7;
}

int *fixture_tls_address(void)
{
	return &fixture_tls;
}

char *fixture_local_tls(void)
{
	return local_tls;
}

extern void fixture_absent_weak(void) __attribute__((weak));

int fixture_has_absent_weak(void)
{
	return fixture_absent_weak != NULL;
}

#if defined(__arm__)
/* R_ARM_REL32 against a preemptible symbol */
extern const int fixture_relative;
asm(".data\n.balign 4\n.globl fixture_relative\nfixture_relative: .word fixture_weak - .\n.text");

void *fixture_relative_target(void)
{
	return (char *)&fixture_relative + fixture_relative;
}
#endif

#if defined(__aarch64__)
/* The value 5 at the place of the relocation must have no effect, because the addend is in the relocation. */
extern const char *fixture_absolute;
asm(".data\n.balign 8\n.globl fixture_absolute\nfixture_absolute: .reloc ., R_AARCH64_ABS64, fixture_weak + 4\n.xword 5\n.text");

const char *fixture_absolute_target(void)
{
	return fixture_absolute - 4;
}
#endif
