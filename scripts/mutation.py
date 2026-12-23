#!/usr/bin/env python3
"""Mutation check: do the unit tests notice when the code is wrong?

Each entry is one deliberate bug (a text replacement in one file). The script copies
the repository to a scratch folder, builds it once, then for every mutant plants the
bug, rebuilds, runs the tests and reports "caught" if the build still works and a
test fails, "NOT CAUGHT" if every test passes, or "does not build" (not counted).

One candidate was dropped as an equivalent mutant: raising the 29-bit id limit in the
parser changes nothing, because ids from 0x20000000 to 0x3FFFFFFF carry the error-frame
flag and never reach that comparison.

The bugs are chosen by hand from comparisons, limits and constants in the rules, the
parser, the statistics and the ring buffer. "All caught" means the tests are
sensitive to these mistakes and says nothing about mistakes nobody thought of.

Usage: scripts/mutation.py [name ...]     Needs cmake and a C++20 compiler.
"""
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

MUTANTS = [
    ("time-order-strict", "src/rules.cpp", "if (it != last_.end() && t < it->second) {", "if (it != last_.end() && t <= it->second) {"),
    ("time-order-never-caps", "src/rules.cpp", "if (reported_ < kMaxReports) {", "if (reported_ < kMaxReports + 1000) {"),
    ("rate-window-boundary", "src/rules.cpp", "span <= s.limit.window", "span < s.limit.window"),
    ("rate-count-boundary", "src/rules.cpp", "s.times.size() > s.limit.max_count", "s.times.size() >= s.limit.max_count"),
    ("period-late-boundary", "src/rules.cpp", "gap > period + tol", "gap >= period + tol"),
    ("period-early-boundary", "src/rules.cpp", "gap < period - tol", "gap <= period - tol"),
    ("period-silence-limit", "src/rules.cpp", "silent > period + tol", "silent > period + tol + period"),
    ("storm-window-boundary", "src/rules.cpp", "span <= config_.storm_window", "span < config_.storm_window"),
    ("storm-count-boundary", "src/rules.cpp", "iface.error_times.size() >= n", "iface.error_times.size() > n"),
    ("dup-periodic-upper-limit", "src/rules.cpp", "*hi <= 2 * median", "*hi <= 4 * median"),
    ("dup-periodic-lower-limit", "src/rules.cpp", "*lo * 2 >= median", "*lo * 4 >= median"),
    ("dup-early-fraction", "src/rules.cpp", "gap < s.learned_period / 4", "gap < s.learned_period / 2"),
    ("dup-early-share", "src/rules.cpp", "s.early_total * 5 >= s.frames_since_learned", "s.early_total * 2 >= s.frames_since_learned"),
    ("dup-min-early-frames", "src/rules.cpp", "s.early_total >= 3", "s.early_total >= 1"),
    ("i2c-clock-slack", "src/rules.cpp", "config_.i2c_max_khz * 1.05", "config_.i2c_max_khz * 2.0"),
    ("i2c-stretch-window", "src/rules.cpp", "bus.recent.size() >= 8", "bus.recent.size() >= 3"),
    ("parse-11bit-limit", "src/parse.cpp", "!extended && id > 0x7FFU", "!extended && id > 0x800U"),
    ("parse-remote-length", "src/parse.cpp", "length > 8)", "length > 9)"),
    ("parse-microseconds", "src/parse.cpp", "seconds * 1000000 + micros", "seconds * 100000 + micros"),
    ("stats-sample-sd", "include/tracelite/stats.hpp", "m2_ / static_cast<double>(count_ - 1)", "m2_ / static_cast<double>(count_)"),
    ("stats-min-wrong-way", "include/tracelite/stats.hpp", "x < min_ ? x : min_", "x > min_ ? x : min_"),
    ("ring-no-overwrite-advance", "include/tracelite/ring_buffer.hpp", "if (size_ == N) {\n            head_ = (head_ + 1) % N;", "if (size_ == N) {\n            head_ = (head_ + 2) % N;"),
    ("ring-index-ignores-head", "include/tracelite/ring_buffer.hpp", "return data_[(head_ + index) % N];", "return data_[index % N];"),
    ("dbc-motorola-bit-order", "src/decode.cpp", "raw = (raw << 1U) | bit(n);", "raw = (raw << 1U) | bit(n ^ 7U);"),
    ("dbc-motorola-length", "src/decode.cpp", "return first + s.length - 1;", "return first + s.length;"),
    ("dbc-sign-only-below-32", "src/decode.cpp", "s.length < 64 &&", "s.length < 32 &&"),
    ("dbc-short-frame-boundary", "src/decode.cpp", "if (bytes_needed(signal) > data.size()) {", "if (bytes_needed(signal) >= data.size()) {"),
    ("dbc-range-no-slack", "src/decode.cpp", "value > s.maximum + slack;", "value > s.maximum;"),
    ("dbc-range-zero-zero", "include/tracelite/dbc.hpp", "minimum != 0.0 || maximum != 0.0", "minimum != 0.0 && maximum != 0.0"),
    ("dbc-ignore-extended", "src/decode.cpp", "dbc_->find(frame.id, frame.extended)", "dbc_->find(frame.id, false)"),
    ("dbc-report-every-frame", "src/decode.cpp", "if (!state.outside) {", "if (r.outside) {"),
    ("dbc-fit-check", "src/dbc.cpp", "bytes_needed(s) > message.size", "bytes_needed(s) > message.size + 1"),
    ("dbc-float-accepted", "src/dbc.cpp", "if (type != 0) {", "if (type > 1) {"),
    ("dbc-bad-line-ignored", "src/dbc.cpp", "} else if (in_block) {", "} else if (in_block && keyword.empty()) {"),
]


def run(cmd, cwd, timeout=None):
    return subprocess.run(cmd, cwd=cwd, capture_output=True, text=True, timeout=timeout)


def run_tests(tree):
    """Exit code of the unit tests; a mutant that makes them loop forever counts as caught."""
    run_tests.hung = False
    try:
        return run(["build/tracelite_tests"], tree, timeout=60).returncode
    except subprocess.TimeoutExpired:
        run_tests.hung = True
        return 1


def main():
    wanted = set(sys.argv[1:])
    work = tempfile.mkdtemp(prefix="tracelite-mut.")
    tree = os.path.join(work, "tree")
    try:
        shutil.copytree(ROOT, tree, ignore=shutil.ignore_patterns(".git", "build*"))
        r = run(["cmake", "-S", ".", "-B", "build", "-DCMAKE_BUILD_TYPE=Release", "-DTRACELITE_BUILD_BENCH=OFF"], tree)
        if r.returncode != 0:
            print(r.stdout + r.stderr)
            sys.exit(2)
        r = run(["cmake", "--build", "build", "-j", "4"], tree)
        if r.returncode != 0 or run(["build/tracelite_tests"], tree).returncode != 0:
            print("the unmodified tree does not build or does not pass")
            sys.exit(2)
        caught = missed = invalid = 0
        for name, path, find, repl in MUTANTS:
            if wanted and name not in wanted:
                continue
            full = os.path.join(tree, path)
            original = open(full).read()
            if original.count(find) != 1:
                print(f"MUTANT {name}: text found {original.count(find)} times (want 1)")
                invalid += 1
                continue
            open(full, "w").write(original.replace(find, repl))
            b = run(["cmake", "--build", "build", "-j", "4"], tree)
            if b.returncode != 0:
                print(f"MUTANT {name}: does not build")
                invalid += 1
            elif run_tests(tree) != 0:
                print(f"MUTANT {name}: caught" + (" (the tests hang: killed after 60 s)" if run_tests.hung else ""))
                caught += 1
            else:
                print(f"MUTANT {name}: NOT CAUGHT")
                missed += 1
            open(full, "w").write(original)
        print(f"{caught} caught, {missed} not caught, {invalid} invalid")
        sys.exit(1 if (missed or invalid) else 0)
    finally:
        shutil.rmtree(work, ignore_errors=True)


main()
