py_prog = find_program('python3', required: true)
compile_cppm = files('../tools/compile_cppm.py')
gen_moc_inc = files('../tools/gen_moc_inc.py')

mods_dir = meson.current_build_dir()
meta_dir = mods_dir / 'modmeta'

opt_level = get_option('optimization')
opt_flags = []
if not get_option('coverage')
  if opt_level == '0'
    opt_flags = ['-O0']
  elif opt_level == '1'
    opt_flags = ['-O1']
  elif opt_level == '2'
    opt_flags = ['-O2']
  elif opt_level == '3'
    opt_flags = ['-O3']
  elif opt_level == 's'
    opt_flags = ['-Os']
  endif
endif

dbg_flags = get_option('debug') and not get_option('coverage') ? ['-g'] : []

san_flags = []
san_opt = get_option('b_sanitize')
if san_opt != 'none' and san_opt != ''
  san_flags = ['-fsanitize=' + san_opt, '-fno-omit-frame-pointer']
endif

pure_mod_flags = (
  cxx.cmd_array()
  + ['-std=c++23', '-fPIC', '-pthread']
  + common_cpp_args
  + opt_flags
  + dbg_flags
  + san_flags
  + ['-fprebuilt-module-path=' + mods_dir]
)

cppm_consumer_flags = [
  '-DQT_NO_KEYWORDS',
  '-fprebuilt-module-path=' + mods_dir,
]

# 1. Pure C++20 module: bsdbluez.applet.types
types_pcm = custom_target(
  'applet_types_pcm',
  input: files('src/types.cppm'),
  output: 'bsdbluez.applet.types.pcm',
  depfile: 'bsdbluez.applet.types.d',
  command: [
    py_prog, compile_cppm,
    '--mode', 'pcm',
    '--depfile', '@DEPFILE@',
    '--meta', meta_dir / 'types.mod.json',
    '--in', '@INPUT@',
    '--out', '@OUTPUT@',
    '--',
  ] + pure_mod_flags,
)
types_obj = custom_target(
  'applet_types_obj',
  input: types_pcm,
  output: 'bsdbluez.applet.types.pcm.o',
  command: [
    py_prog, compile_cppm,
    '--mode', 'obj',
    '--in', '@INPUT@',
    '--out', '@OUTPUT@',
    '--',
  ] + pure_mod_flags,
)

# 2. Pure C++20 module: bsdbluez.applet.model
model_pcm = custom_target(
  'applet_model_pcm',
  input: files('src/model.cppm'),
  output: 'bsdbluez.applet.model.pcm',
  depfile: 'bsdbluez.applet.model.d',
  depends: [types_pcm],
  command: [
    py_prog, compile_cppm,
    '--mode', 'pcm',
    '--depfile', '@DEPFILE@',
    '--meta', meta_dir / 'model.mod.json',
    '--in', '@INPUT@',
    '--out', '@OUTPUT@',
    '--',
  ] + pure_mod_flags,
)
model_obj = custom_target(
  'applet_model_obj',
  input: model_pcm,
  output: 'bsdbluez.applet.model.pcm.o',
  command: [
    py_prog, compile_cppm,
    '--mode', 'obj',
    '--in', '@INPUT@',
    '--out', '@OUTPUT@',
    '--',
  ] + pure_mod_flags,
)

types_pcm_dep = declare_dependency(
  sources: [types_pcm],
  compile_args: ['-fprebuilt-module-path=' + mods_dir],
)

applet_model_lib = static_library(
  'bsdbluez_applet_model',
  [types_obj, model_obj, 'src/cli.cpp'],
  cpp_args: common_cpp_args + ['-fprebuilt-module-path=' + mods_dir],
  dependencies: [threads_dep, cli11_dep, types_pcm_dep],
)

applet_model_dep = declare_dependency(
  link_with: applet_model_lib,
  sources: [types_pcm, model_pcm],
  dependencies: [threads_dep],
  compile_args: ['-fprebuilt-module-path=' + mods_dir],
)

if not get_option('msan')
  qt6_dep = dependency('qt6', modules: ['Core', 'Gui', 'Widgets', 'DBus'], include_type: 'system', required: true)
  qt6_libexecdir = qt6_dep.get_variable(pkgconfig: 'libexecdir', default_value: '')
  moc_candidates = []
  if qt6_libexecdir != ''
    moc_candidates += [qt6_libexecdir / 'moc']
  endif
  moc_candidates += [
    '/usr/lib/qt6/moc',
    '/usr/local/libexec/qt6/moc',
    '/usr/lib64/qt6/libexec/moc',
    'moc-qt6',
    'moc',
  ]
  moc_prog = find_program(moc_candidates, required: true)

  pkg_res = run_command('pkg-config', '--cflags', 'Qt6Core', 'Qt6Gui', 'Qt6Widgets', 'Qt6DBus', check: true)
  raw_qt_tokens = pkg_res.stdout().strip().split()
  qt_sys_cflags = []
  qt_moc_flags = []
  idx = 0
  foreach tok : raw_qt_tokens
    if tok.startswith('-I')
      inc_dir = tok.substring(2)
      qt_sys_cflags += ['-isystem', inc_dir]
      qt_moc_flags += [tok]
    elif tok.startswith('-D')
      qt_sys_cflags += [tok]
      qt_moc_flags += [tok]
    endif
    idx += 1
  endforeach

  qt_debug_flags = (get_option('debug') and get_option('b_ndebug') != 'true') ? ['-DQT_DEBUG'] : []
  qt_mod_flags = pure_mod_flags + qt_debug_flags + ['-DQT_NO_KEYWORDS'] + qt_sys_cflags + ['-I' + mods_dir]
  qt_mod_impl_args = common_cpp_args + cppm_consumer_flags + qt_sys_cflags + ['-I' + mods_dir]

  # 3. Unified Qt6 C++20 module: bsdbluez.applet.qt (with single MOC output)
  moc_qt_applet_inc = custom_target(
    'moc_qt_applet_inc',
    input: files('src/qt_applet.cppm'),
    output: 'moc_qt_applet.inc',
    command: [py_prog, gen_moc_inc, moc_prog, '@INPUT@', '@OUTPUT@'] + qt_moc_flags,
  )
  qt_applet_pcm = custom_target(
    'applet_qt_pcm',
    input: files('src/qt_applet.cppm'),
    output: 'bsdbluez.applet.qt.pcm',
    depfile: 'bsdbluez.applet.qt.d',
    depends: [types_pcm, model_pcm, moc_qt_applet_inc],
    command: [
      py_prog, compile_cppm,
      '--mode', 'pcm',
      '--depfile', '@DEPFILE@',
      '--meta', meta_dir / 'qt_applet.mod.json',
      '--in', '@INPUT@',
      '--out', '@OUTPUT@',
      '--',
    ] + qt_mod_flags,
  )
  qt_applet_obj = custom_target(
    'applet_qt_obj',
    input: qt_applet_pcm,
    output: 'bsdbluez.applet.qt.pcm.o',
    command: [
      py_prog, compile_cppm,
      '--mode', 'obj',
      '--in', '@INPUT@',
      '--out', '@OUTPUT@',
      '--',
    ] + qt_mod_flags,
  )

  mod_pcm_dep = declare_dependency(
    sources: [types_pcm, model_pcm, qt_applet_pcm],
  )

  applet_lib = static_library(
    'bsdbluez_applet_core',
    [
      'src/dbus_types.cpp',
      'src/icon_renderer.cpp',
      'src/backend.cpp',
      'src/bluez_client.cpp',
      'src/bluez_agent.cpp',
      'src/dbusmenu.cpp',
      'src/sni.cpp',
      'src/main_window.cpp',
      'src/audio_router.cpp',
      'src/controller.cpp',
      qt_applet_obj,
    ],
    cpp_args: qt_mod_impl_args,
    dependencies: [qt6_dep, threads_dep, mod_pcm_dep, applet_model_dep],
  )

  applet_dep = declare_dependency(
    link_with: applet_lib,
    dependencies: [qt6_dep, threads_dep, mod_pcm_dep, applet_model_dep],
    compile_args: cppm_consumer_flags + qt_sys_cflags,
  )

  bsdbluez_applet_exe = executable(
    'bsdbluez-applet',
    files('src/main.cpp'),
    cpp_args: qt_mod_impl_args,
    link_args: common_link_args,
    dependencies: [applet_dep],
    install: true,
    install_dir: get_option('bindir'),
  )

  desktop_conf = configuration_data()
  desktop_conf.set('BINDIR', prefix / get_option('bindir'))

  configure_file(
    input: 'data/bsdbluez-applet.desktop.in',
    output: 'bsdbluez-applet.desktop',
    configuration: desktop_conf,
    install: true,
    install_dir: get_option('datadir') / 'applications',
  )

  configure_file(
    input: 'data/bsdbluez-applet-autostart.desktop.in',
    output: 'bsdbluez-applet-autostart.desktop',
    configuration: desktop_conf,
    install: true,
    install_dir: sysconfdir / 'xdg' / 'autostart',
  )

  install_man('data/bsdbluez-applet.1')
endif

if get_option('tests')
  subdir('tests')
endif
