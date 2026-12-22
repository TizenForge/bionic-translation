project('android_translation_layer', ['c', 'cpp'], default_options: ['b_lundef=false', 'b_asneeded=false'])

cc = meson.get_compiler('c')
libm_dep = cc.find_library('m', required : false)
# glibc before 2.34 has the timer, aio, mq and shm functions in librt, and the pty functions in libutil
rt_dep = cc.find_library('rt', required : false)
util_dep = cc.find_library('util', required : false)

# Android requires a VFP unit on ARMv7. A toolchain for the soft ABI calculates in software, which is
# slow and ignores the rounding mode. The option softfp keeps the calling convention.
if cc.get_define('__SOFTFP__') != '' and cc.get_define('__ARM_ARCH').to_int() >= 7
	add_project_arguments('-mfloat-abi=softfp', '-mfpu=neon', language: ['c', 'cpp'])
endif

c_args_common = [
	'-fPIC',
	'-D_GNU_SOURCE',
]

config = declare_dependency(
	sources: [
		'shared/config/config.c'
	],
	compile_args: [
		c_args_common,
	],
	include_directories: [
		'shared/config',
	]
)

wrapper = static_library('wrapper',
	sources: [
		'wrapper/wrapper.c'
	],
	pic: true,
	c_args: [
		c_args_common,
		'-fvisibility=hidden'
	]
)

dl_bio_architecture_sources = []

if (host_machine.cpu_family() == 'aarch64')
	dl_bio_architecture_sources += 'linker/aarch64/tlsdesc_resolver.S'
endif

# The guest needs an unwinder that knows the libraries of the shim. A toolchain without libgcc has no such copy.
gcc_eh_dep = cc.find_library('gcc_eh', static: true, required: false)
dl_bio_link_args = host_machine.cpu_family() == 'arm' ? ['-Wl,--wrap=__gnu_Unwind_Find_exidx'] : ['-Wl,--wrap=_dl_find_object']
dl_bio_c_args = []
if gcc_eh_dep.found()
	dl_bio_architecture_sources += 'linker/unwind.S'
	dl_bio_link_args += '-Wl,--exclude-libs,libgcc_eh.a'
	dl_bio_c_args += '-DHAVE_GCC_EH'
endif

dl_bio = shared_library('dl_bio',
	sources: [
		'linker/dlfcn.c',
		'linker/linker.c',
		'linker/linker_environ.c',
		'linker/linker_tls.c',
		'linker/rt.c',
		'linker/strlcpy.c',
                dl_bio_architecture_sources
	],
	version: '0.0.1', # this is not just a simple API shim, this is a shim dynamic linker with patches to aid us in our goals; it's possible, if unlikely, that the ABI will change
	install: true,
	dependencies: [
		dependency('dl'),
		dependency('egl'),
		dependency('libelf'),
		dependency('libunwind', version : '>=1.8.0'), # needed by libc_bio anyway, so might as well use it here
		config,
		gcc_eh_dep,
	],
	link_with: [
		wrapper
	],

	c_args: [
		c_args_common,
		'-D_LARGEFILE64_SOURCE',
		'-DLINKER_DEBUG=1',
		'-DVERBOSE_FUNCTIONS=1',
		'-Wno-parentheses',
		'-funwind-tables', # bionic_backtrace starts in this library, and ARM has no tables for C by default
		dl_bio_c_args,
	],
	link_args: [
		dl_bio_link_args,
		'-Wl,--no-as-needed',
		'-lpthread' # dependency('threads') doesn't express that we specifically need pthreads
	]
)

pthread_bio = shared_library('pthread_bio',
	sources: [
		'pthread_wrapper/libpthread.c'
	],
	soversion: 0, # we're shimming a stable ABI; this should never need to change
	install: true,
	dependencies: [
		dependency('dl'),
		rt_dep,
	],
	c_args: [
		c_args_common,
		'-fno-exceptions',
	],
	link_args: [
		'-Wl,--no-as-needed', # this really shouldn't be needed, since symbols from libpthread are used, but somehow it is
		'-lpthread' # dependency('threads') doesn't express that we specifically need pthreads
	]
)

# The functions that round differently in glibc. The sources are unchanged copies from Android 12.
m_android = static_library('m_android',
	sources: [
		'libm/arm-optimized-routines/exp2f_data.c',
		'libm/arm-optimized-routines/log2.c',
		'libm/arm-optimized-routines/log2_data.c',
		'libm/arm-optimized-routines/log2f.c',
		'libm/arm-optimized-routines/log2f_data.c',
		'libm/arm-optimized-routines/math_err.c',
		'libm/arm-optimized-routines/math_errf.c',
		'libm/arm-optimized-routines/powf.c',
		'libm/arm-optimized-routines/powf_log2_data.c',
		'libm/freebsd/e_log10.c',
		'libm/freebsd/e_log10f.c',
		'libm/freebsd/k_cos.c',
		'libm/freebsd/k_rem_pio2.c',
		'libm/freebsd/k_sin.c',
		'libm/freebsd/k_tan.c',
		'libm/freebsd/s_cbrt.c',
		'libm/freebsd/s_cos.c',
		'libm/freebsd/s_cpow.c',
		'libm/freebsd/s_sin.c',
		'libm/freebsd/s_sincos.c',
		'libm/freebsd/s_tan.c',
	],
	gnu_symbol_visibility: 'hidden',
	include_directories: 'libm/include',
	c_args: [
		c_args_common,
		'-O2',
		'-DUSE_GLIBC_ABI=0',
		'-ffp-contract=off',
		'-fno-math-errno',
		'-include', meson.current_source_dir() / 'libm/compat.h',
		'-Wno-maybe-uninitialized',
		'-Wno-misleading-indentation',
		'-Wno-unknown-pragmas',
	],
)

# The resolver of Android 12. Its structures differ from those of the host library.
dns_args = [
	c_args_common,
	'-DINET6',
	'-include', meson.current_source_dir() / 'libc/dns/compat.h',
	'-w',
]
dns_android = static_library('dns_android',
	sources: [
		'libc/dns/isc/ev_streams.c',
		'libc/dns/isc/ev_timers.c',
		'libc/dns/nameser/ns_name.c',
		'libc/dns/nameser/ns_netint.c',
		'libc/dns/nameser/ns_parse.c',
		'libc/dns/nameser/ns_print.c',
		'libc/dns/nameser/ns_samedomain.c',
		'libc/dns/nameser/ns_ttl.c',
		'libc/dns/net/nsdispatch.c',
		'libc/dns/resolv/res_cache.c',
		'libc/dns/resolv/res_comp.c',
		'libc/dns/resolv/res_data.cpp',
		'libc/dns/resolv/res_debug.c',
		'libc/dns/resolv/res_init.c',
		'libc/dns/resolv/res_mkquery.c',
		'libc/dns/resolv/res_query.c',
		'libc/dns/resolv/res_send.c',
		'libc/dns/resolv/res_state.c',
		'libc/dns/resolv/res_stats.c',
	],
	include_directories: ['libc/dns/include', 'libc/dns/isc'],
	dependencies: dependency('libbsd'),
	c_args: dns_args,
	cpp_args: dns_args + ['-fno-exceptions', '-fno-rtti', '-fvisibility-inlines-hidden'],
)

# libc_bio.so - c_bio looks weird, but remember that 'lib' will be prepended automatically
c_bio_arch_sources = {
	'arm': ['libc/libc-math-arm.S', 'libc/libc-setjmp-arm.S'],
	'x86_64': ['libc/libc-setjmp-x86_64.S'],
}.get(host_machine.cpu_family(), [])

c_bio = shared_library('c_bio',
	sources: [
		'libc/libc.c',
		'libc/libc-chk.c',
		'libc/libc-math.c',
		'libc/libc-misc.c',
		'libc/libc-fdsan.c',
		'libc/libc-fdtrack.c',
		'libc/libc-fenv.c',
		'libc/libc-files.c',
		'libc/libc-iconv.c',
		'libc/libc-ids.c',
		'libc/libc-layout.c',
		'libc/libc-locale.c',
		'libc/libc-malloc.c',
		'libc/libc-malloc-iterate.c',
		'libc/libc-musl.c',
		'libc/libc-ndk.c',
		'libc/libc-netdb.c',
		'libc/libc-services.c',
		'libc/libc-signal.c',
		'libc/libc-spawn.c',
		'libc/libc-stdio.c',
		'libc/libc-strerror.c',
		'libc/libc-strptime.c',
		'libc/libc-posix.c',
		'libc/libc-private.c',
		'libc/libc-sysconf.c',
		'libc/libc-sha1.c',
		'libc/libc-time64.c',
		'libc/libc-open-overrides.c',
		'libc/libc-wchar.c',
	] + c_bio_arch_sources,
	soversion: 0, # we're shimming a stable ABI; this should never need to change
	install: true,
	dependencies: [
		dependency('libbsd'),
		dependency('libunwind'), # see comments on https://reviews.llvm.org/D78787; for 32bit arm we may need more fun
		libm_dep, # TODO: have separate libm_bio? (note: on musl this is a noop)
		rt_dep,
		util_dep,
	],
	link_with: [
		wrapper,
		pthread_bio
	],
	link_whole: [m_android, dns_android],
	link_language: 'c',
	c_args: [
		c_args_common,
		'-DPAGESIZE=4096',
	],
	link_args: [
		'-Wl,-wrap,_IO_file_xsputn',
		'-Wl,--no-as-needed', # needed to put stuff in DT_NEEDED that we don't necessarily directly use (sadly this doesn't apply to the link_with libraries, since they are specified before this on the cmdline)
		pthread_bio.full_path() # as-needed is the default on some platforms, and the explicit no-as-needed above only applies to libraries specified after it
	]
)

stdcpp_bio = shared_library('stdc++_bio',
	sources: [
		'libstdc++_standalone/new.cpp',
		'libstdc++_standalone/__cxa_pure_virtual.cpp',
		'libstdc++_standalone/__cxa_guard.cpp'
	],
	soversion: 0, # this tiny library's stable ABI will definitely never change, it's deprecated; this should never need to change
	install: true,
	include_directories: [
		'libstdc++_standalone/include/'
	],
	cpp_args: [
		'--std=c++23'
	]
)

install_data(
	sources: [
		'cfg.d/bionic_translation.cfg'
	],
	install_dir: get_option('datadir') / 'bionic_translation/cfg.d'
)

subdir('tests')
