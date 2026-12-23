#!/usr/bin/env python3
"""Draw docs/can-rta.svg from the results of can_rta_check.py. No packages needed.

    python3 tools/can_rta_figure.py docs/can-rta.json docs/can-rta.svg
"""
import json
import sys
from pathlib import Path

WIDTH, HEIGHT = 1000, 760
INK, GREY, LIGHT = "#1a1a1a", "#666666", "#dddddd"
FILL = {"A": "#9fb8d3", "B": "#d5dce4", "C": "#c8553d"}
CURVES = (    # name in the results, label, colour, label position (x in %, y in share)
    ("random, paper bound", "random start times", "#4a78a8", (43, 0.62)),
    ("critical, paper bound", "worst-case release", "#c8553d", (84, 0.40)),
    ("critical, measured bound", "worst-case release, real frame lengths in the bound",
     "#1a1a1a", (100, 1.03)),
)


def text(x, y, s, size=15, fill=INK, anchor="start", weight="normal"):
    return (f'<text x="{x:.1f}" y="{y:.1f}" font-size="{size}" fill="{fill}" '
            f'text-anchor="{anchor}" font-weight="{weight}">{s}</text>')


def line(x1, y1, x2, y2, stroke=INK, width=1.5, extra=""):
    return (f'<line x1="{x1:.1f}" y1="{y1:.1f}" x2="{x2:.1f}" y2="{y2:.1f}" '
            f'stroke="{stroke}" stroke-width="{width}" {extra}/>')


def timeline(e):
    """The published example as it ran on the simulated bus."""
    left, right, top = 60, 960, 110
    last = max(end for _, _, end in e["frames"])
    x = lambda ns: left + (right - left) * ns / last
    out = [text(20, 32, "Three messages on the simulated CAN bus: the second C waits longer than the first",
                18, weight="bold"),
           text(20, 54, f"125 kbit/s, {e['frame bits']}-bit frames, all queued at 0. "
                "A is the most urgent, C the least.", 14, GREY)]
    previous = 0
    for name, _, end in e["frames"]:
        out.append(f'<rect x="{x(previous):.1f}" y="{top}" width="{x(end) - x(previous):.1f}" height="44" '
                   f'fill="{FILL[name]}" stroke="white" stroke-width="2"/>')
        out.append(text((x(previous) + x(end)) / 2, top + 29, name, 18,
                        "white" if name == "C" else INK, "middle", "bold"))
        previous = end
    for name in "AB":
        for queued in [q for n, q, _ in e["frames"] if n == name and q > 0]:
            out.append(line(x(queued), top - 22, x(queued), top - 3, GREY, 1.5, 'marker-end="url(#a)"'))
            out.append(text(x(queued), top - 27, "A queued" if name == "A" else "B, C queued", 13, GREY, "middle"))
    y = top + 74
    c_runs = [(q, end) for n, q, end in e["frames"] if n == "C"]
    for number, (queued, end) in enumerate(c_runs, 1):
        out += [line(x(queued), y, x(end), y, FILL["C"], 3),
                line(x(queued), y - 7, x(queued), y + 7, FILL["C"], 3),
                line(x(end), y - 7, x(end), y + 7, FILL["C"], 3),
                text((x(queued) + x(end)) / 2, y + 22,
                     f"C number {number}: {(end - queued) / 1e6:.3f} ms", 15, INK, "middle")]
    old, new = e["older bound, formula length ns"] / 1e6, e["corrected bound, formula length ns"] / 1e6
    out.append(text(20, y + 56, f"Bound for C from the first instance only: {old:.3f} ms, too low. "
                    f"Corrected bound: {new:.3f} ms. Both assume the longest frame (125 bits).", 15))
    return out


def distribution(r):
    left, right, top, bottom = 90, 960, 370, 690
    x = lambda pct: left + (right - left) * pct / 100
    y = lambda share: bottom - (bottom - top) * share
    out = [text(20, 300, "How close the simulation gets to the bound", 18, weight="bold"),
           text(20, 322, f"{r['sets']:,} random message sets, {r['messages']:,} messages, "
                f"{r['frames']:,} frames. No response passed its bound.", 14, GREY),
           text(left - 50, 352, "Share of messages at or below", 14, GREY)]
    for pct in range(0, 101, 20):
        out += [line(x(pct), top, x(pct), bottom, LIGHT, 1),
                text(x(pct), bottom + 22, f"{pct} %", 14, GREY, "middle"),
                line(left, y(pct / 100), right, y(pct / 100), LIGHT, 1),
                text(left - 10, y(pct / 100) + 5, f"{pct} %", 14, GREY, "end")]
    out.append(text((left + right) / 2, bottom + 48, "longest response seen, as a share of the bound", 15,
                    INK, "middle"))
    for key, label, colour, (lx, ly) in CURVES:
        points = " ".join(f"{x(p):.1f},{y(v):.1f}" for p, v in enumerate(r["cumulative"][key]))
        out.append(f'<polyline points="{points}" fill="none" stroke="{colour}" stroke-width="3"/>')
        out.append(text(x(lx), y(ly), label, 15, colour, "end", "bold"))
    return out


def main():
    results = json.loads(Path(sys.argv[1]).read_text())
    body = timeline(results["published example"]) + distribution(results)
    Path(sys.argv[2]).write_text("\n".join([
        f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {WIDTH} {HEIGHT}" width="{WIDTH}" '
        f'height="{HEIGHT}" font-family="Helvetica, Arial, sans-serif">',
        '<defs><marker id="a" viewBox="0 0 8 8" refX="7" refY="4" markerWidth="7" markerHeight="7" '
        f'orient="auto"><path d="M0,0 L8,4 L0,8 z" fill="{GREY}"/></marker></defs>',
        f'<rect width="{WIDTH}" height="{HEIGHT}" fill="white"/>', *body, "</svg>"]) + "\n")


if __name__ == "__main__":
    main()
