# Every example checks its own result and exits non-zero on a wrong answer, so
# each one also runs as a test.
examples = [
  'actor_counter',
  'task_chain',
  'prices',
  'sensor_kalman',
  'particles',
  'backpressure',
  'lifetimes',
  'door_machine',
  'serdes_roundtrip',
  'udp_echo',
]

foreach name : examples
  exe = executable(name, name + '.cpp', dependencies: weave_dep)
  test('example_' + name, exe, suite: 'examples', timeout: 120)
endforeach

stdin_lines = executable('stdin_lines', 'stdin_lines.cpp', dependencies: weave_dep)
sh = find_program('sh')
test(
  'example_stdin_lines',
  sh,
  args: [
    '-c',
    'printf "the quick\\nbrown fox jumps\\n" | "$1" | grep -q "2 lines, 5 words, longest line 15"',
    'sh',
    stdin_lines,
  ],
  suite: 'examples',
  timeout: 60,
)
