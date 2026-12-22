test_runner = executable('test_runner', 'test_runner.c', 'cts_skips.c', '../main_executable/bionic_compat.c',
                         link_with: dl_bio, dependencies: cc.find_library('dl', required: false), export_dynamic: true,
                         c_args: '-DSTATIC_TLS_WORDS=64',
                         link_args: ['-Wl,--push-state,--no-as-needed', '-lgcc_s', '-Wl,--pop-state'])

sh  = find_program('sh')

_run_in_bwrap = meson.current_source_dir() / '_run_in_bwrap.sh'
get_expected_to_pass = meson.current_source_dir() / 'get_expected_to_pass.sh'
testsuite_dir = meson.current_source_dir() / 'CtsBionicTestCases/'
expected_to_pass_dir = meson.current_source_dir() / 'expected_to_pass/'

libc = ''
glibc_test_code = '''#include <stdlib.h>
#ifdef __GLIBC__
// __GLIBC__ defined, using glibc
#else
#error "__GLIBC__ not defined, not using glibc"
#endif'''
if cc.compiles(glibc_test_code)
	libc = 'glibc'
else
	# assume musl
	libc = 'musl'
endif

arch = host_machine.cpu_family()

# These platforms have a reason in cts_skips.txt for each test that fails. The others run a list of tests.
cts_filter = libc == 'glibc' and arch in ['x86_64', 'arm'] ? '' : '--gtest_filter=`sh '+get_expected_to_pass+' '+libc+' '+arch+' '+expected_to_pass_dir+'`'
test_cmd = ' '.join([_run_in_bwrap, test_runner.full_path(), testsuite_dir])

pthread_wait = executable('pthread_wait', 'pthread_wait.c',
	c_args: c_args_common,
	dependencies: [dependency('threads'), dependency('dl'), rt_dep],
	export_dynamic: true, # the wrapper finds the target SDK version of the test
)
test('pthread_wait', pthread_wait, timeout: 10)

libc_abi = executable('libc_abi', 'libc_abi.c',
	c_args: c_args_common,
	link_with: [c_bio, pthread_bio],
	dependencies: [libm_dep, rt_dep, dependency('dl'), dependency('threads')],
	export_dynamic: true, # libc_bio finds the test functions of the signal chain
)
test('libc_abi', libc_abi, timeout: 60)

executable('bench_pthread', 'bench_pthread.c',
	c_args: c_args_common,
	dependencies: [dependency('threads'), dependency('dl'), rt_dep],
	build_by_default: false,
)

executable('bench_math', 'bench_math.c',
	c_args: c_args_common,
	link_with: c_bio,
	link_args: '-Wl,--no-as-needed',
	dependencies: [libm_dep, dependency('dl')],
	build_by_default: false,
)

executable('bench_dlopen', 'bench_dlopen.c', '../main_executable/bionic_compat.c',
	c_args: c_args_common,
	link_with: dl_bio,
	export_dynamic: true,
	build_by_default: false,
)

subdir('fixtures')
linker_test = executable('linker', 'linker.c', '../main_executable/bionic_compat.c',
	c_args: c_args_common,
	link_with: dl_bio,
	dependencies: [dependency('threads'), cc.find_library('dl', required: false)],
	export_dynamic: true,
)
test('linker', linker_test, args: fixtures_dir, depends: fixtures, timeout: 120)

run_as = executable('run-as', 'run_as.c', link_with: c_bio)

# The CTS needs a system library that is not in its own directory.
nativehelper = shared_library('nativehelper', 'fixtures/basic.c',
	link_with: cycle_stub,
	link_args: fixture_args['link_args'],
	c_args: fixture_args['c_args'],
	override_options: fixture_args['override_options'],
)
cts_depends = [test_runner, run_as, pthread_bio, c_bio, stdcpp_bio, nativehelper]
property_info = custom_target('property_info',
	output: 'property_info',
	command: [import('python').find_installation(), files('property_info.py'), '@OUTPUT@'],
	build_by_default: true, # the output is a directory
)
cts_env = {
	'BUILDDIR_PATH': meson.project_build_root(),
	'LINKER_IGNORE_UNKNOWN_RELOCS': '',
	'RUN_AS': run_as.full_path(),
	'PROPERTY_INFO_DIR': property_info.full_path(),
}
test('bionic_tests_from_cts',
	sh,
	args: ['-c', test_cmd + ' ' + cts_filter],
	depends: cts_depends,
	protocol: 'gtest',
	timeout: 15 * 60, # typically < 120
	env: cts_env,
)
# the other tests for root need the root user of the computer
test('root_test_from_cts',
	sh,
	args: ['-c', test_cmd + ' --gtest_filter=sys_stat.mkfifo'],
	depends: cts_depends,
	protocol: 'gtest',
	env: cts_env + {'CTS_USER': '0'},
)

subdir('tv')
