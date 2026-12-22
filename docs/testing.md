# Testing

This page adds to [tests/README.md](../tests/README.md). It describes the tests without Meson, the other native modules of the CTS and the tests on a Samsung TV. [investigation.md](investigation.md#results-on-the-tv) has the results on the TV.

## Tests without Meson

Some tests need a file that the first process of Android writes, the program `run-as` of Android, or the user number 0. `meson test` supplies them. To do the same without Meson, enter this command in the build directory and add these variables to the command of [tests/README.md](../tests/README.md#running-tests-locally):

`../tests/property_info.py property_info`

- `PROPERTY_INFO_DIR=property_info` gives the file to the property tests.
- `RUN_AS=$PWD/tests/run-as` gives the program to the `exec_argv0_null` tests.
- `CTS_USER=0` runs the tests with the user number 0.

## Other native modules of the CTS

The other native modules are programs, not libraries. The runner starts them with this form. The number is the count of the
environment variables that follow it:

`tests/test_runner --android-program <module> 0 <module> [gtest options]`

In this form, the runner starts the property service only if `CTS_PROPERTIES` exists. The variable contains the first
properties in the form `name=value;name=value`, and it can be empty. Each program that a test starts gets its own copy of them.

## Tests on a Samsung TV

`tests/tv` is an application package for Tizen. It contains the CTS, `pthread_wait`, `libc_abi` and `linker`.
The TV needs the same access that `tizenforge` needs. `run.py` also connects to the TV as `root` over SSH, for example through TizenForge SSH. Enter these commands in the root of the repository:

```sh
export TV_HOST=<address of the TV>
tests/tv/run.py                                          # all suites
tests/tv/run.py linker "cts:time --gtest_filter=time.*"  # selected suites with a label and options
tests/tv/run.py --no-window libc_abi                     # no window on the screen
tests/tv/run.py --root                                   # all suites as root
tests/tv/run.py --report                                 # the summary of the last run, without the TV
```

`run.py` builds the package with Nix and installs it if it changed. Then it starts the suites and copies the output
into `tv-results`. It prints the number of results and the messages of the failed tests. The exit status is 0 if all
suites pass.

The suite `program` runs another native program of Android, for example a module of the CTS. Copy the program to the TV and
its libraries to the directory `lib` beside it. Then give the path: `tests/tv/run.py "program:aslr /path/on/the/TV/CtsAslrMallocTestCases"`.

The suite `proof_qemu` runs `proofs/qemu.c`. It shows that the TV behaves as a kernel in each check that QEMU fails.
The suite `proof_uep` runs `proofs/uep.c` and is for root only. It shows that UEP refuses unsigned code and unsigned scripts.

The suites `bench_pthread`, `bench_math` and `bench_dlopen` are benchmarks. `bench_dlopen` needs the number of loads and the paths of
Android libraries on the TV. Alternate the old and the new package, because the load of the TV changes the results:

```sh
tests/tv/run.py --no-window bench_pthread "bench_dlopen 20 /path/on/the/TV/libexample.so"
```

The window also works without a computer. Start "Bionic tests" on the TV and use these keys:

- Up and Down select a suite.
- Left and Right show the other pages of failed tests.
- Enter starts the suites again.
- Back closes the window.

`tests/tv/suites` contains the suites of a run without arguments. Without a filter, the CTS runs all tests. The condition
`tizen` in `cts_skips.txt` marks a skip that is valid only on the TV.

The option `--root` starts a second runner that requests the `root` context of `loader`. The normal context is the one
of Android applications, so a correction must pass there. Root is for the tests that need a capability.

The TV does not start unsigned programs. For this reason, each suite is a library in the signed process of the
application. The ELF loader of `loader` runs the programs of the package for `exec` and `posix_spawn` only. A shell,
`system` and `popen` cannot start them. Samsung's kernel holds a crashed process for 21 seconds, until a program
writes the type of the core file to `/proc/coredump_control`. Only root can write it, and one line is valid for one crash.
`run.py` therefore writes the type 0, which makes no core file, through SSH during the run. It also raises the limit of open
files of the application to 32768, which is the limit on Android.
