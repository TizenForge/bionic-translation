#!/bin/sh

case "$(uname -m)" in
	aarch64) ARCH="arm64" ;;
	armv*) ARCH="arm" ;;
	i386) ARCH="x86" ;;
	i686) ARCH="x86" ;;
	x86) ARCH="x86" ;;
	i86pc) ARCH="x86_64" ;;
	x86_64) ARCH="x86_64" ;;
	*) echo "error: can't deternmine arch from uname -m" && 0 ;;
esac

if [ $# -lt 2 ]; then
	echo "usage: _run_in_bwrap.sh <path-to-test_runner> <path-to-CtsBionicTestCases> [<gtest-options>]"
	exit
fi

# note: CI doesn't like overlays, which is workable since we don't really need them there,
# but they are really nice outside CI to avoid clutter (also clutter in /etc without sudo
# results in permission denied)

# define BUILDDIR_PATH if there are non-system dependencies
if ! [ -z ${BUILDDIR_PATH} ]; then
	BUILDDIR_PATH=$(realpath ${BUILDDIR_PATH})
	# note: ../ is not ideal, maybe we need to pass source dir path too
	if [ -z ${CI_PROJECT_DIR} ]; then
		BIND_BUILDDIR_PATH="--overlay-src ${BUILDDIR_PATH} --tmp-overlay ${BUILDDIR_PATH} --bind ${BUILDDIR_PATH}/../cfg.d /etc/bionic_translation/cfg.d"
	else
		# When running in CI, overlays are broken for some reason.
		BIND_BUILDDIR_PATH="--bind ${BUILDDIR_PATH} ${BUILDDIR_PATH} --bind ${BUILDDIR_PATH}/../cfg.d /etc/bionic_translation/cfg.d"
	fi
fi

TEST_RUNNER_PATH=$(realpath $1)
shift
TEST_CASES_PATH=$(realpath $1)
shift

# by binding the CtsBionicTestCases executable next to our runner, we sidestep issues with
# dirname(readlink(/proc/self/exe)) returning TEST_RUNNER_DIR no matter where CtsBionicTestCases
# is located
TEST_RUNNER_DIR=$(dirname ${TEST_RUNNER_PATH})

# for 64bit architectures, check if the runner is ELFCLASS32 (5th byte is 0x01)
# and if so, assume 32bit multilib is being used
LIB=lib64
test $(od -An -t x1 -j 4 -N 1 ${TEST_RUNNER_PATH}) -eq 1 && LIB=lib
case ${ARCH}${LIB} in
	x86_64lib) ARCH="x86" ;;
	arm64lib) ARCH="arm" ;;
esac

# the suite of Android 12 has this fixed path, and some tests create files there
TEST_LIBS_TARGET=/data/local/tmp/lib/bionic-loader-test-libs
TEST_LIBS="${TEST_CASES_PATH}/${ARCH}/bionic-loader-test-libs"
if [ -z ${CI_PROJECT_DIR} ]; then
	BIND_ETC="--overlay-src /etc --tmp-overlay /etc"
	BIND_DATA_LOCAL_TMP="--tmpfs /data/local/tmp"
	# the tests examine their own process, so /proc must belong to the new process namespace
	BIND_PROC="--proc /proc"
	BIND_TEST_LIBS="--overlay-src ${TEST_LIBS} --tmp-overlay ${TEST_LIBS_TARGET}"
else
	BIND_PROC="--bind /proc /proc"
	BIND_TEST_LIBS="--bind ${TEST_LIBS} ${TEST_LIBS_TARGET}"
	# When running in CI, overlays are broken for some reason.
	BIND_ETC="--bind /etc /etc"
	# CI (as of writing this) has an old kernel that doesn't support user xattrs on tmpfs, which makes xattr tests fail
	BIND_DATA_LOCAL_TMP="--bind /tmp /data/local/tmp"
fi

# the property service of the test runner needs its own /dev/socket, and the tests need the output of property_info.py
BIND_DEV="--dev /dev --dir /dev/socket"
if ! [ -z ${PROPERTY_INFO_DIR} ]; then
	BIND_DEV="${BIND_DEV} --ro-bind $(realpath ${PROPERTY_INFO_DIR}) /dev/__properties__"
fi

# an old application can open two libraries of the ICU package, and the tests only load them
NATIVEHELPER=${TEST_RUNNER_DIR}/libnativehelper.so

# allow using an env to run in gdb
if ! [ -z ${GDB} ]; then
	GDB_PREFIX="gdb --args "
fi

# cts_skips.txt explains why each of its tests cannot pass; an empty CTS_SKIPS runs them too
export CTS_SKIPS=${CTS_SKIPS-$(dirname $(realpath $0))/cts_skips.txt}

LIBRARY_PATHS="${TEST_RUNNER_DIR}/":"${TEST_LIBS_TARGET}"

LD_LIBRARY_PATH=${BUILDDIR_PATH}${BUILDDIR_PATH:+":"}${LIBRARY_PATHS} BIONIC_LD_LIBRARY_PATH=${LIBRARY_PATHS} LINKER_DIE_AT_RUNTIME=backtrace \
 bwrap --bind /bin /bin \
       ${BIND_DEV} \
       ${BIND_ETC} \
       --bind /home /home \
       --bind /lib /lib \
       --bind-try /lib64 /lib64 \
       --bind-try /nix /nix \
       ${BIND_PROC} \
       --bind /run /run \
       --bind /sys /sys \
       --symlink /bin /system/bin \
       --symlink ${BUILDDIR_PATH:-/usr/${LIB}}/libc_bio.so.0 /system/${LIB}/libc.so \
       --ro-bind-try "${TEST_CASES_PATH}/${ARCH}/system-lib" /system/lib/arm \
       --ro-bind-data 9 /etc/hosts \
       --bind /tmp /tmp \
       --bind /usr /usr \
       --bind /var /var \
       ${BIND_BUILDDIR_PATH} \
       --bind "${TEST_CASES_PATH}/${ARCH}/CtsBionicTestCases" "${TEST_RUNNER_DIR}/CtsBionicTestCases" \
       --bind "${TEST_RUNNER_PATH}" "${TEST_RUNNER_PATH}" \
       ${BIND_DATA_LOCAL_TMP} \
       ${BIND_TEST_LIBS} \
       --ro-bind ${NATIVEHELPER} /apex/com.android.i18n/${LIB}/libicuuc.so \
       --ro-bind ${NATIVEHELPER} /apex/com.android.i18n/${LIB}/libicui18n.so \
       --unshare-pid --unshare-user --uid 0 --gid 0 --cap-add ALL \
        $(realpath $(dirname $0))/_enter_sandbox.sh ${CTS_USER:-$(id -u)} ${CTS_USER:-$(id -g)} \
        ${GDB_PREFIX}"${TEST_RUNNER_PATH}" "${TEST_RUNNER_DIR}/CtsBionicTestCases" $@ 9<<EOF
127.0.0.1 localhost
::1 ip6-localhost
EOF
