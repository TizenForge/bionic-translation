/* Usage: bench_dlopen <runs> <library>... ; each run loads the library in a new process. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "../linker/dlfcn.h"

static unsigned long log_lines;

/* Android liblog formats each line before it applies a filter, so this sink has the same cost. */
int __android_log_vprint(int prio, const char *tag, const char *fmt, va_list ap)
{
	char buf[1024];
	log_lines++;
	int ret = vsnprintf(buf, sizeof(buf), fmt, ap);
	if (prio >= 6 && getenv("BENCH_VERBOSE"))
		fprintf(stderr, "%s: %s\n", tag, buf);
	return ret;
}

static double now_ms(clockid_t clock)
{
	struct timespec ts;
	clock_gettime(clock, &ts);
	return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static long private_kb(void)
{
	long size, resident, shared;
	FILE *f = fopen("/proc/self/statm", "r");
	if (!f || fscanf(f, "%ld %ld %ld", &size, &resident, &shared) != 3)
		resident = shared = 0;
	if (f)
		fclose(f);
	return (resident - shared) * (sysconf(_SC_PAGESIZE) / 1024);
}

struct sample {
	double cpu_ms;
	double wall_ms;
	long private_kb;
	unsigned long log_lines;
};

static int measure(const char *path, struct sample *sample)
{
	int fds[2];
	if (pipe(fds))
		return -1;
	pid_t pid = fork();
	if (pid == 0) {
		long before = private_kb();
		double wall = now_ms(CLOCK_MONOTONIC);
		double cpu = now_ms(CLOCK_PROCESS_CPUTIME_ID);
		void *handle = bionic_dlopen(path, 0);
		struct sample s = {
			.cpu_ms = now_ms(CLOCK_PROCESS_CPUTIME_ID) - cpu,
			.wall_ms = now_ms(CLOCK_MONOTONIC) - wall,
			.private_kb = private_kb() - before,
			.log_lines = log_lines,
		};
		if (!handle) {
			fprintf(stderr, "%s: %s\n", path, bionic_dlerror());
			_exit(1);
		}
		_exit(write(fds[1], &s, sizeof(s)) != sizeof(s));
	}
	close(fds[1]);
	ssize_t len = read(fds[0], sample, sizeof(*sample));
	close(fds[0]);
	int status = -1;
	waitpid(pid, &status, 0);
	return len == sizeof(*sample) && status == 0 ? 0 : -1;
}

int main(int argc, char **argv)
{
	if (argc < 3) {
		fprintf(stderr, "usage: %s <runs> <library>...\n", argv[0]);
		return 2;
	}
	/* Platform libraries are not present here, so a missing function gets a stub. */
	setenv("LINKER_DIE_AT_RUNTIME", "1", 0);

	int runs = atoi(argv[1]);
	int failed = 0;
	printf("%-40s %10s %10s %10s %10s\n", "library", "cpu ms", "wall ms", "private kB", "log lines");
	for (int i = 2; i < argc; i++) {
		struct sample best = { .cpu_ms = 1e9, .wall_ms = 1e9 }, s;
		int ok = 1;
		for (int run = 0; ok && run < runs; run++) {
			ok = measure(argv[i], &s) == 0;
			if (ok && s.cpu_ms < best.cpu_ms) {
				double wall = best.wall_ms;
				best = s;
				if (wall < best.wall_ms)
					best.wall_ms = wall;
			} else if (ok && s.wall_ms < best.wall_ms) {
				best.wall_ms = s.wall_ms;
			}
		}
		const char *name = strrchr(argv[i], '/');
		name = name ? name + 1 : argv[i];
		if (ok)
			printf("%-40s %10.2f %10.2f %10ld %10lu\n", name, best.cpu_ms, best.wall_ms, best.private_kb, best.log_lines);
		else
			printf("%-40s failed\n", name);
		failed |= !ok;
	}
	return failed;
}
