#!/bin/sh
# _enter_sandbox.sh <user> <group> <command>: complete the sandbox as its root user, then run the command as the given user

# the kernel gives a terminal the name of this file, and Android has a device instead of a symbolic link
rm /dev/ptmx
: >/dev/ptmx
mount --bind /dev/pts/ptmx /dev/ptmx

# the mutexes of 32-bit Android have 16 bits for a process number; kernels before 6.14 have only one limit for the system
echo 32768 2>/dev/null >/proc/sys/kernel/pid_max || :

# the suite starts this program of Android
if [ -n "${RUN_AS}" ]; then
	rm /system/bin
	mkdir /system/bin
	ln -s /bin/* /system/bin/
	ln -sf "${RUN_AS}" /system/bin/run-as
fi

user=$1 group=$2
shift 2
exec unshare --user --map-user="${user}" --map-group="${group}" -- "$@"
