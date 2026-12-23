#!/usr/bin/env python3
"""Check bus-off recovery times against a second model written from the specification.

The C bus counts one group of 11 recessive bits per frame slot and works out idle time
by division. This script does neither. It builds the whole wire waveform bit by bit with
its own CAN 2.0 frame encoder, then walks it and counts groups of 11 recessive bits,
which is rule 12 of fault confinement in Bosch CAN 2.0 Part A. It uses no canlite code.

Each random case mixes frames (standard and extended) with idle gaps and asks for
recovery at a random point. Frame end times and the recovery time must match exactly.
Only good frames are played here; damaged frames are covered by the C unit tests.
"""

import argparse
import random
import subprocess
import sys


def crc15(bits):
    reg = 0
    for b in bits:
        top = b ^ (reg >> 14)
        reg = (reg << 1) & 0x7FFF
        if top:
            reg ^= 0x4599
    return reg


def number(value, width):
    return [(value >> i) & 1 for i in range(width - 1, -1, -1)]


def frame_bits(ext, can_id, data):
    """One data frame as the wire shows it, with its ACK and the intermission."""
    bits = [0]  # start of frame
    if ext:
        bits += number(can_id >> 18, 11) + [1, 1] + number(can_id & 0x3FFFF, 18) + [0, 0, 0]
    else:
        bits += number(can_id, 11) + [0, 0, 0]
    bits += number(len(data), 4)
    for byte in data:
        bits += number(byte, 8)
    bits += number(crc15(bits), 15)
    wire, run, last = [], 0, None
    for b in bits:
        wire.append(b)
        run = run + 1 if b == last else 1
        last = b
        if run == 5:
            last = 1 - b
            wire.append(last)
            run = 1
    # CRC delimiter, ACK slot (dominant), ACK delimiter, end of frame, intermission
    return wire + [1, 0, 1] + [1] * 7 + [1] * 3


def recovery_bit(wire, asked_at):
    """Index just past the bit that completes the 128th group, or None."""
    run = groups = 0
    for i in range(asked_at, len(wire)):
        run = run + 1 if wire[i] else 0
        if run == 11:
            run = 0
            groups += 1
            if groups == 128:
                return i + 1
    return None


def make_case(rng):
    """Commands for the simulator and the lines it should print."""
    quiet = rng.random()  # how often the bus rests
    longest = rng.choice([1, 12, 40, 200])
    steps = []
    for _ in range(rng.randrange(20, 220)):
        if rng.random() < quiet:
            steps.append(("I", rng.randrange(longest + 1)))
        else:
            ext = rng.random() < 0.3
            can_id = rng.randrange(1 << 29 if ext else 1 << 11)
            data = bytes(rng.choice([0, 0xFF, rng.randrange(256)]) for _ in range(rng.randrange(9)))
            steps.append(("F", ext, can_id, data))
    steps.append(("I", 1500))  # long enough to finish in every case
    ask = rng.randrange(min(len(steps), 60))

    commands, ends, wire, asked_at = ["N"], [], [], 0
    for i, step in enumerate(steps):
        if i == ask:
            commands.append("Q")
            asked_at = len(wire)
        if step[0] == "I":
            commands.append(f"I {step[1]}")
            wire += [1] * step[1]
        else:
            _, ext, can_id, data = step
            commands.append(f"F {int(ext)} {can_id:X} {data.hex().upper() or '-'}")
            wire += frame_bits(ext, can_id, data)
            ends.append(len(wire))
    done = recovery_bit(wire, asked_at)
    assert done is not None
    return commands, ends, done


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--sim", default="build/can_busoff_sim")
    ap.add_argument("--cases", type=int, default=2000)
    ap.add_argument("--seed", type=int, default=1)
    args = ap.parse_args()

    rng = random.Random(args.seed)
    cases = [make_case(rng) for _ in range(args.cases)]
    text = "".join("\n".join(c[0]) + "\n" for c in cases)
    run = subprocess.run([args.sim], input=text, capture_output=True, text=True, check=False)
    if run.returncode != 0:
        print(run.stderr, end="")
        return 1

    got = []
    for line in run.stdout.splitlines():
        kind, value = line.split()
        if kind == "S":
            got.append((int(value), [], []))
        else:
            got[-1][1 if kind == "F" else 2].append(int(value))

    bad = 0
    for n, ((_, ends, done), (start, frame_ends, back)) in enumerate(zip(cases, got)):
        want = ([start + 1000 * e for e in ends], [start + 1000 * done])
        if (frame_ends, back) != want:
            bad += 1
            if bad <= 3:
                print(f"case {n}: recovery at {back}, expected {want[1]}")
    frames = sum(len(c[1]) for c in cases)
    print(f"bus-off recovery: {len(got)} of {len(cases)} cases, {frames} frames, {bad} mismatches")
    return 1 if bad or len(got) != len(cases) else 0


if __name__ == "__main__":
    sys.exit(main())
