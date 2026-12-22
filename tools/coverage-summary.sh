#!/bin/sh
# Prints "file  percent  of lines" for each source file, from gcov data that a
# test run left in the coverage build folder.
# Usage: tools/coverage-summary.sh BUILD_COV_DIR file.c ...
set -u
dir=$1
shift
total_hit=0
total_lines=0
for f in "$@"; do
    d=$(dirname "$f")
    out=$(gcov -n -o "$dir/$d" "$f" 2>/dev/null | grep -A1 "^File '$f'" | tail -1)
    # out looks like: Lines executed:97.50% of 200
    pct=$(echo "$out" | sed 's/Lines executed:\([0-9.]*\)%.*/\1/')
    lines=$(echo "$out" | sed 's/.* of //')
    [ -n "$pct" ] && [ -n "$lines" ] || continue
    printf '%-28s %6s%% of %s lines\n' "$f" "$pct" "$lines"
    hit=$(echo "$pct $lines" | awk '{printf "%d", ($1 * $2 / 100) + 0.5}')
    total_hit=$((total_hit + hit))
    total_lines=$((total_lines + lines))
done
if [ "$total_lines" -gt 0 ]; then
    echo "$total_hit $total_lines" | awk '{printf "%-28s %6.1f%% of %d lines\n", "TOTAL", $1 * 100 / $2, $2}'
fi
