/*
 * The limits of UEP on a Samsung TV. This program uses only the host C library and no file of the shim. Root gets a refusal
 * for code from an unsigned file and for an unsigned script, and "ok" means that UEP refuses.
 */
#include <elf.h>
#include <fcntl.h>
#include <link.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static char path[4096];

static bool write_file(const void *content, size_t size)
{
	int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0755);
	bool written = fd >= 0 && write(fd, content, size) == (ssize_t)size;
	close(fd);
	return written;
}

static bool refuses_code(void)
{
	static const union {
		ElfW(Ehdr) header;
		char page[4096];
	} library = { .header = { .e_ident = ELFMAG, .e_type = ET_DYN } };
	if (!write_file(&library, sizeof(library)))
		return false;
	int fd = open(path, O_RDONLY);
	void *data = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, fd, 0);
	void *code = mmap(NULL, 4096, PROT_READ | PROT_EXEC, MAP_PRIVATE, fd, 0);
	close(fd);
	return data != MAP_FAILED && code == MAP_FAILED;
}

static bool refuses_script(void)
{
	static const char script[] = "#!/bin/sh\necho script\n";
	char line[64] = "", command[4200];
	if (!write_file(script, strlen(script)))
		return false;
	snprintf(command, sizeof(command), "%s 2>/dev/null", path);
	FILE *output = popen(command, "r");
	if (!output)
		return false;
	bool ran = fgets(line, sizeof(line), output) && !strcmp(line, "script\n");
	return pclose(output) && !ran;
}

int main(void)
{
	snprintf(path, sizeof(path), "%s/uep-%d", getenv("TMPDIR") ?: "/tmp", getpid());
	bool code = refuses_code(), script = refuses_script();
	unlink(path);
	printf("%-4s refuses_code: dlext.ns_anonymous\n", code ? "ok" : "FAIL");
	printf("%-4s refuses_script: unistd.execvpe_ENOEXEC, unistd_nofortify.execvpe_ENOEXEC\n", script ? "ok" : "FAIL");
	return !code || !script;
}
