t_applet_model = executable(
  'test_applet_model',
  files('test_applet_model.cpp'),
  cpp_args: common_cpp_args + ['-fprebuilt-module-path=' + mods_dir],
  link_args: common_link_args,
  dependencies: [applet_model_dep],
)
test('applet_model', t_applet_model)

if not get_option('msan')
  applet_test_deps = [applet_dep]
  applet_test_cpp_args = qt_mod_impl_args + ['-DBSDBLUEZD_APPLET_BIN="' + bsdbluez_applet_exe.full_path() + '"']
  if get_option('build_dbus_daemon')
    applet_test_deps += [dbus_svc_dep]
    applet_test_cpp_args += ['-DBSDBLUEZD_HAVE_DAEMON_CORE=1']
    if is_variable('test_dbus_conf')
      applet_test_cpp_args += ['-DBSDBLUEZD_TEST_DBUS_CONF="' + (meson.project_build_root() / 'tests' / 'test_dbus.conf') + '"']
    else
      test_dbus_conf_applet = configure_file(
        input: '../../tests/test_dbus.conf.in',
        output: 'test_dbus.conf',
        copy: true,
      )
      applet_test_cpp_args += ['-DBSDBLUEZD_TEST_DBUS_CONF="' + (meson.current_build_dir() / 'test_dbus.conf') + '"']
    endif
  endif

  moc_test_dbus_inc = custom_target(
    'moc_test_applet_dbus_inc',
    input: files('test_applet_dbus.cpp'),
    output: 'moc_test_applet_dbus.inc',
    command: [py_prog, gen_moc_inc, moc_prog, '@INPUT@', '@OUTPUT@'] + qt_moc_flags,
  )

  t_applet_dbus = executable(
    'test_applet_dbus',
    [files('test_applet_dbus.cpp'), moc_test_dbus_inc],
    include_directories: [inc, include_directories('.', '../..')],
    cpp_args: applet_test_cpp_args + ['-I' + meson.current_build_dir()],
    link_args: common_link_args,
    dependencies: applet_test_deps,
  )
  test('applet_dbus', t_applet_dbus, suite: ['qt'], env: ['QT_QPA_PLATFORM=offscreen'], timeout: 60)

  t_applet_ui = executable(
    'test_applet_ui',
    files('test_applet_ui.cpp'),
    cpp_args: qt_mod_impl_args + ['-DBSDBLUEZD_APPLET_BIN="' + bsdbluez_applet_exe.full_path() + '"'],
    link_args: common_link_args,
    dependencies: [applet_dep],
  )
  test('applet_ui', t_applet_ui, suite: ['qt'], env: ['QT_QPA_PLATFORM=offscreen'], timeout: 60)

  t_applet_bench = executable(
    'bench_applet',
    files('bench_applet.cpp'),
    cpp_args: qt_mod_impl_args,
    link_args: common_link_args,
    dependencies: [applet_dep, cli11_dep],
  )
  test('applet_bench_smoke', t_applet_bench, suite: ['qt', 'bench'], args: ['--quick'], env: ['QT_QPA_PLATFORM=offscreen'], timeout: 60)
endif
