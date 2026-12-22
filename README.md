<img src="icon.svg" alt="" width="96" height="96">

# bionic-translation

Bionic Translation loads native Android libraries on the glibc used by Samsung TVs. The [Android Translation Layer for Tizen](https://github.com/TizenForge/android-translation-layer) includes it in the runtime. There is no separate TV installation.

This fork adds linker namespaces, Android system properties, ARM thread and stack guard support, and functions from Android 12 and later. It also adapts the libraries to the TV kernel and code signing requirements.

## Test with TizenForge

To [install an Android app](https://github.com/TizenForge/tizenforge#install-an-android-app), use the CLI. To test changes to this library, keep this checkout next to `android-translation-layer` and follow its [build requirements](https://github.com/TizenForge/android-translation-layer#getting-started). From this directory, build the TV runtime with the local input.

```sh
nix build ../android-translation-layer#default --override-input bionic-translation .
```

This builds on the PC and does not install anything on the TV. The [CI workflow](.github/workflows/ci.yml) tests the same integration against the Tizen branch.

## Upstream documentation

The following notes come from [bionic_translation](https://gitlab.com/android_translation_layer/bionic_translation). They describe the upstream project and its standalone build.

### a set of libraries for loading bionic-linked .so files on musl/glibc

- the bionic linker under `linker/` is taken from https://github.com/Cloudef/android2gnulinux and partly modified for our purposes
- the pthread wrapper under `pthread_wrapper/` is taken from the same place, and augmented with additional missing wrapper functions
same with `libc/`
- `wrapper/` is a helper for these, also from android2gnulinux
- `libstdc++_standalone` is taken from bionic sources and coerced to compile; it's just "a minimum implementation of libc++ functionality not provided by compiler",
and things break when it's not linked in and android libs try to call into it and instead end up in the glibc or llvm libc++ implementations

### main_executable

`main_executable/bionic_compat.c` contains things which need to be linked into the main executable
for various reasons. Currently, it contains:
- `_r_debug` hacks for musl (although the gdb hooks don't seem to work particularly well, see below)
- for arm(64), static initialization for bionic TLS slots 2-7

For now, this needs to be copied into your project.
(TODO: build a static library?)

### environment variables

```
BIONIC_LD_LIBRARY_PATH=... - An alternative to calling `dl_parse_library_path`. It contains
                             colon-separated paths of directories which the linker will assume
                             contain libraries that it's meant to link; all other libraries will be
                             passed to the platform linker.
LINKER_DIE_AT_RUNTIME= - When a function is not found during linking, link in a stub that will print the function name and abort if it's ever actually called.
LINKER_PRINT_MISSING_SYMBOLS_AND_DIE= - When a non-function symbol is not found during linking, we can't stub it, but we can wait and abort only after we print all the missing symbols for that .so
LINKER_VERBOSE= - Send the debug messages of the linker to the Android log. Without it, only warnings and errors are logged.
LINKER_IGNORE_UNKNOWN_RELOCS= - Don't set this. It's used when we run tests, because we know the missing relocs are only needed by a few tests which will correctly be marked as failing with this set.
```

### dependencies

the -dev(el) packages for: `egl libelf libbsd libunwind`

example of installing these on alpine (which supports using pkgconfig names):
`apk add pc:egl pc:libelf pc:libbsd pc:libunwind`

the suspicious egl dependency is necessary in order to resolve gl* functions which are always
exported on android but pretty much never exported on desktop Linux.

### note on debugging with gdb

At least with glibc, the following sometimes fixes issues with shared library load notifications:
```
objcopy -R .note.stapsdt /usr/lib64/ld-linux-x86-64.so.2 ld-linux-x86-64.so.2-nostap
gdb --args ./ld-linux-x86-64.so.2-nostap debugged-executable
```
This ensures that gdb is unable to use the stap-probe-based system for communication with
the system linker, and will fall back to using the r_debug mechanism.

If this doesn't help, you can also add the libraries manually (once they are loaded), like this:
`eval "add-symbol-file %s -o apkenv_sopool[0].base", apkenv_sopool[0].fullpath` (repeat for `[1]` etc
depending on how many libraries have been loaded)

A less annoying option is to automate the manual method:
```
hb apkenv_insert_soinfo_into_debug_map
commands
eval "add-symbol-file %s -o info->base", info->fullpath
c
end
```
This will break in the function that is trying to notify gdb, and use the information that's passed
to this function to effectively do what the function should be doing already but for whatever reason
fails at.

> Most of the TizenForge changes in this fork were written with AI tools.

## License

Upstream has no license file for the whole repository. A file with a license header keeps that license, for example the Apache License 2.0, a BSD license or the MIT license. `linker/NOTICE` gives the license of the linker. A change of this fork has the license of the file that it changes.

TizenForge is an independent project. Samsung, Google and The Linux Foundation do not make, approve or support it. Samsung is a trademark of Samsung Electronics Co., Ltd. Tizen is a trademark of The Linux Foundation. Android and Google Play are trademarks of Google LLC. Other names are trademarks of their owners.
