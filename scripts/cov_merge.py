#!/usr/bin/env python3
"""Line coverage from gcov data, merged over all translation units.

Usage: scripts/cov_merge.py BUILD_DIR
Reads every .gcda file under BUILD_DIR with `gcov --json-format --stdout`, keeps the
files under src/ and include/tracelite/ (headers are counted once, with the counts of
all translation units added), and prints lines executed per file and in total.
A line counts as executed when it ran at least once in any translation unit.
"""
import json
import os
import subprocess
import sys


def main():
    build = sys.argv[1]
    gcdas = []
    for root, _, files in os.walk(build):
        gcdas += [os.path.join(root, f) for f in files if f.endswith(".gcda")]
    lines = {}  # file -> {line_number: count}
    for g in sorted(gcdas):
        r = subprocess.run(["gcov", "--json-format", "--stdout", g], capture_output=True, text=True)
        for chunk in r.stdout.splitlines():
            chunk = chunk.strip()
            if not chunk.startswith("{"):
                continue
            doc = json.loads(chunk)
            for f in doc.get("files", []):
                name = os.path.normpath(f["file"])
                if os.path.isabs(name):
                    name = os.path.relpath(name)   # CMake passes absolute source paths
                if name.startswith("..") or not (name.startswith("src/") or name.startswith("include/tracelite/")):
                    continue
                per = lines.setdefault(name, {})
                for ln in f["lines"]:
                    per[ln["line_number"]] = per.get(ln["line_number"], 0) + ln["count"]
    total = hit = 0
    for name in sorted(lines):
        n = len(lines[name])
        h = sum(1 for c in lines[name].values() if c > 0)
        total += n
        hit += h
        print(f"{name:34s} {100.0 * h / n:6.1f}% of {n} lines")
    if total:
        print(f"{'TOTAL':34s} {100.0 * hit / total:6.1f}% of {total} lines")
    missing = {n: sorted(l for l, c in v.items() if c == 0) for n, v in lines.items()}
    if len(sys.argv) > 2 and sys.argv[2] == "--missing":
        for n, ls in sorted(missing.items()):
            if ls:
                print(f"not executed in {n}: {ls}")


main()
