#pragma once

#include <complex.h>
#include <float.h>
#include <math.h>
#include <stdint.h>
#include <sys/cdefs.h>
#include <sys/types.h>

#define cbrt bionic_cbrt
#define cos bionic_cos
#define cpow bionic_cpow
#define log10 bionic_log10
#define log10f bionic_log10f
#define log2f bionic_log2f
#define sin bionic_sin
#if defined(__arm__) && defined(__GLIBC__)
// libc/libc-math.c selects these functions or the same routines in glibc.
#define log2 android_log2
#define powf android_powf
#else
#define log2 bionic_log2
#define powf bionic_powf
#endif
#define sincos bionic_sincos
#define tan bionic_tan

#define EXPORT __attribute__((visibility("default")))
EXPORT double bionic_cbrt(double x);
EXPORT double bionic_cos(double x);
EXPORT double _Complex bionic_cpow(double _Complex x, double _Complex y);
EXPORT double bionic_log10(double x);
EXPORT float bionic_log10f(float x);
EXPORT float bionic_log2f(float x);
EXPORT double bionic_sin(double x);
#if !defined(__arm__) || !defined(__GLIBC__)
EXPORT double bionic_log2(double x);
EXPORT float bionic_powf(float x, float y);
#endif
EXPORT void bionic_sincos(double x, double *sine, double *cosine);
EXPORT double bionic_tan(double x);

#undef __FBSDID
#define __FBSDID(id) struct __hack
#undef __CONCAT
#define __CONCAT1(x, y) x ## y
#define __CONCAT(x, y) __CONCAT1(x, y)
#define __double_t double_t
#define __float_t float_t

#if LDBL_MANT_DIG == DBL_MANT_DIG
#define cbrtl bionic_cbrtl
#define cosl bionic_cosl
#define log10l bionic_log10l
#define sincosl bionic_sincosl
#define sinl bionic_sinl
#define tanl bionic_tanl
#define ALIAS(function, alias_name) extern __typeof(function) alias_name __attribute__((alias(#function), visibility("default")))
#define __weak_reference(function, alias_name) ALIAS(function, alias_name)
#endif
