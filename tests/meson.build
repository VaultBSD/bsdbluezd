test_dbus_conf = configure_file(
  input: 'test_dbus.conf.in',
  output: 'test_dbus.conf',
  copy: true,
)

test_inc = include_directories('..', '../include', '../src')

t_wire = executable(
  'test_msan_wire',
  files('test_msan_wire.cpp'),
  include_directories: test_inc,
  cpp_args: common_cpp_args,
  link_args: common_link_args,
  dependencies: [wire_dep],
)
test('msan_wire', t_wire)

t_config = executable(
  'test_config',
  files('test_config.cpp'),
  include_directories: test_inc,
  cpp_args: common_cpp_args,
  link_args: common_link_args,
  dependencies: [core_dep],
)
test('config', t_config)

t_store = executable(
  'test_device_store',
  files('test_device_store.cpp'),
  include_directories: test_inc,
  cpp_args: common_cpp_args,
  link_args: common_link_args,
  dependencies: [core_dep],
)
test('device_store', t_store)

t_agent = executable(
  'test_agent_registry',
  files('test_agent_registry.cpp'),
  include_directories: test_inc,
  cpp_args: common_cpp_args,
  link_args: common_link_args,
  dependencies: [core_dep],
)
test('agent_registry', t_agent)

t_sdp = executable(
  'test_sdp_server',
  files('test_sdp_server.cpp'),
  include_directories: test_inc,
  cpp_args: common_cpp_args,
  link_args: common_link_args,
  dependencies: [core_dep],
)
test('sdp_server', t_sdp)

t_manager = executable(
  'test_manager',
  files('test_manager.cpp'),
  include_directories: test_inc,
  cpp_args: common_cpp_args,
  link_args: common_link_args,
  dependencies: [platform_dep],
)
test('manager', t_manager)

t_thread = executable(
  'test_threading',
  files('test_threading.cpp'),
  include_directories: test_inc,
  cpp_args: common_cpp_args,
  link_args: common_link_args,
  dependencies: [platform_dep],
)
test('threading', t_thread)

t_devd_sbox = executable(
  'test_devd_sandbox',
  files('test_devd_sandbox.cpp'),
  include_directories: test_inc,
  cpp_args: common_cpp_args,
  link_args: common_link_args,
  dependencies: [platform_dep],
)
test('devd_sandbox', t_devd_sbox)

t_bench = executable(
  'bench_profile',
  files('bench_profile.cpp'),
  include_directories: test_inc,
  cpp_args: common_cpp_args,
  link_args: common_link_args,
  dependencies: [platform_dep, cli11_dep],
)
test('bench_profile', t_bench)

if get_option('build_dbus_daemon')
  t_auth = executable(
    'test_auth_unit',
    files('test_auth_unit.cpp'),
    include_directories: test_inc,
    cpp_args: common_cpp_args,
    link_args: common_link_args,
    dependencies: [dbus_svc_dep],
  )
  test('auth_unit', t_auth)

  t_dbus = executable(
    'test_dbus_integration',
    files('test_dbus_integration.cpp'),
    include_directories: test_inc,
    cpp_args: common_cpp_args + ['-DBSDBLUEZD_TEST_DBUS_CONF="' + (meson.current_build_dir() / 'test_dbus.conf') + '"'],
    link_args: common_link_args,
    dependencies: [dbus_svc_dep],
  )
  test('dbus_integration', t_dbus, timeout: 60)
endif
