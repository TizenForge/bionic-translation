// Costs of the mathematics functions from Android, compared with the functions of the host.
#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

enum { VALUES = 4096, ROUNDS = 20 };

static double values[VALUES], large[VALUES];
static float small_values[VALUES];
static volatile double sink;

static double now_ns(void)
{
	struct timespec t;
	clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
	return t.tv_sec * 1e9 + t.tv_nsec;
}

#define MEASURE(call) ({ \
	double best = 1e300; \
	for (int r = 0; r < ROUNDS; r++) { \
		double sum = 0, start = now_ns(); \
		for (int i = 0; i < VALUES; i++) \
			sum += (call); \
		double ns = (now_ns() - start) / VALUES; \
		sink = sum; \
		if (ns < best) \
			best = ns; \
	} \
	best; \
})

static void *find(const char *name)
{
	void *function = dlsym(RTLD_DEFAULT, name);
	if (!function) {
		fprintf(stderr, "%s is missing\n", name);
		exit(1);
	}
	return function;
}

static void report(const char *name, double host, double android)
{
	printf("%-12s host %8.1f ns   android %8.1f ns\n", name, host, android);
}

#define RUN(label, name, result, argument, ...) do { \
	result (*function)argument = find(name); \
	result (*android)argument = find("bionic_" name); \
	double host_ns = MEASURE(function(__VA_ARGS__)); \
	report(label, host_ns, MEASURE(android(__VA_ARGS__))); \
} while (0)

int main(void)
{
	srand48(1);
	for (int i = 0; i < VALUES; i++) {
		values[i] = drand48() * 20;
		large[i] = drand48() * 1e9;
		small_values[i] = values[i];
	}
	RUN("sin", "sin", double, (double), values[i]);
	RUN("sin large", "sin", double, (double), large[i]);
	RUN("cos", "cos", double, (double), values[i]);
	RUN("cos large", "cos", double, (double), large[i]);
	RUN("tan", "tan", double, (double), values[i]);
	RUN("cbrt", "cbrt", double, (double), values[i]);
	RUN("log10", "log10", double, (double), values[i]);
	RUN("log10f", "log10f", float, (float), small_values[i]);
	RUN("log2", "log2", double, (double), values[i]);
	RUN("log2f", "log2f", float, (float), small_values[i]);
	RUN("powf", "powf", float, (float, float), small_values[i], small_values[VALUES - 1 - i]);
	RUN("fdim", "fdim", double, (double, double), values[i], values[VALUES - 1 - i]);
	return 0;
}
