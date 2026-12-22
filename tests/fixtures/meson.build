# this linker does not support the TLS descriptors of x86
fixture_args = {
	'link_args': ['-nostdlib', '-Wl,-z,separate-code'],
	'c_args': ['-fno-stack-protector'] + cc.get_supported_arguments('-mtls-dialect=gnu'),
	'override_options': ['b_sanitize=none', 'b_lundef=false'],
}

subdir('stub')
fixture_cycle_b = shared_library('fixture_cycle_b', 'cycle_b.c', link_with: cycle_stub, kwargs: fixture_args)
fixture_basic = shared_library('fixture_basic', 'basic.c', kwargs: fixture_args)
fixture_missing = shared_library('fixture_missing', 'missing.c', link_with: fixture_basic, kwargs: fixture_args)
fixture_scope = []
foreach scope : ['1', '2']
	fixture_scope += shared_library('fixture_scope_' + scope, 'scope.c',
		link_args: fixture_args['link_args'],
		c_args: fixture_args['c_args'] + ('-DSCOPE=' + scope),
		override_options: fixture_args['override_options'],
	)
endforeach
fixtures = [
	fixture_basic,
	fixture_cycle_b,
	fixture_missing,
	fixture_scope,
	shared_library('fixture_scope_user', 'scope_user.c', link_with: fixture_scope, kwargs: fixture_args),
	shared_library('fixture_guest', 'guest.c', kwargs: fixture_args),
	shared_library('fixture_optional', 'optional.c',
		link_with: [fixture_missing, fixture_basic],
		link_args: fixture_args['link_args'],
		c_args: fixture_args['c_args'],
		override_options: fixture_args['override_options'] + 'b_asneeded=false',
	),
	shared_library('fixture_cycle_a', 'cycle_a.c', link_with: fixture_cycle_b, kwargs: fixture_args),
	shared_library('fixture_user', 'user.c', link_with: fixture_basic, kwargs: fixture_args),
	shared_library('fixture_thread_exit', 'thread_exit.c', kwargs: fixture_args),
	shared_library('fixture_wrapper', 'wrapper.c', kwargs: fixture_args),
	shared_library('fixture_one_segment', 'one_segment.c',
		link_args: ['-nostdlib', '-Wl,-z,noseparate-code'],
		c_args: fixture_args['c_args'],
		override_options: fixture_args['override_options'],
	),
	shared_library('fixture_nodelete', 'nodelete.c',
		link_args: fixture_args['link_args'] + '-Wl,-z,nodelete',
		c_args: fixture_args['c_args'],
		override_options: fixture_args['override_options'],
	),
]

# only LLD writes the Android format, so the packed test does nothing without it
lld = find_program('ld.lld', required: false)
if lld.found()
	packed_objects = static_library('packed', 'packed.c', pic: true, c_args: fixture_args['c_args'], override_options: fixture_args['override_options'])
	foreach format : ['android', 'relr', 'android+relr']
		name = 'libfixture_packed_' + format.replace('+', '_') + '.so'
		fixtures += custom_target(name,
			input: [packed_objects, fixture_basic],
			output: name,
			command: [lld, '-shared', '--hash-style=both', '--use-android-relr-tags', '--pack-dyn-relocs=' + format,
				'-soname', name, '-o', '@OUTPUT@', '--whole-archive', '@INPUT0@', '--no-whole-archive', '@INPUT1@'],
			build_by_default: true,
		)
	endforeach
endif
fixtures_dir = meson.current_build_dir()
