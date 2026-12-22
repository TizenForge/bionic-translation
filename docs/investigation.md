# Investigation log

This log records the audit of the shim for ATL on Samsung Tizen TVs, from commit `212f32a`. The commit IDs of this repository belong to the private history before version 0.1.0. The target is the S90C: ARMv7, 32-bit, soft-float calls, glibc 2.30 at run time and glibc 2.24 as the build baseline. SmartTube (Cronet, V8, Glide, Conscrypt) is the reference workload.

Only the section "Results on the TV" comes from the TV. The other results come from QEMU user mode and a desktop computer, with two C libraries:

- The Nix toolchain has the symbol versions of glibc 2.24, but the code of glibc 2.44. The two benchmark tables use it.
- Debian 9 for armel has the real glibc 2.24. The test suite results and the three test programs use it. The build before the audit crashes there when it loads `libconscrypt_jni.so`, so no benchmark uses it.

## Corrected faults

The linker and the `dl*` functions:

- The linker read a fixed first page and trusted the ELF headers. It now reads the exact headers and refuses damaged files.
- A library that failed to load or link stayed in the library list with its memory. The linker now releases it and its dependencies.
- The walk of the library list and the list for gdb had no lock against a concurrent load.
- The linker could not resolve a thread-local symbol of another library.
- All segments were writable and executable. Each segment now has the protection from its program header.
- A loadable segment with a size of zero used an uninitialized pointer, and the load failed on ARM.
- The linker gave a library past number 128 to the host loader. The limit is now 512.
- Two libraries that need each other did not load.
- Constructors received no arguments. Bionic passes `argc`, `argv` and `envp`.
- The linker looked up symbols in all loaded libraries in load order. It ignored symbol versions, `DT_RUNPATH`, `ifunc` symbols and `RTLD_LOCAL`. It now follows Android 12: the libraries of one `dlopen` call are a group with one scope and one reference count. `android_dlopen_ext` accepts a file descriptor, a file offset, a reserved address and the force-load flag.
- `dlsym`, `dlerror` and `dlopen` differed from Bionic for missing symbols, weak symbols and repeated loads.
- `dlopen` could not distinguish `RTLD_GLOBAL` of a 32-bit guest from the host `RTLD_NOW`, because both are 2. It now uses the address of the caller.
- `dlsym` did not find the `bionic_` wrappers of a host library that is open with `RTLD_LOCAL`. Commit `9720175` of this audit caused this, and `febd601` corrects it.
- `dlclose` released libraries that have `DF_1_NODELETE` or `RTLD_NODELETE`.
- `dlclose` removed a library that still had C++ `thread_local` destructors to run, and the thread exit caused `SIGSEGV`. The library and its dependents now stay loaded until the destructors end, as on Android.
- The AArch64 relocation `ABS64` added to the old value, but RELA replaces it. The 32-bit and 16-bit relocations refused small values and wrote 8 bytes. The test covers only `ABS64`, because the toolchain linker does not produce the others in a shared library.
- The functions of `librt` and `libutil`, for example `timer_create`, `aio_read`, `mq_open`, `shm_open` and `openpty`, did not resolve before glibc 2.34.
- `__b64_ntop` and `__b64_pton` resolved only if another library had loaded `libresolv`.

Signals:

- The signal wrappers lost signals above 32 in the 32-bit `sigset_t`.
- `sigaction` and `signal` of an application replaced the `SIGSEGV` handler of ART. A crash reporter then received the faults that ART turns into `NullPointerException`. The wrappers now use `libsigchain` of ART, as Android does. This corrects upstream issue 8. A test with the `libsigchain` of the ART package confirms it on x86-64 and ARM.
- `sigprocmask` let an application block the signals that ART needs.
- `tgkill` sent signal 33 unchanged, but `sigaction` installs the handler of `libbacktrace` for `SIGRTMIN`. glibc uses signal 33 for `setuid`.
- A new signal mask opened signal 32, also if a host library had blocked it.
- `sigpause` took a mask instead of a signal.

Threads and synchronization:

- A mutex, a condition or a semaphore at an address that is a multiple of 4 but not of 8 caused `SIGBUS` on AArch64. Bionic aligns these objects to 4 bytes. The machine code for ARM did not change.
- 32-bit Bionic returns `EINVAL` for a NULL mutex. The shim stopped the process or gave the host result.
- `pthread_create` with `PTHREAD_EXPLICIT_SCHED` returned `EINVAL` when a `SCHED_FIFO` thread created a `SCHED_OTHER` thread, because glibc takes the priority of the creator if only the policy is set. The shim now stores the scheduler attributes as Bionic does. On 32-bit, it creates the thread even if the kernel refuses them.
- `pthread_create` rounded the stack size down, and it returned `EINVAL` instead of `EAGAIN` for a size that is too large. `sem_init` accepted values above `SEM_VALUE_MAX` of Bionic.
- glibc 2.24 of Tizen 5.5 takes the guard from the stack, and it refused a guard larger than the stack.
- `pthread_barrier_destroy` of glibc waits forever while a thread waits at the barrier, but Android returns `EBUSY`. The shim now has the Android 12 barrier.
- glibc reads the memory of a joined thread if an application uses the thread again. The shim now stops the program as Android does, or returns an error below API 26. It keeps the last 128 joined threads.
- `pthread_detach` accepted a thread that another thread joins. A second `pthread_join` of the same thread waited forever with glibc 2.30 and later. Both now return `EINVAL`. `pthread_kill` with glibc 2.34 and later accepted a thread that has ended. The attributes of the main thread did not show the complete stack limit.
- An application that used a static pthread key before its creation read and changed key 0, which belongs to a host library. Valid guest keys now have bit 31 set, as in Bionic. This adds no measurable time to `pthread_getspecific` on x86-64 and 10 to 12 ns on QEMU ARM.
- `timer_create` and `mq_notify` gave the guest thread attributes to glibc, which has another type.
- `clone` refused a null stack. `sem_wait` returned `EINTR` to applications with a target SDK of 23 or lower.

Structures, flags and constants of the host:

- `getaddrinfo` and `getnameinfo` passed Bionic flags and returned host error codes. `AI_ADDRCONFIG` failed with `EAI_NONAME`.
- `statfs`, `statvfs`, `getpwuid_r`, `regcomp` and `tcgetattr` used host layouts for Bionic structures. Some of them wrote past the end of the structure of the caller.
- `openpty` and `forkpty` read the terminal attributes as the larger host type.
- `prlimit` wrote 64-bit limits into the 32-bit structure of the guest.
- `strerror_r` returned a pointer instead of an error number. Eleven libraries of the reference applications import it.
- `pathconf`, `basename`, `dirname`, `nl_langinfo` and `setlocale` used host constants or host behaviour.
- The multibyte functions used the host `mbstate_t`, which is larger than the Bionic type.
- The `fenv` functions used host constants, but the rounding modes and the exception bits differ between Bionic and glibc. `FE_DFL_ENV` pointed to an arbitrary address before glibc 2.28, so `fesetenv` set a random rounding mode.
- `fnmatch`, `glob`, `nftw`, `hsearch_r` and `posix_spawn` used host flags or host structures.
- `glob` gave the directory callbacks of the guest to glibc on ARM, where the entries of the two libraries have different layouts. Entries without an inode number were absent before glibc 2.27.
- `funopen` of `libbsd` passes a 64-bit offset to the seek function, but a 32-bit application expects 32 bits. The function then read `whence` from the wrong place.
- `mallinfo` returned ten `int` values to 64-bit guests, but Bionic uses ten `size_t` values. It also omitted the blocks that have their own mapping.
- `sysconf` accepted unknown names. `fdopen` refused the `e` mode. `fchmodat` refused `AT_SYMLINK_NOFOLLOW` on glibc 2.24.
- Some open functions did not use the path overrides.
- `posix_spawn` returned an error number if the program does not exist. The child now ends with status 127, as on Android 12. The shim also supports `POSIX_SPAWN_SETSID` without the host function.

Standard I/O:

- Libraries for API levels below 23 use entries of `__sF` as standard streams. 26 stream functions gave these entries to glibc unchanged, and `fclose`, `ftell` and `rewind` crashed. All four SmartTube libraries import `__sF`.
- `__fread_chk` and `__assert` have another argument order in glibc. `__assert` then crashed before it printed its message.
- `fputs` and `puts` returned positive numbers, and `popen` refused the `+` mode. `fmemopen` used the glibc rules for the final null byte. The wide output functions did not set `errno` for a stream that is not writable.
- `fseek` returns `EOVERFLOW` in Bionic when the position does not fit in `long`. The shim gave the host result.
- `sscanf` read `%as` as an allocation request on glibc 2.24. It stored a pointer in the float argument.

Locale, text and mathematics:

- The output of `printf`, `strtod`, `tolower` and similar functions depended on the host locale. The guest now has its own locale, which uses UTF-8 characters and C rules.
- `newlocale` followed the category mask, and it returned the `C` locale if the host had no `C.UTF-8`. `MB_CUR_MAX` was then 1 instead of 4. The TV has no `C.UTF-8`.
- `iconv` needed the glibc conversion modules, which a system can omit. The shim now has the Android 12 code.
- `strftime` with `%s` used the 32-bit time of the host.
- `modfl` and the `long double` classification functions used the wrong type on ARM. `atan2l` had its arguments in the wrong order.
- `remquo` gave 3 bits of the quotient instead of 31. `ilogb` on x86-64 gave other values for zero and NaN.
- `longjmp` on ARM did not restore the floating-point state, so the rounding mode of the caller was lost. The buffer now has the layout, the cookie and the checksum of Android 12.

Android data and security:

- `getpwnam`, `getgrgid` and the related functions returned the host users and groups. The shim now has the Android 12 table and its application names, for example `u0_a42`.
- `getservbyname` and `getservbyport` read the host file. The shim now has the Android 12 table.
- A property had another layout than on Android 12, and its serial number was always 0. `__system_property_wait` did not wait for a change of one property.
- The fdsan functions recorded no owner, and `android_fdsan_get_tag_value` lost the sign of the value. The shim now has the checks of Android 12. Their default level is `DISABLED`, because host libraries close descriptors without a record.
- The global `__stack_chk_guard` was the constant 4. It now has a random value, and on x86 it is equal to the guard in the thread memory.

Build:

- The shim did not compile with musl.
- The shim did not have `basename_r`, `dirname_r` and `__aeabi_read_tp`.

## Added functions

The shim now has wrappers for `getrandom`, `getentropy`, `memfd_create`, `renameat2`, `statx`, the `res_*` family, the `sigset64` family, the `stat64` family, more `time64` functions, the fdsan interface, the C11 thread functions and the missing pthread and semaphore functions. Every function that the libraries of the reference applications import now resolves.

`libc/libc-ndk.c` supplies the NDK functions that neither the shim nor glibc 2.30 had. A comparison with the AOSP symbol maps gave the list. It includes `funopen64`, `at_quick_exit`, `__gnu_basename`, `fdprintf`, the remaining `__system_property` functions and the old ARM `__atomic` functions. `__system_property_set` sends the value to the property service and returns its result. `__cfi_slowpath` runs the CFI check of the target library, and it stops the process for an address outside all libraries.

The shim also gives host functions that Android 12 does not have, for example `copy_file_range` and `close_range`. This is permitted on purpose: a library that needs them loads, and an application that checks for them with weak symbols gets a working function. The remaining names without a provider are private functions, the `__ns_*` functions, and functions that need a newer kernel or host library.

## Benchmarks

`tests/bench_dlopen.c`, `tests/bench_pthread.c` and `tests/bench_math.c` are the benchmarks. Build them by name, because the default target does not include them. Alternate the old and the new build, and keep the minimum.

One load of each SmartTube library on QEMU ARM, before and after the audit:

| Library | CPU before | CPU after | Private memory before | Private memory after |
| --- | --- | --- | --- | --- |
| `libconscrypt_jni.so` | 48.4 ms | 10.4 ms | 4724 kB | 3452 kB |
| `libglide-webp.so` | 24.2 ms | 16.7 ms | 2780 kB | 2536 kB |
| `libcronet.105.0.5195.68.so` | 48.5 ms | 13.7 ms | 8804 kB | 5380 kB |
| `libj2v8.so` | 488.5 ms | 17.6 ms | 31116 kB | 16632 kB |

Two changes cause most of the gain. The linker wrote 332328 debug lines for `libj2v8.so`, and it looked up each own symbol by name. A comparison of every relocation target shows no difference except the functions that now have a wrapper.

The pthread wrappers on QEMU ARM:

| Operation | Before | After |
| --- | --- | --- |
| Memory for 10000 mutexes | 40000 kB | 316 kB |
| Memory for 10000 conditions | 40000 kB | 624 kB |
| Mutex init and destroy | 3254 ns | 165 ns |
| Condition init and destroy | 3340 ns | 185 ns |
| Mutex lock and unlock | 118 ns | 116 to 120 ns |
| Read lock and unlock | 90 ns | 80 ns |
| Semaphore post and wait | 82 ns | 93 to 97 ns |

The semaphore wrapper has the same instruction count as before and one barrier fewer, so the wrapper code does not explain the slower result. The cause is not known. QEMU does not show the cost of a barrier on a Cortex-A CPU, so the lock results need a TV.

Other measurements:

- On x86-64, the inline check for a static object reduces a mutex lock and unlock from 8.7 to 6.9 ns, and a condition signal from 4.0 to 1.6 ns.
- `lrint` and `lrintf` on ARM now use one VFP instruction. On QEMU ARM, `lrint` changes from 141 to 166 ns to 38 to 41 ns, and `lrintf` from 95 to 124 ns to 38 ns.
- The separate guest locale has a cost. On QEMU ARM, `snprintf` of one integer changes from 530 to 707 ns, and `strcasecmp` from 81 to 106 ns. On x86-64, the same `snprintf` changes from 25.9 to 29.7 ns, and `strcasecmp` does not change.
- Other builds used the machine during the `lrint` and locale measurements, so these values are approximate.
- The dependencies on `librt` and `libutil` add 24 kB of private memory on glibc 2.24. Under a high machine load, they added approximately 2.4 ms of QEMU CPU time (23.6 to 26.1 ms, minimum of 40 runs) to the start of an empty program. The load times of the SmartTube libraries showed no consistent change.
- The library search is not a hot path. A complete process that loads `libj2v8.so` makes 32 `readlink` calls.

## Rules for a change

The goal is to run Android 12 applications and the Android framework correctly and fast on a TV, and to keep the desktop build working. The CTS finds faults, but a passed test is not the goal.

- The shim, ART and ATL do not add a restriction only because Android has it. The skip list names such a test as "permitted on purpose".
- A replacement for a tuned component needs a measurement on the TV. It must not be slower, unless it corrects a real fault of an application.
- A skipped test needs a proof that it cannot pass on the TV, or it is permitted on purpose.

An audit of 280 commits in the shim, ART and ATL applied these rules. 7 commits caused harm, and 26 have a cost. The 7 commits are corrected: the hidden functions of `e7b659f` and the abort of `1dad3a7` in the shim, four restrictions in ART and the block of HTTP in ATL.

### wolfSSL and BoringSSL

Conscrypt uses BoringSSL, and ATL used wolfSSL. Both libraries had the build options of ATL. Each value is the best of 7 runs on the TV, in CPU time of one thread, without the costs of the Java code.

| Operation | wolfSSL 5.8.2 | BoringSSL of Android 12 |
| --- | --- | --- |
| AES-128-GCM decrypt, 1350 bytes | 181 MB/s | 674 MB/s |
| AES-256-GCM decrypt, 16384 bytes | 181 MB/s | 712 MB/s |
| ChaCha20-Poly1305 decrypt, 1350 bytes | 162 MB/s | 200 MB/s |
| AES-128-CBC decrypt, 16384 bytes | 1552 MB/s | 1935 MB/s |
| SHA-256, 16384 bytes | 826 MB/s | 832 MB/s |
| X25519 shared secret | 286 us | 182 us |
| P-256 key | 9172 us | 443 us |
| P-256 shared secret | 9086 us | 1441 us |
| ECDSA P-256 verification | 6260 us | 1605 us |
| RSA-2048 verification | 2399 us | 134 us |

BoringSSL is the faster library on this TV, so Conscrypt stays.

## Upstream references

- Merge requests that overlap with this work: !28 (`aea1792`), !27 (`512b97e`, `0ebdde3`, `a947054`), !25 (`fbd3608` to `80ab631`), !21 (`2c38225`, `4fe1d8b`, `06f3fed`, `4a26e40`) and !10 (`7c8da74`).
- Open issues: 8 (the signal chain of ART, corrected here), 7, 6 (`__strncat_chk`), 5 (`__register_atfork`) and 2.
- Commit `764bd6c` of upstream master is present as `5038804`.

## Exceptions

Application libraries contain a static unwinder and import `__gnu_Unwind_Find_exidx`, which has a wrapper. Their exceptions work.

The `_Unwind_*` functions that a guest takes from `libc.so` went to the host unwinder, which does not know the guest libraries. `libdl_bio` now contains a private copy of the unwinder from `libgcc_eh`, and the option `--wrap` connects it to the library list of the shim. The host keeps its own unwinder, because `pthread_exit` would otherwise run the personality routines of an application. No examined application library imports `_Unwind_*` from `libc.so`, so this change has no known effect on an application.

## glibc versions

The glibc version is 2.24 in Tizen 5.5, 2.30 in the S90C and 2.40 in Tizen 10.0. One build must work on all of them. The build uses 2.24, and the shim finds newer functions with `dlsym` at run time. The ARM tests use each of these versions with QEMU, and also 2.44 of the development computer.

These results differ between the versions without the shim:

- `sscanf` with `%30mc` returns -1 with 2.44.
- `adjtimex` and `clock_adjtime` with an invalid address stop the process with 2.40 and 2.44.
- The rounding of some mathematical functions differs, for example `cos`, `sin`, `log2` and `powf`. The shim has the functions of Android 12 for most of them. On ARM, it uses `powf` of glibc 2.27 or later and `log2` of glibc 2.29 or later, which are the same routines. `powf` gives equal results for 20 million random values. The TV library fuses multiplications, so 3903 of 20 million `log2` results differ there by one unit in the last place. With glibc 2.40 all results are equal.

The ARM test copies of glibc 2.24 and 2.44 calculate in software and ignore the rounding mode, so `lrint`, `rint` and `nearbyint` fail with these copies only. The Tizen libraries use the VFP unit, and the tests pass with them.

## Bionic test suite

The target is Android 12 (API level 31). `tests/fetch_cts.py` downloads the official Android 12 suite from Google. The audit first used the Android 16 suite by mistake. The shim keeps the functions after Android 12 on purpose, because of `eb075d2`.

| Platform | Passed | Failed | Skipped | Total |
| --- | --- | --- | --- | --- |
| x86-64, glibc 2.44, before the audit | 2129 | 966 | 25 | 3120 |
| x86-64, glibc 2.44 | 3084 | 0 | 36 | 3120 |
| ARM, QEMU, glibc 2.24 | 3058 | 0 | 63 | 3121 |
| ARM, QEMU, glibc 2.30 of the S90C | 3058 | 0 | 63 | 3121 |
| ARM, QEMU, glibc 2.40 of Tizen 10.0 | 3058 | 0 | 63 | 3121 |
| ARM, QEMU, glibc 2.44 | 3058 | 0 | 63 | 3121 |
| S90C, normal user, glibc 2.30 | 3087 | 0 | 34 | 3121 |
| S90C, root, glibc 2.30 | 3087 | 0 | 34 | 3121 |

A skipped test is not a passed test. `tests/cts_skips.txt` names each test that cannot pass, with its conditions and the reason. `tests/proofs` contains programs that show the reason without the shim. The suite itself skips 29 tests on x86-64 and 21 on ARM, for example the tests for a process of another size.

`pthread_leak.join` failed in some runs with glibc 2.24, because the free part of the glibc heap ended by chance during the test and the heap grew. The runner now reserves heap for each test process. The heap in use stays at 7416 bytes for 100 to 400 threads, so no thread leaks memory.

The TV run on 2026-12-19 contained the complete suite with the death tests. It also contained `pthread_wait` (14 tests), `libc_abi` (30), `linker` (31) and `tests/proofs/qemu.c` (21 checks) for both users, and `tests/proofs/uep.c` (2 checks) for root. All of them passed.

29 tests run for neither user on the TV. Seven are the bugs of Android 12 in `tests/cts_skips.txt`. The counts come from a run before `8628905`, which also skips `malloc.align_check` on ARM. The suite itself skips the other 22, and a phone with the same properties skips them too:

| Tests | Number | Condition in the test |
| --- | --- | --- |
| `heap_tagging_level.*`, `malloc.disable_mte` | 5 | needs tagged pointers or MTE of a 64-bit ARM processor |
| `pthread_mutex_lock_null_64`, `pthread_mutex_unlock_null_64` | 2 | is for 64-bit processes |
| `tlsdesc_missing_weak` | 1 | is compiled for AArch64 only |
| `snprintf_La` | 2 | needs a `long double` of 128 bits |
| `getauxval.arm_has_AT_HWCAP2` | 1 | needs a 64-bit kernel |
| `malloc.mallopt_scudo_only_options`, `zero_init`, `allocation_slack` | 3 | needs the Scudo allocator |
| `pidfd_getfd` in two suites | 2 | needs kernel 5.6, and the TV has 5.4 |
| `watchpoint_*`, `hardware_breakpoint` | 3 | needs hardware debugging in the kernel |
| `dlfcn.dlopen_vdso` | 1 | needs a vDSO, and the kernel gives none |
| `exec_with_ld_config_file*` | 2 | is not for a user build of Android |

`link.r_debug` runs only if each library has its own load bias. As root, the prelinked `liblwipc.so` and `libcynara-client-commons.so.0` (first segments at `0x43390000` and `0x43310000`) had the same bias in two of four runs. `/proc/<pid>/maps` shows an equal bias in 68 of 185 TV processes without the shim, and a bias of zero in 41. The runner therefore runs the test only if the bias of each of its own libraries is unique.

AArch64 is not measured with this suite. The lists for AArch64, x86 and musl contain the older results, without the names that Android 12 does not have.

Two tests behave in a special way on purpose:

- `bionic_dup2` ignores the descriptors of standard output and standard error. The runner replaces it, because the suite reads the output of its processes through these descriptors.
- `setjmp.bug_152210274` stops the process if a thread has the number 100. This can occur in the test container, which has its own process numbers.

The runner gives the suite programs their own thread pointer, because Android and glibc give different meanings to the words at the thread pointer, and the .NET host on the TV owns the first words of the static TLS. The linker changes each guest instruction that reads the thread pointer to `TPIDRURW` instead of `TPIDRURO` on ARM, and to `gs` instead of `fs` on x86-64. glibc uses neither. In the CTS program, the linker finds the same instructions as the disassembler: 8 on ARM and 18500 on x86-64. ATL does not use this mode.

The .NET host registers its process for the private barriers of `membarrier`. `syscall` of the shim keeps the registration of the guest separately, so a guest without a registration gets `EPERM`, as on Android.

## Wider CTS

These CTS 12.1 modules ran on the development computer, not on the TV. The Java modules ran on x86-64 in the desktop build of ATL. The runs are from 2026-12-19, before the last corrections of `art-standalone` and ATL of that day, and nobody repeated them. A test that fails because ATL permits more than Android is "permitted on purpose".

- `CtsLibcoreTestCases` ran in six parts. Part 0 passes 4829 tests and fails 19. All 19 need a hidden function of `sun.security.jca.Providers`, which a correction of this build removed by mistake. `ae057524` of `art-standalone` gives these functions back. Parts 1 to 5 passed on earlier builds, with one failure: `testSetLengthTooLarge` needs a file system that refuses a size which the file system of the development computer accepts.
- `CtsIcuTestCases` passes 7857 tests, `CtsLibcoreOkHttpTestCases` 1990 and `CtsIcu4cTestApp` 5. No test fails.
- Other passed counts: the three parts of `CtsLibcoreJsr166TestCases` 814, 866 and 860, the two Wycheproof modules 35 and 41, `CtsKeystoreTestCases` 1106 and `CtsNativeMediaAAudioTestCases` 160.
- `CtsJniTestCases` passes 66 tests and fails 1. `test_linker_namespaces` loads the ART libraries of Android, which need the `libc++` of Android. The desktop build does not supply it.
- `CtsBionicAppTestCases` passes 2 of 2 tests and `CtsDynamicLinkerTestCases` 3 of 3.
- The modules `CtsNetSecPolicy*` and `CtsNetSecConfig*` fail 15 tests. All 15 demand that cleartext HTTP is refused. This is permitted on purpose.
- `CtsLibcoreFileIOTestCases` fails 18 tests, because ATL runs a service with its own process in the process of the application. This is an older result.
- `CtsAslrMalloc` fails on the TV. It starts itself 512 times and needs at least 181 different heap addresses. The kernel meets this limit: 512 starts of a signed program give 493 heap addresses and 216 library addresses. UEP refuses to start an unsigned program, so `loader` runs it in a fork, and the fork keeps the heap of its parent. On Android, application processes also keep the heap of their parent, the zygote.
- `CtsFileSystemTestCases` passes all 8 tests. `AlmostFullTest` fills the file system, so it needs one without a user quota. It ran on a separate `tmpfs` of 1.6 GB.

### Framework modules

These runs use the same desktop build of 2026-12-19. A skipped test does not pass.

| module | pass | fail | extent |
|---|---|---|---|
| `CtsAppTestCases` | 672 | 145 | four parts, without `testAppNotResponding` |
| `CtsOsTestCases` | 581 | 94 | complete |
| `CtsViewTestCases` | 1033 | 29 | complete |
| `CtsDatabaseTestCases` | 295 | 9 | complete, older build |
| `CtsMediaTestCases` | 254 | 186 | stopped in `DecodeAccuracyTest` |
| `CtsMediaTestCases`, media sessions | 134 | 13 | 11 classes |
| `CtsMediaTestCases`, audio manager | 55 | 9 | 3 classes |
| `CtsWidgetTestCases` | 2938 | 15 | complete |
| `CtsGraphicsTestCases` | 3540 | 169 | complete |
| `CtsUtilTestCases` | 310 | 15 | complete |
| `CtsTextTestCases` | 1279 | 4 | complete |

These groups of tests fail because ATL permits more than Android. They are permitted on purpose:

- System permissions: the media key session, system audio usages, the volume for calls and for accessibility, audio effects on session 0, the importance of processes, the projection mode and the notification policy.
- Broadcasts and services in the application: receiver permissions, implicit broadcasts to receivers of the manifest, implicit service intents and the checks of isolated bind names.
- Files and providers: files that all applications can read, URI permissions, downloads to any public folder and the scan of private files.
- Core library: hard links, `NETLINK_ROUTE` sockets, MAC addresses, the `JKS` key store, the old algorithms of BouncyCastle and `System.loadLibrary` of private libraries.
- System policy: the list of forbidden system calls and the exception of `Build.getSerial`.
- Permissions: `CtsPermissionTestCases` has many tests that expect a `SecurityException`. ATL does not refuse these calls.
- Notifications: a channel can bypass the "do not disturb" mode, and a listener can read the channels of an application.
- Other rules: both mutability flags of a `PendingIntent`, the number of media sessions, an unknown location provider, and accounts of a type without an authenticator.

These groups cannot pass on the TV:

- `DecodeAccuracyTest` compares decoded pixels. The player of the TV does not give pixels to the application.
- `AdaptivePlaybackTest` jumps 10 s in the time stamps without a flush and expects a video without sound to start at once. The player of the TV waits 2 s for a possible audio stream.
- `AudioPlaybackCaptureTest` needs a capture of the screen, which the TV does not give to an application.
- `UiModeManagerTest` has two tests that expect the type `car`. Android 12 always reports `television` on a TV.

The tests that need a second application are not in these groups. An ATL application can only start an activity of another application (`c5a4c4a6` of ATL), so the tests of services, providers and broadcasts between applications cannot pass.

## Sanitizers

- AddressSanitizer and UndefinedBehaviorSanitizer report no fault in `libc_abi`, `pthread_wait` and `linker`.
- ThreadSanitizer fails in the `signals` case of `libc_abi`. It has no interceptor for `pselect`, so it delays the handler until a later call. A program without the shim shows the same result.
- ThreadSanitizer reports the two deliberate misuses in `pthread_wait`.
- ThreadSanitizer crashes in the `tls` and `concurrent_tls` cases of `linker`. It releases the thread state before glibc calls the last key destructors.

## Open items

- The linker does not support x86 TLS descriptors or static TLS for a library that `dlopen` loads. Android 12 also refuses static TLS there.
- None of the 59 examined application libraries has a TLS segment, a `DT_RUNPATH` entry or one of these relocations.
- The linker applies the strict rules of Android only to a library in an explicit namespace. The default namespace also finds the host libraries, because ATL needs them.
- An absent dependency, or one that cannot link, does not stop the load, unlike Android 12. The linker prints the reason and loads the library without it, because ATL does not supply every Android library.
- `fts` and `preadv2` have no wrapper. No examined application imports them.
- `newlocale` uses the host locale `C.UTF-8`, then `en_US.UTF-8`, then `C`.
- A host must open `libsigchain.so`, ART and the libraries with `bionic_` wrappers with `RTLD_GLOBAL`, because the shim finds them with `dlsym(RTLD_DEFAULT)`. ATL does this since `047b7153`.
- The public functions of the AOSP symbol maps that glibc 2.24 lacks and the shim does not supply have no users in the examined libraries.
- `REG_NOSPEC` has no effect.
- The scheduler attributes accept only `SCHED_OTHER`, `SCHED_FIFO` and `SCHED_RR`, because glibc refuses the other policies. With `SCHED_BATCH`, a 32-bit guest gets a thread with the policy of the creator, and a 64-bit guest gets `EINVAL`.
- With musl 1.2 on x86-64, `linker` and `pthread_wait` pass. Five cases of `libc_abi` fail: `signals`, `strings`, `host_locale`, `contracts` and `end_of_file`. They show differences between musl and Bionic. The CTS did not run with musl.
- `strptime` has the parser of Android 12. Like Android, it does not set the time zone name for `%z`. Of the examined libraries, only `libkodi.so` imports it.

## Results on the TV

`tests/tv` runs the suites on an S90C with Linux 5.4.77 and glibc 2.30. [testing.md](testing.md#tests-on-a-samsung-tv) describes its use.

The minimum of 20 loads of each library, before and after commit `0ef7723`:

| Library | CPU before | CPU after | Private memory before | Private memory after |
| --- | --- | --- | --- | --- |
| `libconscrypt_jni.so` | 11.0 ms | 9.0 ms | 1500 kB | 1008 kB |
| `libglide-webp.so` | 17.3 ms | 17.4 ms | 1776 kB | 1776 kB |
| `libcronet.105.0.5195.68.so` | 15.5 ms | 14.0 ms | 3380 kB | 2732 kB |
| `libj2v8.so` | 42.2 ms | 30.8 ms | 14680 kB | 9360 kB |

UEP refuses only executable mappings of unsigned files. The linker therefore maps from the file the pages before the first and after the last executable section. Of the 141 MB in the executable segments of 59 application libraries, 46 MB are such pages. A library without valid section headers keeps the complete copy.

The linker also maps each data segment of one page or more from the file, with or without write access. Two alternate runs of 20 loads on the TV as root showed 40 to 48 kB less private memory for `libcronet` and `libj2v8`, and no consistent change of the load time. `VerifyMemorySaving` needs this mapping, because it adds the memory of the mappings with the name of the library.

A load of one library has these other costs:

- The host `libstdc++.so.6` takes 11 ms once. This explains the time of `libglide-webp.so`. ATL already loads this library.
- `libc_bio` takes 4.3 to 4.6 ms once.
- All symbol lookups of one library take less than 2 ms.
- `MAP_POPULATE` makes the load slower: 57.8 instead of 51.8 ms for `libj2v8.so`, and 20.5 instead of 19.5 ms for `libcronet`. The linker does not use it.

The pthread wrappers on the TV:

| Operation | Time |
| --- | --- |
| Mutex init and destroy | 22 ns |
| Condition init and destroy | 140 to 152 ns |
| Mutex lock and unlock | 55 to 56 ns |
| Mutex lock and unlock of glibc without the wrapper | 49 to 51 ns |
| Condition signal without a waiter | 13 ns |
| Read lock and unlock | 50 to 54 ns |
| Semaphore post and wait | 50 ns |

10000 mutexes use 4 kB, and 10000 conditions use 524 kB.

32-bit glibc aligns the memory of `malloc` to 8 bytes. Android aligns it to 16 bytes if the size rounds up to a multiple of 16. The shim keeps the result of glibc, so `malloc.align_check` is in `cts_skips.txt`. A version of the shim with the Android alignment made one block of 1024 bytes take 1014 ns instead of 146 ns on the TV, and random small sizes 4 to 7 % slower. No examined application failed without it. If a library stops with `SIGBUS` at a NEON instruction with the operand `:128`, examine this first.

The glibc of the TV calls `madvise(MADV_DONTNEED)` when a release leaves a large free block at the end of the heap. Such a release takes about 4.5 us. The state of the heap decides which releases do this. It also occurs without the shim, and no value of `mallopt` prevents it. The glibc libraries of Tizen 5.5 and 10.0 do not do this.

`bench_math` on the TV:

| Function | glibc | Shim |
| --- | --- | --- |
| `sin` | 59 ns | 52 ns |
| `sin` of numbers up to 1e9 | 181 ns | 391 ns |
| `cos` | 59 ns | 52 ns |
| `cos` of numbers up to 1e9 | 182 ns | 393 ns |
| `tan` | 106 ns | 76 ns |
| `cbrt` | 95 ns | 44 ns |
| `log10` | 46 ns | 44 ns |
| `log10f` | 37 ns | 30 ns |
| `log2` | 29 ns | 28 ns |
| `log2f` | 16 ns | 16 ns |
| `powf` | 36 ns | 36 ns |
| `fdim` | 15 ns | 14 ns |

These differences come from the platform, and the shim does not change them:

- The application process has `AT_SECURE` set to 1. Bionic applications see 0 on a phone.
- The kernel sends `SIGABRT` to a process that gets `EMFILE`, for each limit of open files. Its log shows "File open checker v1.0". The process cannot ignore or catch this signal: `/usr/bin/bash` with a limit of 64 files and `trap '' ABRT` also stops. Android only returns the error. On this kernel, the shim therefore looks for a free number before it creates a descriptor, and it returns `EMFILE` itself. Host libraries and `recvmsg` with descriptors have no such check, and two threads can still use the last free number at the same time.
- The kernel holds a crashed process for 21 seconds while it waits for `/usr/bin/issue_report_agent` to write the core file type to `/proc/coredump_control`. The program answers only for the first crash after the TV starts. Core limits and `PR_SET_DUMPABLE` do not change the time. Only root can write the file, and one line is valid for one crash. After the line `0 SIGABRT tests`, which demands no core file, a crash ends in less than 30 ms for each signal and each process name.
- The .NET host process already has a handler for signal 34. The shim maps the Bionic signal 33 to the same host signal.
- `vfork` is `fork` in the ELF loader of `loader`, so the fork handlers run.
- glibc 2.28 to 2.35 holds its lock during the fork handlers of a process with several threads. The guest handlers therefore have their own list, and a guest `fork` runs them outside this lock. They also run when a host library calls `fork`. Only then does a handler that calls `dlclose` still wait forever.
- `C.UTF-8` is not present. The guest locale uses the character types of `en_US.UTF-8`, and the tests of `libc_abi` pass.
- `sin` and `cos` of glibc 2.30 have larger errors near multiples of pi. The shim has the functions of Android 12 and does not use them. The character widths of glibc 2.30 are older.

`tests/tv/run.py --root` runs the same suites as root. Root adds five CTS tests: the three scheduler tests, `VerifyMemorySaving` and `sys_stat.mkfifo`. Three tests pass only without root, because UEP refuses their files for root: `dlext.ns_anonymous` and the two `execvpe_ENOEXEC` tests. `tests/proofs/uep.c` shows this without the shim. The suite itself skips `dl.disable_ld_config_file` for root. The cause of the difference between the two users is not examined.

SmartTube ran two times on the TV on 2026-12-19 with ATL `7158601d` and the shim `cd9d0a4`. Both runs played the video and ended normally, and the linker reported no error. The playback started after 29.6 s in the first run, directly after the installation, and after 12.9 s in the second. ATL documents 10.2 to 27.4 s. The difference is mainly the time after the load of `libj2v8.so`: 12.3 s before the first answer, and 3.3 s before the player opened. In the second run, the V8 thread used up to two CPUs in this time. The first run has no CPU samples, so the cause of its longer time is not known. The first app frame came after 3.3 s and 5.1 s, and ATL documents 2.2 to 2.4 s. The second run had a CPU sampler, and no run with the older shim exists under the same conditions. These runs therefore do not show an effect of the shim on the start time.

The CTS runs on the TV use only `/etc/hosts` for host names. The name server of the local network gave `NOERROR` without data or no answer for some absent names, and 8.8.8.8 did not answer the TV in a later run. `netdb.*_HOST_NOT_FOUND` then fails for each C library. The runs on the development computer use DNS.

`constructor_arguments` and `host_handle` of `linker` need an ELF loader of `loader` that ends `argv` with a null pointer and keeps the symbols of `RTLD_LOCAL` libraries out of `dlsym(RTLD_DEFAULT)`. The current `loader` does both.

The execution context:

- An application has a nice limit of 20, 64 KB of locked memory and no `perf_event_open` or `userfaultfd`. `mprotect` with `PROT_EXEC` works on anonymous memory and on `memfd` files.
- A process of root starts 9 to 11 seconds later and runs outside the control group of the application. UEP also refuses executable mappings of unsigned files for root. Root gives Android applications no advantage.
- The 99th percentile of the wake-up delay under load is between 0.28 and 1.94 ms. With `SCHED_FIFO` the maximum is between 0.03 and 0.04 ms. `CAP_SYS_NICE` can therefore help only the audio threads.
