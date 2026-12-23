#!/usr/bin/env python3
"""Compare `tracelite decode` with the cantools library on random DBC files and random frames.

    python3 scripts/cantools_compare.py --tracelite build/tracelite
    python3 scripts/cantools_compare.py --tracelite build/tracelite --plant \
        --results docs/dbc-compare.json

cantools is the reference: it shares no code with tracelite. For every frame the script asks
cantools for the raw and the scaled value of each signal and compares them with tracelite's
JSON output. The range findings are checked separately with exact fractions. Every second DBC
file is written out again by cantools before tracelite reads it, so that the parser also meets
a DBC writer other than this script.

--plant copies the sources, plants one bug at a time, builds the copy and runs the same
comparison, to show that the comparison notices. The exit code is 0 only if the real build has
no mismatch and every planted bug produces some.

Needs cantools (scripts/requirements.txt), and cmake and a C++20 compiler for --plant.
The seed is fixed, so the same command gives the same files and the same numbers.
"""
import argparse
import json
import math
import os
import random
import shutil
import subprocess
import sys
import tempfile
from decimal import Decimal
from fractions import Fraction
from pathlib import Path

import cantools

ROOT = Path(__file__).resolve().parent.parent

# Bugs to plant: name -> (file, text to replace, replacement)
PLANTS = {
    "big endian bits mirrored inside each byte": (
        "src/decode.cpp",
        "raw = (raw << 1U) | bit(n);",
        "raw = (raw << 1U) | bit(n ^ 7U);",
    ),
    "sign extension only below 32 bits": (
        "src/decode.cpp",
        "s.length < 64 &&",
        "s.length < 32 &&",
    ),
}

# Written into the DBC file exactly as they are here.
FACTORS = ["1", "1", "1", "0.1", "0.01", "0.001", "0.25", "0.5", "2", "10", "100",
           "-1", "-0.1", "3.0517578125E-05", "1e-6"]
OFFSETS = ["0", "0", "0", "-40", "100", "0.5", "-273.15", "1000", "-1000"]
FD_SIZES = [12, 16, 20, 24, 32, 48, 64]
VALID_LENGTHS = list(range(9)) + FD_SIZES  # data lengths a CAN or CAN FD frame can have
RANGE_MAX_BITS = 32  # longer signals get no [min|max]: a double cannot hold their values exactly


def physical_bits(start, length, big_endian):
    """The (byte * 8 + bit) places a signal covers, used only to keep signals apart."""
    if not big_endian:
        return set(range(start, start + length))
    first = 8 * (start // 8) + (7 - start % 8)  # position counted in the order bits are sent
    return {8 * (p // 8) + (7 - p % 8) for p in range(first, first + length)}


def place(rng, size, length, big_endian, used):
    """A start bit where the signal fits in `size` bytes and overlaps nothing, or None."""
    if length > 8 * size:
        return None
    for _ in range(30):
        position = rng.randint(0, 8 * size - length)
        start = 8 * (position // 8) + (7 - position % 8) if big_endian else position
        bits = physical_bits(start, length, big_endian)
        if not bits & used:
            used |= bits
            return start
    return None


class Deck:
    """Deals every (length, big endian, signed) combination in turn, so all get tested."""

    def __init__(self, rng):
        self.rng = rng
        self.cards = []

    def draw(self):
        if not self.cards:
            self.cards = [(n, big, signed) for n in range(1, 65)
                          for big in (False, True) for signed in (False, True)]
            self.rng.shuffle(self.cards)
        return self.cards.pop()

    def put_back(self, card):
        self.cards.insert(0, card)


def raw_limits(length, signed):
    if signed:
        return -(1 << (length - 1)), (1 << (length - 1)) - 1
    return 0, (1 << length) - 1


def random_range(rng, length, signed, factor, offset):
    """Two raw values and the [min|max] text that sits exactly on them."""
    low, high = raw_limits(length, signed)
    a, b = sorted((rng.randint(low, high), rng.randint(low, high)))
    ends = [Decimal(a) * Decimal(factor) + Decimal(offset),
            Decimal(b) * Decimal(factor) + Decimal(offset)]
    minimum, maximum = sorted(ends)
    if minimum == 0 and maximum == 0:  # [0|0] means "no range"
        return None
    text = [format(v.normalize(), "f") if v != 0 else "0" for v in (minimum, maximum)]
    return {"min": text[0], "max": text[1], "raws": (a, b)}


def random_database(rng, deck):
    """The text of one DBC file, and for each message what the checks need to know."""
    lines = ['VERSION ""', "", "NS_ :", "", "BS_:", "", "BU_: E", ""]
    messages = []
    ids = set()
    for m in range(rng.randint(2, 6)):
        extended = rng.random() < 0.3
        ident = rng.randint(0, 0x1FFFFFFF if extended else 0x7FF)
        if ident in ids:
            continue
        ids.add(ident)
        kind = rng.random()
        size = 8 if kind < 0.6 else rng.randint(1, 7) if kind < 0.75 else rng.choice(FD_SIZES)
        lines.append(f"BO_ {ident | (0x80000000 if extended else 0)} M{m}: {size} E")
        signals, used = {}, set()
        for s in range(rng.randint(1, 12)):
            length, big, signed = card = deck.draw()
            start = place(rng, size, length, big, used)
            if start is None:
                deck.put_back(card)  # try it again in a later message
                continue
            factor, offset = rng.choice(FACTORS), rng.choice(OFFSETS)
            limits = None
            if length <= RANGE_MAX_BITS and rng.random() < 0.6:
                limits = random_range(rng, length, signed, factor, offset)
            lo, hi = (limits["min"], limits["max"]) if limits else ("0", "0")
            lines.append(f" SG_ S{s} : {start}|{length}@{0 if big else 1}{'-' if signed else '+'}"
                         f' ({factor},{offset}) [{lo}|{hi}] "u" E')
            signals[f"S{s}"] = {"length": length, "big": big, "signed": signed, "start": start,
                                "factor": factor, "offset": offset, "range": limits}
        lines.append("")
        messages.append({"name": f"M{m}", "id": ident, "extended": extended, "size": size,
                         "signals": signals})
    return "\n".join(lines) + "\n", messages


def random_data(rng, size):
    pattern = rng.random()
    if pattern < 0.80:
        return rng.randbytes(size)
    return bytes([rng.choice([0x00, 0xFF, 0x80, 0x7F, 0x55, 0xAA, 0x01])]) * size


def boundary_data(rng, coded, message):
    """A frame, encoded by cantools, with every ranged signal on or next to a limit."""
    raws = {}
    for name, s in message["signals"].items():
        low, high = raw_limits(s["length"], s["signed"])
        if s["range"]:
            a, b = s["range"]["raws"]
            raws[name] = min(max(rng.choice([a - 1, a, b, b + 1]), low), high)
        else:
            raws[name] = rng.randint(low, high)
    return bytes(coded.encode(raws, scaling=False, strict=False))


def random_frames(rng, database, messages, per_message):
    frames = []
    for message in messages:
        coded = database.get_message_by_name(message["name"])
        size = message["size"]
        for i in range(per_message):
            has_range = any(s["range"] for s in message["signals"].values())
            data = (boundary_data(rng, coded, message) if has_range and i % 3 == 0
                    else random_data(rng, size))
            cut = rng.random()
            if cut < 0.08:  # shorter than the DBC says
                data = data[:rng.choice([n for n in VALID_LENGTHS if n < size])]
            elif cut < 0.12 and size < 64:  # longer than the DBC says
                longer = rng.choice([n for n in VALID_LENGTHS if n > size])
                data = data + rng.randbytes(longer - size)
            frames.append((message, coded, data))
    rng.shuffle(frames)
    return frames


def candump_line(rng, index, message, data):
    ident = f"{message['id']:08X}" if message["extended"] else f"{message['id']:03X}"
    fd = len(data) > 8 or rng.random() < 0.05
    return f"(0.{index:06}) can0 {ident}{'##0' if fd else '#'}{data.hex().upper()}"


def outside_exactly(signal, raw):
    """Is raw * factor + offset outside [min|max], computed with fractions, no rounding."""
    value = raw * Fraction(signal["factor"]) + Fraction(signal["offset"])
    return value < Fraction(signal["range"]["min"]) or value > Fraction(signal["range"]["max"])


def generate_case(rng, deck, per_message, folder, rewrite):
    """Write one DBC file and one log, and ask cantools what they should decode to.
    With `rewrite`, tracelite gets the file as cantools writes it, not as this script did."""
    while True:
        text, messages = random_database(rng, deck)
        if any(m["signals"] for m in messages):
            break
    (folder / "case.dbc").write_text(text)
    database = cantools.database.load_file(folder / "case.dbc")  # strict: checks our layout too
    if rewrite:
        (folder / "case.dbc").write_bytes(database.as_dbc_string().encode("cp1252"))
    log, expected = [], []
    for index, (message, coded, data) in enumerate(
            random_frames(rng, database, messages, per_message)):
        log.append(candump_line(rng, index, message, data))
        options = {"decode_choices": False, "allow_truncated": True}
        raw = coded.decode(data, scaling=False, **options)
        scaled = coded.decode(data, scaling=True, **options)
        expected.append((message, raw, scaled, len(data) < message["size"]))
    (folder / "case.log").write_text("\n".join(log) + "\n")
    return expected


def run_tracelite(binary, folder):
    done = subprocess.run(
        [str(binary), "decode", "--dbc", str(folder / "case.dbc"), "--format", "json",
         "--fail-on", "critical", str(folder / "case.log")],
        capture_output=True, text=True)
    if done.returncode != 0:
        sys.exit(f"tracelite failed with code {done.returncode}: {done.stderr}\n"
                 f"the files are in {folder}")
    report = json.loads(done.stdout)
    if report["lines_not_understood"]:
        sys.exit(f"tracelite did not understand a generated line, see {folder}")
    return report


class Tally:
    def __init__(self):
        self.cells = {}  # (length, big, signed) -> [decodes, mismatches]
        self.decodes = 0
        self.mismatches = 0
        self.not_bit_equal = 0
        self.shortest_not_bit_equal = None  # in bits: rounding should need a long signal
        self.range_checks = 0
        self.range_mismatches = 0
        self.example = None

    def compare(self, expected, report):
        ours = [{} for _ in expected]
        for v in report["values"]:
            index = int(v["time"].split(".")[1])
            ours[index][v["signal"]] = v
        for index, (message, raw, scaled, _) in enumerate(expected):
            for name in sorted(set(raw) | set(ours[index])):
                signal = message["signals"][name]
                got, problem = ours[index].get(name), None
                if got is None:
                    problem = "missing from tracelite"
                elif name not in raw:
                    problem = "decoded although the frame is too short"
                elif got["raw"] != raw[name]:
                    problem = f"raw {got['raw']}, cantools {raw[name]}"
                else:
                    mine, theirs = float(got["value"]), float(scaled[name])
                    if mine != theirs:
                        self.not_bit_equal += 1
                        self.shortest_not_bit_equal = min(
                            signal["length"], self.shortest_not_bit_equal or 64)
                        if not math.isclose(mine, theirs, rel_tol=1e-12, abs_tol=1e-9):
                            problem = f"value {mine!r}, cantools {theirs!r}"
                if got is not None and name in raw and signal["range"]:
                    self.range_checks += 1
                    if got["outside_range"] != outside_exactly(signal, raw[name]):
                        self.range_mismatches += 1
                        problem = problem or "range flag differs from the exact arithmetic"
                cell = self.cells.setdefault(
                    (signal["length"], signal["big"], signal["signed"]), [0, 0])
                cell[0] += 1
                self.decodes += 1
                if problem:
                    cell[1] += 1
                    self.mismatches += 1
                    if self.example is None:
                        self.example = (f"{signal['start']}|{signal['length']}@"
                                        f"{0 if signal['big'] else 1}"
                                        f"{'-' if signal['signed'] else '+'}: {problem}")

    def as_dict(self, name):
        return {
            "name": name,
            "decodes": self.decodes,
            "mismatches": self.mismatches,
            "values_equal_only_within_1e_12": self.not_bit_equal,
            "shortest_signal_with_such_a_value_bits": self.shortest_not_bit_equal,
            "range_checks": self.range_checks,
            "range_mismatches": self.range_mismatches,
            "cells": [[length, int(big), int(signed), *self.cells[(length, big, signed)]]
                      for length, big, signed in sorted(self.cells)],
        }


def build_planted(work, number, plant):
    """A copy of the sources with one bug in it, built. Returns the binary."""
    file, old, new = plant
    tree = work / f"plant{number}"
    for part in ("include", "src"):
        shutil.copytree(ROOT / part, tree / part)
    shutil.copy(ROOT / "CMakeLists.txt", tree)
    source = (tree / file).read_text()
    if source.count(old) != 1:
        sys.exit(f"the text to plant in {file} is not there exactly once: {old}")
    (tree / file).write_text(source.replace(old, new))
    for command in (
            ["cmake", "-S", str(tree), "-B", str(tree / "build"), "-DCMAKE_BUILD_TYPE=Release",
             "-DTRACELITE_BUILD_TESTS=OFF", "-DTRACELITE_BUILD_BENCH=OFF"],
            ["cmake", "--build", str(tree / "build"), "-j", "4"]):
        done = subprocess.run(command, capture_output=True, text=True)
        if done.returncode != 0:
            sys.exit(f"the planted copy did not build:\n{done.stdout}\n{done.stderr}")
    return tree / "build" / "tracelite"


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--tracelite", default=ROOT / "build" / "tracelite", type=Path)
    parser.add_argument("--files", type=int, default=1000, help="random DBC files (default 1000)")
    parser.add_argument("--frames", type=int, default=60, help="frames per message (default 60)")
    parser.add_argument("--seed", type=int, default=20261222)
    parser.add_argument("--plant", action="store_true", help="also run the planted bugs")
    parser.add_argument("--results", type=Path, help="write the counts here as JSON")
    args = parser.parse_args()
    if not args.tracelite.is_file():
        sys.exit(f"{args.tracelite} is not there: build first, or pass --tracelite")

    rng = random.Random(args.seed)
    deck = Deck(rng)
    with tempfile.TemporaryDirectory(prefix="tracelite-compare-") as temporary:
        work = Path(temporary)
        builds = {"tracelite": args.tracelite.resolve()}
        if args.plant:
            for number, (name, plant) in enumerate(PLANTS.items()):
                builds[name] = build_planted(work, number, plant)
        tallies = {name: Tally() for name in builds}
        layouts = set()
        counts = {"messages": 0, "signals": 0, "frames": 0, "short_frames": 0}
        case = work / "case"
        case.mkdir()
        for number in range(args.files):
            expected = generate_case(rng, deck, args.frames, case, rewrite=number % 2 == 1)
            seen = {id(e[0]): e[0] for e in expected}
            counts["messages"] += len(seen)
            counts["frames"] += len(expected)
            counts["short_frames"] += sum(e[3] for e in expected)
            for message in seen.values():
                counts["signals"] += len(message["signals"])
                layouts.update((s["start"], s["length"], s["big"]) for s in
                               message["signals"].values())
            for name, binary in builds.items():
                tallies[name].compare(expected, run_tracelite(binary, case))

    results = {
        "cantools": cantools.__version__,
        "seed": args.seed,
        "dbc_files": args.files,
        "dbc_files_rewritten_by_cantools": args.files // 2,
        **counts,
        "distinct_start_length_order_layouts": len(layouts),
        "runs": [tally.as_dict(name) for name, tally in tallies.items()],
    }
    print(f"cantools {cantools.__version__}, seed {args.seed}: {args.files} DBC files, "
          f"{counts['messages']} messages, {counts['signals']} signals, {counts['frames']} frames "
          f"({counts['short_frames']} short), {len(layouts)} start/length/order layouts")
    failed = False
    for name, tally in tallies.items():
        combos = len(tally.cells)
        print(f"  {name}: {tally.decodes} signal decodes, {tally.mismatches} mismatches "
              f"({tally.range_checks} range checks, {tally.range_mismatches} wrong; "
              f"{tally.not_bit_equal} values equal only within 1e-12, all in signals of "
              f"{tally.shortest_not_bit_equal} bits or more; "
              f"{combos} of 256 length/order/sign combinations)")
        if tally.example:
            print(f"    first mismatch: {tally.example}")
        if name == "tracelite":
            failed |= tally.mismatches > 0 or combos != 256
        else:
            failed |= tally.mismatches == 0  # a planted bug nobody noticed
    if args.results:
        args.results.parent.mkdir(parents=True, exist_ok=True)
        args.results.write_text(dump_compact(results))
    return 1 if failed else 0


def dump_compact(results):
    """Indented JSON, but with each cell list on one line, so a diff stays readable."""
    runs = results["runs"]
    stubs = {**results, "runs": [{**run, "cells": f"CELLS{i}"} for i, run in enumerate(runs)]}
    text = json.dumps(stubs, indent=2)
    for i, run in enumerate(runs):
        text = text.replace(f'"CELLS{i}"', json.dumps(run["cells"], separators=(",", ":")))
    return text + "\n"


if __name__ == "__main__":
    sys.exit(main())
