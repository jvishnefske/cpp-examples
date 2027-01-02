# Serdes fuzzing.
#
# Always: each target is also built with a small replay driver, and the seed
# corpus plus every saved crash (fuzz/corpus/*) runs as a normal test, so the
# targets compile and their properties hold with every compiler and sanitizer.
#
# With -Dfuzz=true (clang only, whole build instrumented): real libFuzzer
# binaries, run with `just fuzz`.

fuzz_common = files('fail.cpp')
targets = {'binary': 'fuzz_serdes_binary.cpp', 'text': 'fuzz_serdes_text.cpp'}
corpus = meson.current_source_dir() / 'corpus'

foreach kind, source : targets
  replay = executable(
    'replay_serdes_' + kind,
    source, 'replay.cpp', fuzz_common,
    dependencies: weave_dep,
  )
  test('fuzz_corpus_' + kind, replay, args: [corpus / kind], suite: 'fuzz', timeout: 120)
endforeach

make_seeds = executable('make_seeds', 'make_seeds.cpp', fuzz_common, dependencies: weave_dep)

# The committed seeds are what make_seeds writes now (`just seeds` rewrites them).
test(
  'fuzz_seeds_current',
  find_program('sh'),
  args: [
    '-c',
    'rm -rf "$3" && "$1" "$3" > /dev/null && for f in "$3"/binary/* "$3"/text/*; do cmp "$f" "$2/${f#"$3"/}" || exit 1; done',
    'sh',
    make_seeds,
    corpus,
    meson.current_build_dir() / 'seeds',
  ],
  suite: 'fuzz',
  timeout: 60,
)

if get_option('fuzz')
  foreach kind, source : targets
    executable(
      'fuzz_serdes_' + kind,
      source, fuzz_common,
      dependencies: weave_dep,
      link_args: ['-fsanitize=fuzzer'],
    )
  endforeach
endif
