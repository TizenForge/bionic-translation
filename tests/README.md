# Tests

## general explanation

Instead of writing our own tests, we run the bionic testsuite. We don't necessarily need to pass
every single test, but for everything that we do intend to implement there should be corresponding
tests that can be used to verify we did so correctly.

### regression testing

With glibc on x86_64 and arm, `meson test` runs the complete suite. Each test must pass, or `cts_skips.txt` must name it.

`cts_skips.txt` contains the tests that cannot pass, the conditions for each skip and the reason. The test runner reports
these tests as SKIPPED and prints the reason. A skipped test is not a passed test. Add a test only if neither the shim nor
the test environment can be corrected, or if the correction costs more than it gives. Give the proof in the reason.

To run the skipped tests too, set `CTS_SKIPS` to an empty value.

The other platforms run only the tests of the lists in `expected_to_pass`. The lists are split between glibc and musl,
and between x86_64, x86, aarch64 and arm. These lists contain older results.

### false negatives

There are definitely false negatives, caused by the test technically not only testing for what it
claims to test for, but also for whatever functions it just happens to use to carry out it's
testing. For example, many tests fail on musl due to missing fortified functions, even though
not all of those tests are actually supposed to be testing for their presence.

### false positives

It's possible that some of the tests we currently have listed as expected_to_pass shouldn't be.
After root causing a failure, you may come to the conclusion that the test should have simply
not been listed as passing, in which case we should remove it from the list.

### flaky tests

Some tests may not deterministically pass or fail. Keep this in mind in case you happen to discover
such.

### bugs of Android 12

The target is Android 12 (API level 31). Do not use the suite of another version, because its tests demand other results.

Android 12 also has bugs, and its suite demands some of them. `cts_skips.txt` names these tests with the reason. The shim
has the correct behaviour there.

## running tests locally

First, download the suite of Android 12, which is the version that the shim reports:

`tests/fetch_cts.py tests/CtsBionicTestCases`

For ARM, the script also gets seven libraries from a system image of Android 12, which needs a download of 319 MB. One test
examines the ELF tables of these files. Its result shows that the files are correct and shows nothing about the shim.

Then, from your builddir:

`LINKER_IGNORE_UNKNOWN_RELOCS= BUILDDIR_PATH=$PWD time ../tests/_run_in_bwrap.sh tests/test_runner ../tests/CtsBionicTestCases/ [gtest options, e.g --help]`

Add `GDB=1` to the envs if you wish to run under gdb. (note: make sure to only specify a single test
in the filter when running under gdb)

Some tests need a file that the first process of Android writes, the program `run-as` of Android, or the user number 0. `meson test` supplies them. [docs/testing.md](../docs/testing.md#tests-without-meson) tells how to supply them without Meson.

## running tests on a Samsung TV

`tests/tv` is an application package for Tizen. It contains the CTS, `pthread_wait`, `libc_abi` and `linker`.
The TV needs the same access that `tizenforge` needs. `run.py` also connects to the TV as `root` over SSH. Enter these commands in the root of the repository:

```sh
export TV_HOST=<address of the TV>
tests/tv/run.py                                          # all suites
tests/tv/run.py linker "cts:time --gtest_filter=time.*"  # selected suites with a label and options
tests/tv/run.py --report                                 # the summary of the last run, without the TV
```

[docs/testing.md](../docs/testing.md) describes the other native modules of the CTS, all options and suites of `run.py`, and the limits of the TV.
The results on the TV are in [docs/investigation.md](../docs/investigation.md#results-on-the-tv).

### what to do when you're trying to make an app work in ATL

- first, just run `meson test` to in case your environment exposes some tests as false positives
(there is e.g a test which checks that the size limit for core dump size is non-zero, which is not
really testing for anything we care about and is not guaranteed to be so on every system)

- If you have a vague idea of what may be causing issues for you, try to grep `--gtest_list_tests`
for related tests, and then use `--gtest_filter` to run said tests. If any fails, check that it's
not a false negative (if a function is missing, may need to fix that and goto 10), and if not, check
for known differences between that function's behavior in glibc/musl and bionic. If we already have
a wrapper, it may be implemented incorrectly (either in general or it just fails to account for some
difference between glibc/musl or 64/32 bit or x86/aarch64).

- If you have successfully fixed something and now tests pass which didn't pass before, remove them
from `cts_skips.txt` and add them to `expected_to_pass/common.txt`. Run `meson test` to check for regressions. If you can't trivially
check in other environments, just make the MR and let the CI do that for you.
