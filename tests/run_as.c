/* The tests of the CTS start /system/bin/run-as of Android without arguments. */
#include <stdio.h>

const char *bionic_getprogname(void);

int main(int argc, char **argv)
{
	fprintf(stderr, "%s: usage: run-as <package-name> [--user <uid>] <command> [<args>]\n", bionic_getprogname());
	return 1;
}
