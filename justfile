# Run `just` to list recipes. Every recipe runs inside the nix dev shell when
# called from outside it, so the toolchain is always the pinned one.

set shell := ["bash", "-euo", "pipefail", "-c"]

nix := if env_var_or_default("IN_NIX_SHELL", "") == "" { "nix --extra-experimental-features 'nix-command flakes' develop --command" } else { "" }

default:
    @just --list

# Configure (once) and build with gcc
build dir="build" *args="":
    {{nix}} bash -c 'test -d {{dir}} || meson setup {{dir}} {{args}}; ninja -C {{dir}}'

# Build and run every test and example
test dir="build": (build dir)
    {{nix}} meson test -C {{dir}} --print-errorlogs

# Same with clang
clang:
    {{nix}} bash -c 'test -d build-clang || CC=clang CXX=clang++ meson setup build-clang; meson test -C build-clang --print-errorlogs'

# Tests under AddressSanitizer and UndefinedBehaviorSanitizer (clang)
asan:
    {{nix}} bash -c 'test -d build-asan || CC=clang CXX=clang++ meson setup build-asan -Db_sanitize=address,undefined -Db_lundef=false; meson test -C build-asan --print-errorlogs'

# Tests under ThreadSanitizer (clang)
tsan:
    {{nix}} bash -c 'test -d build-tsan || CC=clang CXX=clang++ meson setup build-tsan -Db_sanitize=thread -Db_lundef=false; meson test -C build-tsan --print-errorlogs'

# Release build with optimisations, tests included
release:
    {{nix}} bash -c 'test -d build-release || meson setup build-release -Dbuildtype=release; meson test -C build-release --print-errorlogs'

# Fuzz the serdes decoders with libFuzzer; new crashes land in fuzz/corpus/crashes
fuzz seconds="60":
    {{nix}} bash -c 'test -d build-fuzz || CC=clang CXX=clang++ meson setup build-fuzz -Dfuzz=true -Dtests=false -Dexamples=false -Db_sanitize=address,undefined -Db_lundef=false -Dbuildtype=debugoptimized; ninja -C build-fuzz'
    mkdir -p build-fuzz/corpus/binary build-fuzz/corpus/text fuzz/corpus/crashes
    ./build-fuzz/fuzz/fuzz_serdes_binary -max_total_time={{seconds}} -artifact_prefix=fuzz/corpus/crashes/binary- build-fuzz/corpus/binary fuzz/corpus/binary
    ./build-fuzz/fuzz/fuzz_serdes_text -max_total_time={{seconds}} -artifact_prefix=fuzz/corpus/crashes/text- build-fuzz/corpus/text fuzz/corpus/text

# Regenerate the fuzz seed corpus from fuzz/make_seeds.cpp
seeds: (build "build")
    ./build/fuzz/make_seeds fuzz/corpus

# Line coverage of the library, examples and fuzz targets (gcovr, the dev
# shell's copy, called directly rather than through meson's coverage targets,
# which switch to lcov when one is on PATH): HTML and Cobertura reports in
# build-coverage/meson-logs, and build-coverage/sonarqube.xml (SonarQube
# generic format) for the SonarCloud scan. Template instances of a line are
# merged into one line, and only the source's own branches count: not the
# exception edges gcc adds to every call that may throw, nor branches it
# marks unreachable.
coverage:
    {{nix}} bash -c 'test -d build-coverage || meson setup build-coverage -Db_coverage=true; meson test -C build-coverage --print-errorlogs'
    mkdir -p build-coverage/meson-logs/coveragereport
    {{nix}} gcovr --root . --object-directory build-coverage --exclude 'tests/' --merge-lines --exclude-throw-branches --exclude-unreachable-branches --print-summary --html-details build-coverage/meson-logs/coveragereport/index.html --cobertura build-coverage/meson-logs/coverage.xml --sonarqube build-coverage/sonarqube.xml

# clang-tidy over the library, tests and examples
lint:
    {{nix}} bash -c 'test -d build-clang || CC=clang CXX=clang++ meson setup build-clang; ninja -C build-clang; git ls-files "src/*.cpp" "tests/*.cpp" "examples/*.cpp" "fuzz/*.cpp" | xargs clang-tidy -p build-clang --quiet --warnings-as-errors="*"'

# Reformat all C++ sources
format:
    {{nix}} bash -c 'git ls-files "*.cpp" "*.hpp" | xargs clang-format -i'

# Fail if any C++ source is not formatted
format-check:
    {{nix}} bash -c 'git ls-files "*.cpp" "*.hpp" | xargs clang-format --dry-run --Werror'

# What CI runs
ci: format-check test clang asan tsan release lint
    just fuzz 30
