#!/usr/bin/env python3
"""Compare the response time bounds of can_rta.py with the simulated bus.

Every random message set is played on canlite's CAN bus (build/can_sched_sim):
  critical   every message queued at the same moment, just after the longest lower
             priority frame has started, with data chosen to give many stuff bits
  random     random start times, random release jitter, random data
The longest response seen is compared with
  paper bound      frame lengths from the worst-case stuffing formula
  measured bound   same analysis, but with the real length of the frames played
                   (critical runs only). It shows the schedule part alone.
The same runs are then compared with copies of the analysis that have a planted bug.

    make rta RTA_SETS=2000
"""
import argparse
import json
import random
import subprocess
import sys
import types
from collections import defaultdict
from concurrent.futures import ProcessPoolExecutor
from dataclasses import replace
from pathlib import Path

import can_rta

ROOT = Path(__file__).resolve().parent.parent
SIM = ROOT / "build" / "can_sched_sim"
SENDERS = 7        # the simulator has 8 nodes, one of them only listens
QUEUE = 8          # frames a node can hold
EPS = 1            # ns between the start of the blocking frame and the critical instant
RATES = (125_000, 250_000, 500_000, 1_000_000)

# name: (text in can_rta.py, replacement). Each must occur exactly once.
MUTANTS = {
    "no blocking": ("max((k.c for k in lower), default=0)", "0"),
    "no stuff bits": ("(stuffable - 1) // 4 ", "0 "),
    "first instance only": ("instances = ceil_div(busy + me.jitter, me.period)", "instances = 1"),
    "no jitter from others": ("w + k.jitter + bit", "w + bit"),
    "no one-bit margin": ("w + k.jitter + bit", "w + k.jitter"),
}


def load_mutant(name):
    find, repl = MUTANTS[name]
    source = Path(can_rta.__file__).read_text()
    if source.count(find) != 1:
        raise RuntimeError(f"mutant {name!r}: text found {source.count(find)} times")
    module = types.ModuleType("mutant")
    sys.modules["mutant"] = module    # dataclasses look their module up here
    exec(source.replace(find, repl), module.__dict__)
    return module


# ------------------------------------------------------------ the simulator

def run_sim(lines):
    done = subprocess.run([str(SIM)], input="\n".join(lines) + "\n", text=True,
                          stdout=subprocess.PIPE, check=True)
    return done.stdout.splitlines()


def hexdata(data):
    return data.hex().upper() or "-"


def frame_lengths(frames):
    """Real length in bits, intermission included, of each (id, ext, data)."""
    out = run_sim(f"L {int(e)} {i:X} {hexdata(d)}" for i, e, d in frames)
    return [int(line[2:]) for line in out]


def play(bitrate, scenarios, by_priority=True, damage=None):
    """Each scenario is a list of (queued_ns, node, id, ext, data, event_ns).
    Returns for each one a list of (id, ext, event_ns, end_ns), in the order the frames
    were sent, or None if a queue was full.
    damage, if given, lists for each scenario the frame attempts to damage."""
    lines = []
    for releases, bad in zip(scenarios, damage or [()] * len(scenarios)):
        lines.append(f"S {bitrate} {int(by_priority)}")
        lines += [f"X {n}" for n in bad]
        lines += [f"R {t} {n} {int(e)} {i:X} {hexdata(d)}" for t, n, i, e, d, _ in releases]
        lines.append("E")
    out = iter(run_sim(lines))
    results = []
    for releases in scenarios:
        events = defaultdict(list)
        for _, _, i, e, _, event in releases:
            events[i, e].append(event)
        sent = defaultdict(int)
        done, dropped = [], False
        for line in out:
            if line == "E":
                break
            kind, *rest = line.split()
            if kind == "D":
                dropped = True
                continue
            key = int(rest[2], 16), rest[1] == "1"
            # Frames with the same id leave in the order they were queued.
            done.append((*key, events[key][sent[key]], int(rest[0])))
            sent[key] += 1
        if not dropped and len(done) != len(releases):
            raise RuntimeError(f"{len(releases)} frames queued, {len(done)} sent")
        results.append(None if dropped else done)
    return results


def longest_response(messages, runs):
    seen = {(m.can_id, m.ext): 0 for m in messages}
    for run in runs:
        for i, e, event, end in run:
            seen[i, e] = max(seen[i, e], end - event)
    return [seen[m.can_id, m.ext] for m in messages]


# ---------------------------------------------------------- random message sets

def stuffing_payloads(rng, size, count):
    """Data that tends to give many stuff bits: four 0s, four 1s, in all 8 phases. The
    last two bytes are random in most of them, to look for a CRC that stuffs well."""
    out = []
    for n in range(count):
        pattern = 0xF0F0 >> (n % 8) & 0xFF
        data = bytearray([pattern] * size)
        for k in range(max(0, size - 2), size):
            if n >= 8:
                data[k] = rng.randrange(256)
        out.append(bytes(data))
    return out


def longest_payloads(rng, ids, count=64):
    """For each (id, ext, size) the data with the longest frame, and that length."""
    tries = [[(i, e, d) for d in stuffing_payloads(rng, s, count)] for i, e, s in ids]
    lengths = iter(frame_lengths([f for t in tries for f in t]))
    best = []
    for frames in tries:
        bits, k = max((next(lengths), -k) for k in range(len(frames)))
        best.append((frames[-k][2], bits))
    return best


def random_set(rng):
    """(bitrate, target utilisation, messages), highest priority first."""
    bitrate = rng.choice(RATES)
    bit = 1_000_000_000 // bitrate
    n = rng.randint(3, 14)
    target = rng.uniform(0.30, 0.98)
    kind = rng.choice(("std", "std", "std", "ext", "mixed"))
    ids = {}
    while len(ids) < n:
        ext = kind == "ext" or (kind == "mixed" and rng.random() < 0.5)
        can_id = rng.randrange(1 << (29 if ext else 11))
        ids[can_rta.priority_key(can_id, ext)] = (can_id, ext)
    while True:    # split the utilisation at random, but no message slower than 200 frames
        cuts = sorted(rng.random() for _ in range(n - 1))
        shares = [target * (b - a) for a, b in zip([0.0] + cuts, cuts + [1.0])]
        if min(shares) >= 0.005:
            break
    if rng.random() < 0.7:
        shares.sort(reverse=True)    # mostly: the more often it is sent, the higher
    with_jitter = rng.random() < 0.5
    messages = []
    for key, share in zip(sorted(ids), shares):
        can_id, ext = ids[key]
        size = rng.choice((0, 1, 2, 4, 6, 7, 8, 8, 8, 8))
        c = can_rta.worst_frame_bits(size, ext) * bit
        period = can_rta.ceil_div(int(c / share), 1000) * 1000
        jitter = rng.randrange(period // 4) if with_jitter else 0
        messages.append(can_rta.Message(can_id, ext, size, period, jitter, c))
    return bitrate, target, messages


def place(rng, messages, bounds):
    """Give each message a node so that no send queue can overflow. None if not found."""
    need = [can_rta.ceil_div(b.response, m.period) for m, b in zip(messages, bounds)]
    for _ in range(50):
        nodes = [rng.randrange(SENDERS) for _ in messages]
        if all(sum(k for k, n in zip(need, nodes) if n == node) <= QUEUE for node in range(SENDERS)):
            return nodes
    return None


# ------------------------------------------------------------ release patterns

def ordered(releases):
    # Same moment: lowest priority first. It makes no difference to a priority queue and
    # is the bad case for a first in, first out queue.
    return sorted(releases, key=lambda r: (r[0], -can_rta.priority_key(r[2], r[3])))


def critical_run(messages, nodes, payloads, blocker, until):
    """All messages queued at EPS with their full jitter, then as often as allowed.
    The blocker, if there is one, starts at 0. Releases stop at `until`."""
    out = []
    for k, (m, node, data) in enumerate(zip(messages, nodes, payloads)):
        if k == blocker:
            out.append((0, node, m.can_id, m.ext, data, 0))
            continue
        event = EPS - m.jitter
        while event < until:
            out.append((max(event, EPS), node, m.can_id, m.ext, data, event))
            event += m.period
    return ordered(out)


def critical_runs(messages, nodes, payloads, until):
    """One run per frame that is the longest lower priority one for some message, and
    one without a blocker for the lowest priority message."""
    blockers = {None}
    for i in range(len(messages) - 1):
        blockers.add(max(range(i + 1, len(messages)), key=lambda k: messages[k].c))
    return [critical_run(messages, nodes, payloads, b, until)
            for b in sorted(blockers, key=lambda b: -1 if b is None else b)]


def random_run(rng, messages, nodes, until):
    out = []
    for m, node in zip(messages, nodes):
        event = rng.randrange(m.period)
        while event < until:
            delay = rng.randint(0, m.jitter)
            out.append((event + delay, node, m.can_id, m.ext, rng.randbytes(m.size), event))
            event += m.period
    return ordered(out)


# -------------------------------------------------------------------- one set

def check_set(seed, number, mutants):
    rng = random.Random(f"{seed}-{number}")
    redrawn = 0
    while True:
        bitrate, target, messages = random_set(rng)
        bit = 1_000_000_000 // bitrate
        try:
            bounds = can_rta.all_bounds(messages, bit)
        except ValueError:    # rounding took it to 100 %: not a set with a bound
            redrawn += 1
            continue
        nodes = place(rng, messages, bounds)
        if nodes is not None:
            break
        redrawn += 1

    best = longest_payloads(rng, [(m.can_id, m.ext, m.size) for m in messages])
    payloads = [d for d, _ in best]
    measured = [replace(m, c=bits * bit) for m, (_, bits) in zip(messages, best)]
    exact = can_rta.all_bounds(measured, bit)

    critical_plan = critical_runs(measured, nodes, payloads, max(b.busy for b in exact))
    horizon = 3 * max(m.period for m in messages)
    random_plan = [random_run(rng, messages, nodes, horizon) for _ in range(3)]
    critical = play(bitrate, critical_plan)
    spread = play(bitrate, random_plan)
    if None in critical or None in spread:
        raise RuntimeError(f"set {number}: a send queue overflowed")
    seen_critical = longest_response(messages, critical)
    seen_random = longest_response(messages, spread)

    def too_low(paper, meas):
        """Messages whose bound is below what was seen, per comparison."""
        return {
            "critical, paper bound": sum(s > b.response for s, b in zip(seen_critical, paper)),
            "critical, measured bound": sum(s > b.response for s, b in zip(seen_critical, meas)),
            "random, paper bound": sum(s > b.response for s, b in zip(seen_random, paper)),
        }

    caught = {}
    for name, module in mutants.items():
        wrong = [replace(m, c=module.worst_frame_bits(m.size, m.ext) * bit) for m in messages]
        caught[name] = too_low(module.all_bounds(wrong, bit), module.all_bounds(measured, bit))

    # The same traffic with first in, first out queues: outside the analysis.
    fifo = play(bitrate, critical_plan + random_plan, by_priority=False)
    fifo_seen = longest_response(messages, [r for r in fifo if r is not None])

    return {
        "target": target,
        "redrawn": redrawn,
        "messages": len(messages),
        "frames": sum(len(r) for r in critical + spread),
        "longer frames": sum(bits * bit > m.c for m, (_, bits) in zip(messages, best)),
        "too low": too_low(bounds, exact),
        "later instance is worst": sum(b.response > b.per_instance[0] for b in bounds),
        "ratios": {
            "critical, measured bound": [s / b.response for s, b in zip(seen_critical, exact)],
            "critical, paper bound": [s / b.response for s, b in zip(seen_critical, bounds)],
            "random, paper bound": [s / b.response for s, b in zip(seen_random, bounds)],
        },
        "within one bit": sum(b.response - s <= bit for s, b in zip(seen_critical, exact)),
        # The bound also counts a higher message queued up to one bit after the start. The
        # simulator has no such overlap. With the margin cut to 1 ns, is the rest exact?
        "within one bit, margin cut": sum(
            b.response - s <= bit
            for s, b in zip(seen_critical, can_rta.all_bounds(measured, EPS))),
        "mutants": caught,
        "fifo too low": sum(s > b.response for s, b in zip(fifo_seen, bounds)),
    }


def check_chunk(job):
    seed, numbers = job
    mutants = {name: load_mutant(name) for name in MUTANTS}
    return [check_set(seed, n, mutants) for n in numbers]


def exhaustive_lengths():
    """Every 11-bit id with every content, for 0 and 1 data bytes."""
    out = {}
    for size in (0, 1):
        frames = [(i, False, n.to_bytes(size, "big")) for i in range(2048) for n in range(256 ** size)]
        out[f"{size} bytes"] = [max(frame_lengths(frames)), can_rta.worst_frame_bits(size, False)]
    return out


# ------------------------------------------------- the published counterexample

def published_example():
    """Table from the paper: 125 kbit/s, three 7-byte messages A, B, C with periods of
    2.5, 3.5 and 3.5 frame times. The paper takes 125 bits per frame, the most the
    formula allows. No real frame with an 11-bit id gets there (some header bits are
    fixed), so the periods are scaled to the longest frames found, L bits each."""
    rng = random.Random("example")
    ids = [(i, False, 7) for i in range(2048)]
    found = longest_payloads(rng, ids)
    length = sorted((bits for _, bits in found), reverse=True)[2]    # three ids reach it
    picks = [(i, d) for (i, _, _), (d, bits) in zip(ids, found) if bits == length][:3]
    bitrate, bit = 125_000, 8000
    periods = [length * bit * 5 // 2, length * bit * 7 // 2, length * bit * 7 // 2]

    def with_length(bits):
        return [can_rta.Message(i, False, 7, t, 0, bits * bit) for (i, _), t in zip(picks, periods)]

    real = with_length(length)
    paper = with_length(can_rta.worst_frame_bits(7, False))
    plan = ordered(critical_run(real, [0, 1, 2], [d for _, d in picks], None, 7 * length * bit))
    run = play(bitrate, [plan])[0]
    c_id = picks[2][0]
    mutant = load_mutant("no one-bit margin")

    exact = can_rta.response_bound(real, 2, bit)
    formula = can_rta.response_bound(paper, 2, bit)
    return {
        "bitrate": bitrate,
        "frame bits": length,
        "formula frame bits": can_rta.worst_frame_bits(7, False),
        "ids": [i for i, _ in picks],
        "data": [d.hex().upper() for _, d in picks],
        "periods ns": periods,
        "utilisation": can_rta.utilisation(real),
        "frames": [["ABC"[[i for i, _ in picks].index(i)], event - EPS, end - EPS]
                   for i, _, event, end in run],
        "seen ns": [end - event for i, _, event, end in run if i == c_id],
        "older bound ns": exact.per_instance[0],
        "older bound, formula length ns": formula.per_instance[0],
        "corrected bound ns": exact.response,
        "corrected bound, formula length ns": formula.response,
        "bound without one-bit margin ns": mutant.response_bound(real, 2, bit).response,
    }


# -------------------------------------------------------------------- summary

def quantile(values, p):
    values = sorted(values)
    return values[min(len(values) - 1, int(p * len(values)))]


def summarise(sets, seed):
    total = lambda key: sum(s[key] for s in sets)
    comparisons = list(sets[0]["too low"])
    ratios = {c: [r for s in sets for r in s["ratios"][c]] for c in comparisons}
    bands = [(0.30, 0.50), (0.50, 0.70), (0.70, 0.90), (0.90, 0.98)]

    def spread(values):
        return {name: round(quantile(values, p), 4) for name, p in
                (("lowest", 0), ("5 %", 0.05), ("median", 0.5), ("95 %", 0.95), ("highest", 1))}
    return {
        "seed": seed,
        "sets": len(sets),
        "messages": total("messages"),
        "frames": total("frames"),
        "sets redrawn": total("redrawn"),
        "frames longer than the formula": total("longer frames"),
        "messages seen above the bound": {c: sum(s["too low"][c] for s in sets) for c in comparisons},
        "observed over bound": {c: spread(ratios[c]) for c in comparisons},
        "critical runs within one bit of the measured bound": total("within one bit"),
        "same, with the one-bit margin cut to 1 ns": total("within one bit, margin cut"),
        "messages whose worst instance is not the first": total("later instance is worst"),
        "median observed over bound by utilisation": [
            {"from": lo, "to": hi, "sets": sum(lo <= s["target"] < hi for s in sets),
             **{c: round(quantile([r for s in sets if lo <= s["target"] < hi
                                   for r in s["ratios"][c]] or [0], 0.5), 4) for c in comparisons}}
            for lo, hi in bands],
        "planted bugs, sets where seen > bound": {
            name: {c: sum(s["mutants"][name][c] > 0 for s in sets) for c in comparisons}
            for name in MUTANTS},
        "first in first out queues, sets where seen > bound": sum(s["fifo too low"] > 0 for s in sets),
        "longest frame of all, real and formula bits": exhaustive_lengths(),
        "cumulative": {c: [round(sum(r <= x / 100 for r in ratios[c]) / len(ratios[c]), 4)
                           for x in range(101)] for c in comparisons},
        "published example": published_example(),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--sets", type=int, default=100)
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    chunks = [(args.seed, range(i, min(i + 10, args.sets))) for i in range(0, args.sets, 10)]
    with ProcessPoolExecutor(args.jobs) as pool:
        sets = [s for chunk in pool.map(check_chunk, chunks) for s in chunk]
    result = summarise(sets, args.seed)
    if args.out:
        args.out.write_text(json.dumps(result, indent=1) + "\n")
    shown = {k: v for k, v in result.items() if k != "cumulative"}
    print(json.dumps(shown, indent=1))
    bad = sum(result["messages seen above the bound"].values()) + result["frames longer than the formula"]
    print("FAILED: a bound was broken" if bad else "OK: no response above its bound")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
