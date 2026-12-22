#include <fcntl.h>
#include <glob.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "suites.h"

#define MAX_OPTIONS 64

struct host {
	unsigned abi;
	int argc;
	char **argv;
	const char *data_dir, *app_dir, *package;
};

static void path_of(char *path, size_t size, const char *dir, const char *name, const char *suffix)
{
	snprintf(path, size, "%s/%s%s", dir, name, suffix);
}

static void remove_results(const char *data_dir)
{
	char pattern[512];
	glob_t files;
	path_of(pattern, sizeof(pattern), data_dir, "*", ".txt");
	if (glob(pattern, 0, NULL, &files))
		return;
	for (size_t i = 0; i < files.gl_pathc; i++)
		unlink(files.gl_pathv[i]);
	globfree(&files);
}

/* The runner without root must be able to use the files of the runner with root. */
static void give_to_owner(const struct host *host, int fd)
{
	struct stat info;
	if (!getuid() && !stat(host->data_dir, &info) && fchown(fd, info.st_uid, info.st_gid))
		perror("runner: fchown");
}

/* The last line of a result has the status and the time. The window and run.py wait for it. */
static bool run_line(const struct host *host, char *line)
{
	char path[512], *options[MAX_OPTIONS], *save;
	int count = 0, status = 0;
	struct timespec start, end;
	char *name = strtok_r(line, " \n", &save);
	if (!name || *name == '#')
		return true;
	while (count < MAX_OPTIONS && (options[count] = strtok_r(NULL, " \n", &save)))
		count++;

	path_of(path, sizeof(path), host->data_dir, name, ".txt");
	int output = open(path, O_CREAT | O_TRUNC | O_WRONLY | O_APPEND | O_CLOEXEC, 0644);
	if (output < 0)
		return false;
	give_to_owner(host, output);
	dprintf(output, "user=%d\n", getuid());
	name[strcspn(name, ":")] = 0;
	clock_gettime(CLOCK_MONOTONIC, &start);
	pid_t pid = suites_start(host->app_dir, host->data_dir, name, options, count, output);
	if (pid < 0 || waitpid(pid, &status, 0) != pid)
		status = -1;
	if (pid > 0)
		kill(-pid, SIGKILL);
	clock_gettime(CLOCK_MONOTONIC, &end);
	bool killed = status != -1 && WIFSIGNALED(status);
	dprintf(output, "\nresult=%s %d seconds=%.1f\n", killed ? "signal" : "exit",
	        killed ? WTERMSIG(status) : status == -1 ? 127 : WEXITSTATUS(status),
	        end.tv_sec - start.tv_sec + (end.tv_nsec - start.tv_nsec) / 1e9);
	close(output);
	return status == 0;
}

/* Runs the lines of the file suites in the data folder: <suite>[:<label>] [option]... */
int tizenforge_app_main(const struct host *host)
{
	char path[512], *text = NULL;
	size_t size = 0;
	bool passed = true;

	/* The window sees from the lock that the runner lives. */
	path_of(path, sizeof(path), host->data_dir, "runner", ".lock");
	int lock = open(path, O_CREAT | O_RDWR | O_CLOEXEC, 0644);
	if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB))
		return 3;
	give_to_owner(host, lock);
	remove_results(host->data_dir);
	path_of(path, sizeof(path), host->data_dir, "suites", "");
	FILE *file = fopen(path, "re");
	if (!file)
		return 2;
	/* Close the file before the first fork, because exit in a child moves the file offset that both share. */
	ssize_t length = getdelim(&text, &size, 0, file);
	fclose(file);
	for (char *save, *line = length > 0 ? strtok_r(text, "\n", &save) : NULL; line; line = strtok_r(NULL, "\n", &save))
		passed &= run_line(host, line);
	free(text);
	return !passed;
}
