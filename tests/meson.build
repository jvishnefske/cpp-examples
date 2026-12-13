catch2 = dependency('catch2-with-main', version: '>=3.0')

unit_tests = [
  'function',
  'task_runtime',
  'channel',
  'flow',
  'topic',
  'actor',
  'machine',
  'serdes',
  'net',
  'firewall',
]

foreach name : unit_tests
  exe = executable(
    'test_' + name,
    'test_' + name + '.cpp',
    dependencies: [weave_dep, catch2],
  )
  test(name, exe, timeout: 120)
endforeach
