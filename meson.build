project(
  'weave',
  'cpp',
  version: '0.1.0',
  meson_version: '>=1.3.0',
  default_options: [
    'cpp_std=c++20',
    'warning_level=3',
    'werror=true',
    'b_ndebug=if-release',
  ],
)

cpp = meson.get_compiler('cpp')

extra_warnings = cpp.get_supported_arguments(
  '-Wconversion',
  '-Wsign-conversion',
  '-Wshadow',
  '-Wnon-virtual-dtor',
  '-Wold-style-cast',
  '-Wcast-align',
  '-Woverloaded-virtual',
  '-Wdouble-promotion',
  '-Wimplicit-fallthrough',
)
add_project_arguments(extra_warnings, language: 'cpp')

# A fuzzing build instruments everything, the library included, for coverage.
# Configure it with -Db_sanitize=address,undefined too (see `just fuzz`).
if get_option('fuzz')
  if cpp.get_id() != 'clang'
    error('-Dfuzz=true needs clang (libFuzzer)')
  endif
  add_project_arguments('-fsanitize=fuzzer-no-link', language: 'cpp')
endif

threads = dependency('threads')


# Boost.Asio is header-only and private to the library: it is a dependency of
# the static library, never of weave_dep, so user code cannot see it.
boost = dependency('boost', version: '>=1.83', required: false, include_type: 'system')
if not boost.found()
  if not cpp.has_header('boost/asio.hpp')
    error('Boost (header-only Asio) is required; run inside `nix develop`')
  endif
  boost = declare_dependency()
endif

inc = include_directories('include')

weave_lib = static_library(
  'weave',
  'src/runtime.cpp',
  'src/serdes.cpp',
  'src/net.cpp',
  'src/io.cpp',
  include_directories: inc,
  dependencies: [boost, threads],
  cpp_args: ['-DBOOST_ASIO_NO_DEPRECATED'],
  install: true,
)

weave_dep = declare_dependency(
  link_with: weave_lib,
  include_directories: inc,
  dependencies: threads,
)

pkg = import('pkgconfig')
pkg.generate(
  weave_lib,
  description: 'Actors, streams, pub/sub, request/response, state machines and serdes on C++20 coroutines',
)
meson.override_dependency('weave', weave_dep)

install_subdir('include/weave', install_dir: get_option('includedir'))

if get_option('tests')
  subdir('tests')
endif

if get_option('examples')
  subdir('examples')
endif

if get_option('tests') or get_option('fuzz')
  subdir('fuzz')
endif
