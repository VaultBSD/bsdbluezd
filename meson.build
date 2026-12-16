project(
  'bsdbluezd',
  'cpp',
  version: '0.3.3',
  license: 'BSD-3-Clause',
  meson_version: '>=1.1.0',
  default_options: [
    'cpp_std=c++23',
    'warning_level=2',
    'werror=true',
    'b_pie=true',
  ],
)

cxx = meson.get_compiler('cpp')
host_sys = host_machine.system()
src_root = meson.project_source_root()

prefix = get_option('prefix')
libdir = prefix / get_option('libdir')
sysconfdir = get_option('sysconfdir')
if not sysconfdir.startswith('/')
  sysconfdir = prefix / sysconfdir
endif

configdir = get_option('configdir')
if configdir == ''
  configdir = sysconfdir / 'bsdbluezd'
elif not configdir.startswith('/')
  configdir = prefix / configdir
endif

statedir = get_option('statedir')
if not statedir.startswith('/')
  statedir = prefix / statedir
endif

dbus_policy_dir = get_option('dbus_system_policy_dir')
if not dbus_policy_dir.startswith('/')
  dbus_policy_dir = prefix / dbus_policy_dir
endif

dbus_services_dir = get_option('dbus_system_services_dir')
if not dbus_services_dir.startswith('/')
  dbus_services_dir = prefix / dbus_services_dir
endif

polkit_action_dir = get_option('polkit_action_dir')
if not polkit_action_dir.startswith('/')
  polkit_action_dir = prefix / polkit_action_dir
endif

warning_args = cxx.get_supported_arguments([
  '-Wall',
  '-Wextra',
  '-Wpedantic',
  '-Werror',
  '-Wshadow',
  '-Wconversion',
  '-Wformat=2',
  '-Wno-missing-field-initializers',
  '-fno-common',
  '-fstack-protector-strong',
])

project_defines = [
  '-DBSDBLUEZD_VERSION="' + meson.project_version() + '"',
  '-DBSDBLUEZD_DEFAULT_CONFIG_FILE="' + (configdir / 'bsdbluezd.conf') + '"',
  '-DBSDBLUEZD_DEFAULT_STATE_DIR="' + statedir + '"',
]
if host_sys == 'linux'
  project_defines += ['-D_DEFAULT_SOURCE']
endif

common_cpp_args = warning_args + project_defines
common_link_args = cxx.get_supported_link_arguments([
  '-Wl,-z,relro',
  '-Wl,-z,now',
])

if get_option('coverage')
  common_cpp_args += ['-fprofile-instr-generate', '-fcoverage-mapping', '-O0', '-g']
  common_link_args += ['-fprofile-instr-generate']
endif

if get_option('msan')
  msan_flags = ['-fsanitize=memory', '-fsanitize-memory-track-origins=2', '-fno-omit-frame-pointer']
  common_cpp_args += msan_flags
  common_link_args += ['-fsanitize=memory']
endif

inc = include_directories('include', 'src')
threads_dep = dependency('threads')
cli11_dep = dependency('CLI11', include_type: 'system', required: false)
if not cli11_dep.found()
  if cxx.has_header('CLI/CLI.hpp')
    cli11_dep = declare_dependency()
  else
    cli11_dep = dependency('CLI11', fallback: ['cli11', 'cli11_dep'], include_type: 'system', required: true)
  endif
endif

freebsd_deps = []
if host_sys == 'freebsd'
  libcasper = cxx.find_library('casper', required: false)
  libcap_pwd = cxx.find_library('cap_pwd', required: false)
  libcap_grp = cxx.find_library('cap_grp', required: false)
  if (libcasper.found() and libcap_pwd.found() and libcap_grp.found()
      and cxx.has_header('libcasper.h')
      and cxx.has_header('casper/cap_pwd.h') and cxx.has_header('casper/cap_grp.h'))
    casper_dep = declare_dependency(
      dependencies: [libcap_pwd, libcap_grp],
      link_args: ['-Wl,--no-as-needed,-lcasper,--as-needed'],
    )
    freebsd_deps += [casper_dep]
    common_cpp_args += ['-DBSDBLUEZD_HAVE_CASPER=1', '-DWITH_CASPER=1']
  endif

  libbluetooth = cxx.find_library('bluetooth', required: false)
  libsdp = cxx.find_library('sdp', required: false)
  if libbluetooth.found() and libsdp.found() and cxx.has_header('bluetooth.h') and cxx.has_header('sdp.h')
    freebsd_deps += [libbluetooth, libsdp]
    common_cpp_args += ['-DBSDBLUEZD_HAVE_FREEBSD_BT=1']
  endif

  libnetgraph = cxx.find_library('netgraph', required: false)
  if libnetgraph.found() and cxx.has_header('netgraph.h')
    freebsd_deps += [libnetgraph]
    common_cpp_args += ['-DBSDBLUEZD_HAVE_NETGRAPH=1']
  endif
endif

# 1. Pure wire & HCI protocol library (MSan-safe even without MSan-instrumented libdbus)
wire_lib = static_library(
  'bsdbluezd_wire',
  files(
    'src/core/types.cpp',
    'src/core/hci_protocol.cpp',
    'src/core/hcsecd_keys.cpp',
    'src/core/hid_report.cpp',
    'src/core/ble_protocol.cpp',
  ),
  include_directories: inc,
  cpp_args: common_cpp_args,
)
wire_dep = declare_dependency(
  link_with: wire_lib,
  include_directories: inc,
)

# 2. Core domain & persistence library
core_lib = static_library(
  'bsdbluezd_core',
  files(
    'src/core/config.cpp',
    'src/core/device_store.cpp',
    'src/core/agent_registry.cpp',
    'src/core/bluetooth_manager.cpp',
    'src/core/sdp_server.cpp',
  ),
  include_directories: inc,
  cpp_args: common_cpp_args,
  dependencies: [wire_dep, threads_dep, cli11_dep],
)
core_dep = declare_dependency(
  link_with: core_lib,
  dependencies: [wire_dep, threads_dep, cli11_dep],
  include_directories: inc,
)

# 3. FreeBSD / POSIX platform & sandbox layer
platform_lib = static_library(
  'bsdbluezd_platform',
  files(
    'src/platform/devd_monitor.cpp',
    'src/platform/sandbox.cpp',
    'src/platform/freebsd_netgraph_backend.cpp',
  ),
  include_directories: inc,
  cpp_args: common_cpp_args,
  dependencies: [core_dep] + freebsd_deps,
)
platform_dep = declare_dependency(
  link_with: platform_lib,
  dependencies: [core_dep] + freebsd_deps,
  include_directories: inc,
)

if get_option('build_dbus_daemon')
  dbus_dep = dependency('dbus-1')

  dbus_lib = static_library(
    'bsdbluezd_dbus',
    files(
      'src/dbus/dbus_auth.cpp',
      'src/dbus/dbus_codec.cpp',
      'src/dbus/introspect.cpp',
      'src/dbus/dbus_agent_client.cpp',
      'src/dbus/dbus_service.cpp',
      'src/platform/daemon.cpp',
    ),
    include_directories: inc,
    cpp_args: common_cpp_args,
    dependencies: [platform_dep, dbus_dep],
  )
  dbus_svc_dep = declare_dependency(
    link_with: dbus_lib,
    dependencies: [platform_dep, dbus_dep],
    include_directories: inc,
  )

  bsdbluezd_exe = executable(
    'bsdbluezd',
    files('src/main.cpp'),
    include_directories: inc,
    cpp_args: common_cpp_args,
    link_args: common_link_args,
    dependencies: [dbus_svc_dep],
    install: true,
    install_dir: get_option('sbindir'),
  )

  service_conf = configuration_data()
  service_conf.set('SBINDIR', prefix / get_option('sbindir'))

  configure_file(
    input: 'data/dbus/org.bluez.service.in',
    output: 'org.bluez.service',
    configuration: service_conf,
    install: true,
    install_dir: dbus_services_dir,
  )

  install_data(
    'data/bsdbluezd.conf.sample',
    install_dir: configdir,
  )

  install_data(
    'data/dbus/org.bluez.conf',
    install_dir: dbus_policy_dir,
  )

  install_data(
    'data/polkit/org.vaultbsd.bsdbluezd.policy',
    install_dir: polkit_action_dir,
  )

  install_man('data/bsdbluezd.8')
endif

if get_option('tests')
  subdir('tests')
endif

if get_option('applet')
  subdir('applet')
endif

if get_option('fuzz')
  subdir('fuzz')
endif

if get_option('audiod')
  subdir('audiod')
endif
