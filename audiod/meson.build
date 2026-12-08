audiod_inc = include_directories('include')

audiod_core_lib = static_library(
  'bsdbluez_audiod_core',
  files(
    'src/route_state.cpp',
    'src/audio_router.cpp',
  ),
  include_directories: audiod_inc,
  cpp_args: common_cpp_args,
)

audiod_core_dep = declare_dependency(
  link_with: audiod_core_lib,
  include_directories: audiod_inc,
)

if not get_option('msan')
  libpulse_dep = dependency('libpulse', required: true)
  audiod_dbus_dep = dependency('dbus-1', required: true)

  audiod_freebsd_deps = []
  audiod_cpp_args = common_cpp_args
  if host_sys == 'freebsd'
    libmixer = cxx.find_library('mixer', required: false)
    if libmixer.found() and cxx.has_header('mixer.h')
      audiod_freebsd_deps += [libmixer]
      audiod_cpp_args += ['-DBSDBLUEZD_HAVE_FREEBSD_MIXER=1']
    endif
  endif

  bsdbluez_audiod_exe = executable(
    'bsdbluez-audiod',
    files(
      'src/freebsd_sys.cpp',
      'src/pulse_client.cpp',
      'src/dbus_watcher.cpp',
      'src/main.cpp',
    ),
    include_directories: audiod_inc,
    cpp_args: audiod_cpp_args,
    link_args: common_link_args,
    dependencies: [audiod_core_dep, libpulse_dep, audiod_dbus_dep] + audiod_freebsd_deps,
    install: true,
    install_dir: get_option('libexecdir'),
  )

  audiod_conf = configuration_data()
  audiod_conf.set('LIBEXECDIR', prefix / get_option('libexecdir'))

  configure_file(
    input: 'data/org.vaultbsd.BsdBluez.AudioRouter.service.in',
    output: 'org.vaultbsd.BsdBluez.AudioRouter.service',
    configuration: audiod_conf,
    install: true,
    install_dir: get_option('datadir') / 'dbus-1' / 'services',
  )

  configure_file(
    input: 'data/bsdbluez-audiod.desktop.in',
    output: 'bsdbluez-audiod.desktop',
    configuration: audiod_conf,
    install: true,
    install_dir: sysconfdir / 'xdg' / 'autostart',
  )
endif

if get_option('tests')
  subdir('tests')
endif
