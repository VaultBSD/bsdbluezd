t_audiod_router = executable(
  'test_audiod_router',
  files('test_audiod_router.cpp'),
  include_directories: [audiod_inc, include_directories('../../tests')],
  cpp_args: common_cpp_args,
  link_args: common_link_args,
  dependencies: [audiod_core_dep],
)
test('audiod_router', t_audiod_router)
