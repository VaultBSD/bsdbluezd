fuzz_cpp_args = ['-fsanitize=fuzzer,address,undefined', '-fno-omit-frame-pointer', '-O1', '-g']
fuzz_link_args = ['-fsanitize=fuzzer,address,undefined']

f_hci_eir = executable(
  'fuzz_hci_eir',
  files('fuzz_hci_eir.cpp'),
  include_directories: inc,
  cpp_args: common_cpp_args + fuzz_cpp_args,
  link_args: common_link_args + fuzz_link_args,
  dependencies: [wire_dep],
)

f_hcsecd_cfg = executable(
  'fuzz_hcsecd_config',
  files('fuzz_hcsecd_config.cpp'),
  include_directories: inc,
  cpp_args: common_cpp_args + fuzz_cpp_args,
  link_args: common_link_args + fuzz_link_args,
  dependencies: [wire_dep],
)

if is_variable('applet_model_dep')
  f_applet_parsers = executable(
    'fuzz_applet_parsers',
    files('fuzz_applet_parsers.cpp'),
    cpp_args: common_cpp_args + fuzz_cpp_args + ['-fprebuilt-module-path=' + (meson.project_build_root() / 'applet')],
    link_args: common_link_args + fuzz_link_args,
    dependencies: [applet_model_dep],
  )
endif
