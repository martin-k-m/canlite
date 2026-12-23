#!/usr/bin/env python3
"""Draw docs/dbc-compare.svg from the counts that scripts/cantools_compare.py wrote.

    python3 scripts/dbc_figure.py                        # docs/dbc-compare.json -> .svg
    python3 scripts/dbc_figure.py results.json out.svg

One panel per build (the real one, then each planted bug). One square per combination of
signal length, byte order and sign: grey if every decode agreed with cantools, red if not.
Standard library only.
"""
import json
import sys
from pathlib import Path
from xml.sax.saxutils import escape

ROOT = Path(__file__).resolve().parent.parent

WIDTH = 1000
LEFT = 170          # room for the row names
CELL = 12.5         # one signal length
ROW = 20            # one (byte order, sign) row
PANEL = 4 * ROW + 66
TOP = 92
INK, MUTED, AGREE = "#191919", "#5f5f5f", "#e6e6e6"
# one hue, light to dark: a few disagreements ... every decode disagrees
LIGHT, DARK = (0xF6, 0x9C, 0x85), (0x8F, 0x16, 0x0E)

ROWS = [((0, 0), "Intel, unsigned"), ((0, 1), "Intel, signed"),
        ((1, 0), "Motorola, unsigned"), ((1, 1), "Motorola, signed")]


def shade(share):
    if share == 0:
        return AGREE
    return "#" + "".join(f"{round(a + (b - a) * share):02x}" for a, b in zip(LIGHT, DARK))


def text(x, y, content, size=13, colour=INK, anchor="start", weight="normal"):
    return (f'<text x="{x:g}" y="{y:g}" font-size="{size}" fill="{colour}" '
            f'text-anchor="{anchor}" font-weight="{weight}">{escape(content)}</text>')


def rect(x, y, width, height, fill, tip=""):
    body = f'<rect x="{x:g}" y="{y:g}" width="{width:g}" height="{height:g}" rx="2" fill="{fill}"'
    return body + (f"><title>{escape(tip)}</title></rect>" if tip else "/>")


def panel(run, top):
    name = run["name"]
    title = "The code as committed" if name == "tracelite" else f"Planted bug: {name}"
    out = [text(20, top + 14, title, 15, weight="bold"),
           text(20, top + 33, f"{run['decodes']:,} signal decodes, "
                              f"{run['mismatches']:,} disagree with cantools", 13, MUTED)]
    cells = {(big, signed, length): (decodes, wrong)
             for length, big, signed, decodes, wrong in run["cells"]}
    for row, ((big, signed), label) in enumerate(ROWS):
        y = top + 44 + row * ROW
        out.append(text(LEFT - 10, y + 13, label, 12, anchor="end"))
        for length in range(1, 65):
            decodes, wrong = cells.get((big, signed, length), (0, 0))
            tip = f"{label}, {length} bits: {wrong:,} of {decodes:,} disagree"
            colour = shade(wrong / decodes) if decodes else "#ffffff"
            out.append(rect(LEFT + (length - 1) * CELL, y, CELL - 2, ROW - 2, colour, tip))
    for length in (1, 8, 16, 24, 32, 40, 48, 56, 64):
        x = LEFT + (length - 1) * CELL + (CELL - 2) / 2
        out.append(text(x, top + 44 + 4 * ROW + 13, str(length), 11, MUTED, "middle"))
    out.append(text(LEFT + 64 * CELL + 6, top + 44 + 4 * ROW + 13, "bits", 11, MUTED))
    return out


def legend(y):
    out = [rect(20, y, 14, 14, AGREE), text(40, y + 12, "every decode agrees", 12, MUTED),
           text(230, y + 12, "share that disagrees:", 12, MUTED)]
    for i, share in enumerate((0.02, 0.25, 0.5, 0.75, 1.0)):
        x = 368 + i * 62
        out.append(rect(x, y, 14, 14, shade(share)))
        out.append(text(x + 19, y + 12, f"{share:.0%}", 12, MUTED))
    return out


def draw(results):
    height = TOP + PANEL * len(results["runs"]) + 40
    out = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{WIDTH}" height="{height}" '
           f'viewBox="0 0 {WIDTH} {height}" font-family="Helvetica, Arial, sans-serif">',
           f'<rect width="{WIDTH}" height="{height}" fill="#ffffff"/>',
           text(20, 30, "Does tracelite decode CAN signals the way cantools does?", 19,
                weight="bold"),
           text(20, 52, f"{results['dbc_files']:,} random DBC files, {results['signals']:,} "
                        f"signals, {results['frames']:,} random frames (seed {results['seed']}, "
                        f"cantools {results['cantools']}).", 13, MUTED),
           text(20, 70, "One square for each signal length from 1 to 64 bits, byte order and sign. "
                        "Simulated data only: no real bus.", 13, MUTED)]
    for i, run in enumerate(results["runs"]):
        out += panel(run, TOP + i * PANEL)
    out += legend(height - 28)
    out.append("</svg>")
    return "\n".join(out) + "\n"


def main():
    source = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "docs" / "dbc-compare.json"
    target = Path(sys.argv[2]) if len(sys.argv) > 2 else ROOT / "docs" / "dbc-compare.svg"
    target.write_text(draw(json.loads(source.read_text())))
    print(f"wrote {target}")


if __name__ == "__main__":
    main()
