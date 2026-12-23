#!/usr/bin/env python3
"""Draw docs/boot-check.svg from the results of boot_check.py. No packages needed.

    python3 tools/boot_figure.py docs/boot-check.json docs/boot-check.svg
"""
import json
import sys
from pathlib import Path

INK, GREY, LINE = "#1a1a1a", "#666666", "#dddddd"
OLD, NEW, BAD = "#b9c4d0", "#2f6da8", "#c8553d"
LEFT, RIGHT = 40, 960
SHORT = {"bricked": "bricked", "wrong version runs": "older version runs",
         "damaged image started": "damaged image started",
         "bad switch": "switched to an incomplete image", "lost update": "update lost",
         "stuck": "next update fails", "flash misuse": "flash rules broken",
         "wrong image accepted": "wrong image accepted"}


def text(x, y, s, size=15, fill=INK, anchor="start", weight="normal"):
    return (f'<text x="{x:.1f}" y="{y:.1f}" font-size="{size}" fill="{fill}" '
            f'text-anchor="{anchor}" font-weight="{weight}">{s}</text>')


def rect(x, y, w, h, fill):
    return f'<rect x="{x:.1f}" y="{y:.1f}" width="{w:.1f}" height="{h:.1f}" fill="{fill}"/>'


def phases(result):
    """Name the runs of steps: the slot first, then one pair of steps per new record."""
    steps = result["per step"]
    slot = [i for i, s in enumerate(steps) if s["kind"].endswith("slot")]
    erases = sum(steps[i]["kind"] == "erase slot" for i in slot)
    out = [(0, erases, "erase"), (erases, len(slot), f"write the image, {len(slot) - erases} pages")]
    records = (len(steps) - len(slot)) // 2
    last = "keep new" if result["scenario"] == "good" else "go back"
    for r in range(records):
        name = "switch" if r == 0 else last if r == records - 1 else f"try {r}"
        out.append((len(slot) + 2 * r, len(slot) + 2 * r + 2, name))
    return out


def bars(result, y, title):
    """One bar per flash step: which firmware runs after a power cut in that step."""
    steps, height = result["per step"], 90
    w = (RIGHT - LEFT) / len(steps)
    out = [text(LEFT, y, title, 16, weight="bold")]
    top = y + 14
    for i, s in enumerate(steps):
        parts = ((s["bricked"], BAD), (s["new runs"], NEW), (s["old runs"], OLD))
        at = top
        for count, colour in parts:
            h = height * count / s["cases"]
            if h:
                out.append(rect(LEFT + i * w + 1, at, w - 2, h, colour))
            at += h
    for start, end, name in phases(result):
        a, b = LEFT + start * w + 2, LEFT + end * w - 2
        out.append(f'<path d="M{a:.1f} {top + height + 5} v6 H{b:.1f} v-6" fill="none" stroke="{GREY}"/>')
        out.append(text((a + b) / 2, top + height + 28, name, 13, GREY, "middle"))
    return out


def bug_table(bugs, y):
    out = [text(LEFT, y, "The same sweep on code with a bug planted in it", 16, weight="bold"),
           text(LEFT, y + 26, "planted bug", 13, GREY), text(350, y + 26, "found by power cuts", 13, GREY),
           text(690, y + 26, "found by damaged transfers", 13, GREY)]
    y += 34
    for name, found in bugs.items():
        out.append(f'<line x1="{LEFT}" y1="{y}" x2="{RIGHT}" y2="{y}" stroke="{LINE}"/>')
        rows = 1
        for x, key in ((350, "power cuts"), (690, "bad transfers")):
            r = found.get(key, {})
            seen = [f"{v:,} {SHORT[k]}" for k, v in r.items() if k in SHORT]
            if key == "power cuts" and "fails without a cut" in found:
                seen.append("bricks without any cut too, if the update hangs")
            for n, line in enumerate(seen or ["nothing"]):
                out.append(text(x, y + 20 + 18 * n, line, 14, BAD if seen else GREY))
            rows = max(rows, len(seen))
        out.append(text(LEFT, y + 20, name, 14))
        y += 10 + 18 * rows
    return out, y


def main(source, target):
    r = json.loads(Path(source).read_text())
    one = {s["scenario"]: s for s in r["one cut"]}
    out = [text(LEFT, 34, f"{r['cuts']:,} power-cut cases during a firmware update, {r['bricked']} bricked devices",
                20, weight="bold"),
           text(LEFT, 57, "Simulated flash. One bar is one erase or write step. The bar shows which firmware runs "
                "after the power comes back,", 14, GREY),
           text(LEFT, 75, "over all the places inside that step where the power was cut.", 14, GREY)]
    x = 560
    for colour, name in ((OLD, "old firmware runs"), (NEW, "new firmware runs")):
        out += [rect(x, 91, 14, 14, colour), text(x + 20, 103, name, 14)]
        x += 200
    out += bars(one["good"], 122, "A good update")
    out += bars(one["hangs"], 292, "An update that hangs")
    table, end = bug_table(r["bugs"], 470)
    out += table
    height = end + 16
    Path(target).write_text(
        f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1000 {height}" width="1000" height="{height}" '
        'font-family="Helvetica, Arial, sans-serif">\n<rect width="100%" height="100%" fill="white"/>\n'
        + "\n".join(out) + "\n</svg>\n")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main(*sys.argv[1:])
