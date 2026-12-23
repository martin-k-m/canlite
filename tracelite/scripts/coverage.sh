#!/bin/sh
# Line coverage of src/ and include/tracelite/ by the unit tests (gcc and gcov).
# Needs cmake, g++ and gcov. Run from anywhere; builds in build-cov/ (not committed).
set -eu
cd "$(dirname "$0")/.."
cmake -S . -B build-cov -DCMAKE_BUILD_TYPE=Debug -DTRACELITE_BUILD_BENCH=OFF \
  -DCMAKE_CXX_FLAGS="--coverage -O0" >/dev/null
find build-cov -name '*.gcda' -delete
cmake --build build-cov -j 4
build-cov/tracelite_tests
python3 scripts/cov_merge.py build-cov "$@"
