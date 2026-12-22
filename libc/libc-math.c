#define _GNU_SOURCE
#include <complex.h>
#include <dlfcn.h>
#include <fenv.h>
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>

#define BIT(x) (1 << x)

#define	BIONIC_FP_INFINITE  BIT(0)
#define	BIONIC_FP_NAN       BIT(1)
#define	BIONIC_FP_NORMAL    BIT(2)
#define	BIONIC_FP_SUBNORMAL BIT(3)
#define	BIONIC_FP_ZERO      BIT(4)

#define bionic_fpclassify(x) __builtin_fpclassify(BIONIC_FP_NAN, \
                                                  BIONIC_FP_INFINITE, \
                                                  BIONIC_FP_NORMAL, \
                                                  BIONIC_FP_SUBNORMAL, \
                                                  BIONIC_FP_ZERO, \
                                                  x)

/* on x86(_64), androideabi uses different long double ABI */
#if defined(__i386__)
	typedef double b_long_double;
#elif defined (__x86_64__)
	typedef __float128 b_long_double;
#else
	typedef long double b_long_double;
#endif

int bionic_isnan(double val) {
	return isnan(val);
}

int bionic___fpclassify(double d)
{
	return bionic_fpclassify(d);
}
int bionic___fpclassifyf(float f)
{
	return bionic_fpclassify(f);
}
int bionic___fpclassifyd(double d)
{
	return bionic_fpclassify(d);
}
int bionic___fpclassifyl(b_long_double e)
{
	return bionic_fpclassify(e);
}

int bionic_isfinitef(float f)
{
	return isfinite(f);
}

int bionic___isfinitel(b_long_double e)
{
	return isfinite(e);
}

int bionic_isfinitel(b_long_double e)
{
	return isfinite(e);
}

int bionic___isnormal(double d)
{
	return isnormal(d);
}

int bionic___isnormalf(float f)
{
	return isnormal(f);
}

int bionic_isnormalf(float f)
{
	return isnormal(f);
}

int bionic___isnormall(b_long_double e)
{
	return isnormal(e);
}

int bionic_isnormall(b_long_double e)
{
	return isnormal(e);
}

int bionic___signbitl(b_long_double e)
{
	return signbit(e) != 0;
}

int bionic_isnanl(b_long_double e)
{
	return isnan(e);
}

int bionic___isnanl(b_long_double e)
{
	return isnan(e);
}

int bionic_isinfl(b_long_double e)
{
	return isinf(e) ? e > 0 ? 1 : -1 : 0;
}

int bionic___isinfl(b_long_double e)
{
	return bionic_isinfl(e);
}

double bionic_gamma_r(double x, int *sign)
{
	return lgamma_r(x, sign);
}

float bionic_gammaf_r(float x, int *sign)
{
	return lgammaf_r(x, sign);
}

#if FP_ILOGB0 != -INT_MAX || FP_ILOGBNAN != INT_MAX
#define ILOGB(name, type) \
	int bionic_##name(type x) { return x == 0 ? -INT_MAX : isnan(x) ? INT_MAX : name(x); }
ILOGB(ilogb, double)
ILOGB(ilogbf, float)
#endif

/* Bionic gives 31 bits of the quotient, and glibc gives 3. fmod removes the higher bits without a rounding error. */
double bionic_remquo(double x, double y, int *quotient_bits)
{
	double remainder = remquo(x, y, quotient_bits);
	if (!isfinite(x) || isnan(remainder))
		return remainder;
	double low = fmod(fabs(x), fabs(y) * 0x1p31);
	uint32_t quotient = llrint((low - (signbit(x) ? -remainder : remainder)) / fabs(y)) & INT32_MAX;
	*quotient_bits = !signbit(x) != !signbit(y) ? -(int)quotient : (int)quotient;
	return remainder;
}

float bionic_remquof(float x, float y, int *quotient_bits)
{
	return bionic_remquo(x, y, quotient_bits);
}

#if LDBL_MANT_DIG == DBL_MANT_DIG
long double bionic_remquol(long double x, long double y, int *quotient_bits)
{
	return bionic_remquo(x, y, quotient_bits);
}
#endif

double bionic_fdim(double x, double y)
{
	return isnan(x) ? x : isnan(y) ? y : x > y ? x - y : 0;
}

float bionic_fdimf(float x, float y)
{
	return isnan(x) ? x : isnan(y) ? y : x > y ? x - y : 0;
}

#if LDBL_MANT_DIG == DBL_MANT_DIG
long double bionic_fdiml(long double x, long double y)
{
	return bionic_fdim(x, y);
}

double _Complex bionic_cpow(double _Complex x, double _Complex y);
long double _Complex bionic_cpowl(long double _Complex x, long double _Complex y)
{
	return bionic_cpow(x, y);
}
#endif

#if defined(__arm__) && defined(__GLIBC__)
double android_log2(double x);
float android_powf(float x, float y);

// Since these versions, glibc has the same routines as Android 12 and calls them faster. The library of the TV fuses multiplications, so one log2 result of 5000 differs in the last bit.
static double (*find_log2(void))(double)
{
	void *host = dlvsym(RTLD_DEFAULT, "log2", "GLIBC_2.29");
	return host ? host : android_log2;
}

static float (*find_powf(void))(float, float)
{
	void *host = dlvsym(RTLD_DEFAULT, "powf", "GLIBC_2.27");
	return host ? host : android_powf;
}

double bionic_log2(double x) __attribute__((ifunc("find_log2")));
float bionic_powf(float x, float y) __attribute__((ifunc("find_powf")));
#endif

#ifdef __arm__
// The host library can be one that calculates without the VFP unit, and such a library ignores the rounding mode.

#define ROUNDING(type, suffix, limit) \
	type bionic_rint##suffix(type x) \
	{ \
		type big = __builtin_copysign##suffix(limit, x); \
		if (!(__builtin_fabs##suffix(x) < limit)) \
			return x + 0; \
		volatile type sum = x + big; \
		return __builtin_copysign##suffix(sum - big, x); \
	} \
	type bionic_nearbyint##suffix(type x) \
	{ \
		uint32_t state; \
		__asm__ volatile("vmrs %0, fpscr" : "=r"(state)); \
		volatile type result = bionic_rint##suffix(x); \
		__asm__ volatile("vmsr fpscr, %0" : : "r"(state)); \
		return result; \
	} \
	long long bionic_llrint##suffix(type x) \
	{ \
		return llrint##suffix(bionic_rint##suffix(x)); \
	}
ROUNDING(double, , 0x1p52)
ROUNDING(float, f, 0x1p23f)
ROUNDING(long double, l, 0x1p52L)

long bionic_lrint(double x);

long bionic_lrintl(long double x)
{
	return bionic_lrint(x);
}
#endif

/* these long double functions are not bionic-exclusive, but they are incompatible on x86(_64) */

#if defined(__i386__) || defined (__x86_64__)

b_long_double bionic_acosl(b_long_double x)
{
	return acosl(x);
}

b_long_double bionic_asinl(b_long_double x)
{
	return asinl(x);
}

b_long_double bionic_atanl(b_long_double x)
{
	return atanl(x);
}

b_long_double bionic_atan2l(b_long_double y, b_long_double x)
{
	return atan2l(y, x);
}

b_long_double bionic_cosl(b_long_double x)
{
	return cosl(x);
}

b_long_double bionic_sinl(b_long_double x)
{
	return sinl(x);
}

b_long_double bionic_tanl(b_long_double x)
{
	return tanl(x);
}

b_long_double bionic_acoshl(b_long_double x)
{
	return acoshl(x);
}

b_long_double bionic_asinhl(b_long_double x)
{
	return asinhl(x);
}

b_long_double bionic_atanhl(b_long_double x)
{
	return atanhl(x);
}

b_long_double bionic_coshl(b_long_double x)
{
	return coshl(x);
}

b_long_double bionic_sinhl(b_long_double x)
{
	return sinhl(x);
}

b_long_double bionic_tanhl(b_long_double x)
{
	return tanhl(x);
}

b_long_double bionic_expl(b_long_double x)
{
	return expl(x);
}

b_long_double bionic_exp2l(b_long_double x)
{
	return exp2l(x);
}

b_long_double bionic_expm1l(b_long_double x)
{
	return expm1l(x);
}

b_long_double bionic_frexpl(b_long_double x, int* exponent)
{
	return frexpl(x, exponent);
}

int bionic_ilogbl(b_long_double x)
{
	return x == 0 ? -INT_MAX : isnan(x) ? INT_MAX : ilogbl(x);
}

b_long_double bionic_ldexpl(b_long_double x, int exponent)
{
	return ldexpl(x, exponent);
}

b_long_double bionic_logl(b_long_double x)
{
	return logl(x);
}

b_long_double bionic_log10l(b_long_double x)
{
	return log10l(x);
}

b_long_double bionic_log1pl(b_long_double x)
{
	return log1pl(x);
}

b_long_double bionic_log2l(b_long_double x)
{
	return log2l(x);
}

b_long_double bionic_logbl(b_long_double x)
{
	return logbl(x);
}

b_long_double bionic_modfl(b_long_double x, b_long_double* integral_part)
{
	long double _integral_part = *integral_part;
	b_long_double ret = modfl(x, &_integral_part);
	*integral_part = _integral_part;
	return ret;
}

b_long_double bionic_scalbnl(b_long_double x, int exponent)
{
	return scalbnl(x, exponent);
}

b_long_double bionic_scalblnl(b_long_double x, long exponent)
{
	return scalblnl(x, exponent);
}

b_long_double bionic_cbrtl(b_long_double x)
{
	return cbrtl(x);
}

b_long_double bionic_fabsl(b_long_double x)
{
	return fabsl(x);
}

b_long_double bionic_hypotl(b_long_double x, b_long_double y)
{
	return hypotl(x, y);
}

b_long_double bionic_powl(b_long_double x, b_long_double y)
{
	return powl(x, y);
}

b_long_double bionic_sqrtl(b_long_double x)
{
	return sqrtl(x);
}

b_long_double bionic_erfl(b_long_double x)
{
	return erfl(x);
}

b_long_double bionic_erfcl(b_long_double x)
{
	return erfcl(x);
}

b_long_double bionic_lgammal(b_long_double x)
{
	return lgammal(x);
}

b_long_double bionic_tgammal(b_long_double x)
{
	return tgamma(x); // Android calculates this function with the precision of double.
}

b_long_double bionic_ceill(b_long_double x)
{
	return ceill(x);
}

b_long_double bionic_floorl(b_long_double x)
{
	return floorl(x);
}

b_long_double bionic_nearbyintl(b_long_double x)
{
	fenv_t env;
	feholdexcept(&env); // the conversion to 80 bits sets FE_INEXACT
	b_long_double ret = nearbyintl(x);
	fesetenv(&env);
	return ret;
}

b_long_double bionic_rintl(b_long_double x)
{
	return rintl(x);
}

long bionic_lrintl(b_long_double x)
{
	return lrintl(x);
}

long long bionic_llrintl(b_long_double x)
{
	return llrintl(x);
}

b_long_double bionic_roundl(b_long_double x)
{
	return roundl(x);
}

long bionic_lroundl(b_long_double x)
{
	return lroundl(x);
}

long long bionic_llroundl(b_long_double x)
{
	return llroundl(x);
}

b_long_double bionic_truncl(b_long_double x)
{
	return truncl(x);
}

b_long_double bionic_fmodl(b_long_double x, b_long_double y)
{
	return fmodl(x, y);
}

b_long_double bionic_remainderl(b_long_double x, b_long_double y)
{
	return remainderl(x, y);
}

b_long_double bionic_remquol(b_long_double x, b_long_double y, int* quotient_bits)
{
#ifdef __i386__
	return bionic_remquo(x, y, quotient_bits);
#else
	return remquol(x, y, quotient_bits);
#endif
}

b_long_double bionic_copysignl(b_long_double value, b_long_double sign)
{
	return copysignl(value, sign);
}

b_long_double bionic_nanl(const char* kind)
{
	return nanl(kind);
}

b_long_double bionic_nextafterl(b_long_double x, b_long_double y)
{
	return nextafterl(x, y);
}

double bionic_nexttoward(double x, b_long_double y)
{
	return nexttoward(x, y);
}

float bionic_nexttowardf(float x, b_long_double y)
{
	return nexttowardf(x, y);
}

b_long_double bionic_nexttowardl(b_long_double x, b_long_double y)
{
	return nexttowardl(x, y);
}

b_long_double bionic_fdiml(b_long_double x, b_long_double y)
{
	return fdiml(x, y);
}

b_long_double bionic_fmaxl(b_long_double x, b_long_double y)
{
	return fmaxl(x, y);
}

b_long_double bionic_fminl(b_long_double x, b_long_double y)
{
	return fminl(x, y);
}

b_long_double bionic_fmal(b_long_double x, b_long_double y, b_long_double z)
{
	return fmal(x, y, z);
}

b_long_double bionic_lgammal_r(b_long_double x, int* sign)
{
	return lgammal_r(x, sign);
}

b_long_double bionic_significandl(b_long_double x)
{
	/* glibc has this, bionic has it for compatibility with glibc; musl had it but removed it */
#ifdef __GLIBC__
	return significandl(x);
#else
	return scalbnl(x, -ilogbl(x));
#endif
}

void bionic_sincosl(b_long_double x, b_long_double* sin, b_long_double* cos)
{
	long double _sin = *sin;
	long double _cos = *cos;
	sincosl(x, &_sin, &_cos);
	*sin = _sin;
	*cos = _cos;
}

#ifdef __x86_64__
typedef _Complex float __attribute__((mode(TC))) b_complex_long_double;
#else
typedef _Complex double b_complex_long_double;
#endif

#if defined(__x86_64__) && defined(__GLIBC__) && __GLIBC_PREREQ(2, 26)
#define HOST_FUNCTION(name) name##f128
#else
#define HOST_FUNCTION(name) name##l
#endif

#define COMPLEX_FUNCTION(name) \
	b_complex_long_double bionic_##name##l(b_complex_long_double x) { return HOST_FUNCTION(name)(x); }
COMPLEX_FUNCTION(cacos)
COMPLEX_FUNCTION(cacosh)
COMPLEX_FUNCTION(casin)
COMPLEX_FUNCTION(casinh)
COMPLEX_FUNCTION(catan)
COMPLEX_FUNCTION(catanh)
COMPLEX_FUNCTION(ccos)
COMPLEX_FUNCTION(ccosh)
COMPLEX_FUNCTION(cexp)
COMPLEX_FUNCTION(clog)
COMPLEX_FUNCTION(conj)
COMPLEX_FUNCTION(cproj)
COMPLEX_FUNCTION(csin)
COMPLEX_FUNCTION(csinh)
COMPLEX_FUNCTION(csqrt)
COMPLEX_FUNCTION(ctan)
COMPLEX_FUNCTION(ctanh)

#define REAL_FUNCTION(name) \
	b_long_double bionic_##name##l(b_complex_long_double x) { return HOST_FUNCTION(name)(x); }
REAL_FUNCTION(cabs)
REAL_FUNCTION(carg)

b_long_double bionic_creall(b_complex_long_double x)
{
	return __real__ x;
}

b_long_double bionic_cimagl(b_complex_long_double x)
{
	return __imag__ x;
}

b_complex_long_double bionic_cpowl(b_complex_long_double x, b_complex_long_double y)
{
	long double magnitude = cabsl(x);
	if (magnitude == 0)
		return 0;
	long double exponent = __real__ y, imaginary = __imag__ y, angle = cargl(x);
	long double radius = powl(magnitude, exponent);
	long double theta = exponent * angle;
	if (imaginary != 0) {
		radius *= expl(-imaginary * angle);
		theta += imaginary * logl(magnitude);
	}
	return CMPLXL(radius * cosl(theta), radius * sinl(theta));
}

#endif
