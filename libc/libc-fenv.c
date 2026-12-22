#include <fenv.h>

// The target of the FE_DFL_ENV macro of bionic.
const fenv_t __fe_dfl_env = {
#if defined(__x86_64__)
	.__control_word = 0x37f, .__tags = 0xffff, .__mxcsr = 0x1f80,
#elif defined(__i386__)
	.__control_word = 0x37f, .__tags = 0xffff,
#else
	0,
#endif
};

#if defined(__arm__) || defined(__aarch64__)
// bionic has the rounding modes 0 to 3, and the host has them at their place in the control register.

#define RMODE_SHIFT 22

int bionic_fegetround(void)
{
	return fegetround() >> RMODE_SHIFT;
}

int bionic_fesetround(int mode)
{
	return mode < 0 || mode > 3 ? -1 : fesetround(mode << RMODE_SHIFT);
}

// The host executes an operation for each exception, and an overflow or underflow then also sets FE_INEXACT.
int bionic_feraiseexcept(int exceptions)
{
	fexcept_t flags = exceptions;
	return fesetexceptflag(&flags, exceptions);
}

int bionic_feupdateenv(const fenv_t *env)
{
	int exceptions = fetestexcept(FE_ALL_EXCEPT);
	int ret = fesetenv(env);
	return ret ? ret : bionic_feraiseexcept(exceptions);
}

// The hardware has no traps, and the host reports an error for a request to disable them.
int bionic_feenableexcept(int exceptions)
{
	(void)exceptions;
	return -1;
}

int bionic_fedisableexcept(int exceptions)
{
	(void)exceptions;
	return 0;
}

int bionic_fegetexcept(void)
{
	return 0;
}
#endif
