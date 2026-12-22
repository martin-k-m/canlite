#!/bin/sh
# Everything: sanitizer build and tests, a plain optimised build, clang-tidy, cppcheck,
# clang-format. Run from the repository root. Needs cmake, a C++20 compiler, clang-tidy,
# cppcheck and clang-format on the PATH. Takes a few minutes.
set -eu
cd "$(dirname "$0")/.."

echo "== sanitizer build (AddressSanitizer + UBSan) and tests"
cmake -S . -B build-san -DTRACELITE_SANITIZE=ON -DCMAKE_BUILD_TYPE=Debug >/dev/null
cmake --build build-san -j 8
build-san/tracelite_tests

echo "== optimised build, warnings as errors"
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build build -j 8
build/tracelite_tests

echo "== clang-format"
files=$(ls include/tracelite/*.hpp src/*.cpp tests/*.cpp tests/*.hpp bench/*.cpp fuzz/*.cpp)
# shellcheck disable=SC2086
clang-format --dry-run -Werror $files

echo "== cppcheck"
cppcheck --error-exitcode=1 --enable=warning,style,performance,portability --inline-suppr \
  --std=c++20 --suppress=missingIncludeSystem --suppress=unusedFunction --suppress=useStlAlgorithm \
  --quiet -Iinclude src bench fuzz

echo "== clang-tidy"
srcs=$(ls src/*.cpp bench/*.cpp)
# shellcheck disable=SC2086
clang-tidy --quiet -extra-arg=-Wno-unknown-warning-option -p build $srcs

echo "all checks passed"
