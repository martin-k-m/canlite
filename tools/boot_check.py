#!/usr/bin/env python3
"""Run the power-cut sweep and the damaged transfers, then plant bugs and run them again.

    make boot-check                                        about a minute
    make boot-check BOOT_OUT=docs/boot-check.json          the committed numbers

The work is done by build/boot_sim (tools/boot_sim.c). This script splits it over the
CPU cores, adds up the results and fails if one device ends up without a working image,
or if a planted bug goes unnoticed. Python standard library only.
"""
import argparse
import json
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
# Each scenario, and the version that must run when the power is never cut.
SCENARIOS = {"good": 2, "hangs": 1, "back": 3, "first": 1}
SHARDS = 8

# Anything but 0 in one of these is a failure.
BAD = ("bricked", "wrong version runs", "damaged image started", "bad switch", "lost update", "stuck",
       "flash misuse", "wrong image accepted")

# Bugs planted in a copy of the code: (file, text that occurs once, replacement).
SWITCH_FIRST = [
    ("boot/boot_update.c", "    const uint32_t total = BOOT_HEADER_LEN + h.size;\n",
     "    const uint32_t total = BOOT_HEADER_LEN + h.size;\n"
     "    boot_record_t early = {0U, slot, slot == 0U ? 1U : 0U, false, BOOT_TRIES};\n"
     "    (void)boot_record_store(u->flash, &early);\n"),
    ("boot/boot_update.c",
     "    return (boot_record_store(u->flash, &r) == CL_OK) ? 0U : BOOT_NRC_PROGRAMMING;\n",
     "    return 0U;\n"),
]
NO_CHECK_AT_START = [
    ("boot/boot_state.c", "r.tries > 0U && boot_image_check(f, r.slot, &h) == CL_OK",
     "r.tries > 0U"),
]
NO_ROLLBACK = [("boot/boot_state.c", "            r.tries--;\n", "")]
BUGS = {
    "switch before the image is written": SWITCH_FIRST,
    "the same, and no check at start": SWITCH_FIRST + NO_CHECK_AT_START,
    "the same, and no rollback": SWITCH_FIRST + NO_CHECK_AT_START + NO_ROLLBACK,
    "no rollback": NO_ROLLBACK,
    "no trial: new image confirmed at once": [
        ("boot/boot_update.c", "    r.confirmed = false;\n", "    r.confirmed = true;\n")],
    "record rewritten in place": [
        ("boot/boot_state.c", "BOOT_RECORD_ADDR(1U - sector)",
         "BOOT_RECORD_ADDR(have_old ? sector : 0U)")],
    "record CRC not checked": [
        ("boot/boot_state.c", "    if (boot_crc32(0U, raw, 12U) != boot_get32(&raw[12])) {\n"
         "        return CL_ERR_CRC;\n    }\n    r->seq", "    r->seq")],
    "finished image not checked": [
        ("boot/boot_update.c", "    if (boot_image_check(u->flash, u->slot, &h) != CL_OK ||",
         "    if ((boot_image_check(u->flash, u->slot, &h) != CL_OK && false) ||")],
}


def run(sim, *words):
    out = subprocess.run([str(sim), *map(str, words)], capture_output=True, text=True)
    if out.returncode != 0:
        raise RuntimeError(f"{' '.join(map(str, words))}: {out.stderr.strip()}")
    return json.loads(out.stdout)


def total(parts):
    """Add up the counters of dictionaries that have the same keys."""
    return {k: sum(p[k] for p in parts) if isinstance(v, int) else v
            for k, v in parts[0].items()}


def sweep(pool, sim, mode, scenario, size):
    """All shards of one sweep, added together."""
    parts = list(pool.map(lambda i: run(sim, mode, scenario, size, i, SHARDS), range(SHARDS)))
    result = {k: parts[0][k] for k in ("scenario", "size", "steps", "runs without a cut")}
    result["per step"] = [dict(total(same), bytes=same[0]["bytes"])
                          for same in zip(*(p["per step"] for p in parts))]
    counters = [k for k in parts[0] if k not in result]
    result.update({k: sum(p[k] for p in parts) for k in counters})
    return result


def transfers(pool, sim, size):
    parts = list(pool.map(lambda i: run(sim, "transfer", size, i, SHARDS), range(SHARDS)))
    result = {k: parts[0][k] for k in ("size", "frames", "blocks", "runs without a fault", "replay")}
    result["faults"] = [total(same) for same in zip(*(p["faults"] for p in parts))]
    return result


def failures(counters):
    return {k: counters[k] for k in BAD if counters[k]}


def fails_uncut(r):
    return r["runs without a cut"] != SCENARIOS[r["scenario"]]


def build_with(changes, folder):
    for part in ("boot", "models", "drivers", "src", "include", "tools", "Makefile"):
        source = ROOT / part
        (shutil.copytree if source.is_dir() else shutil.copy)(source, folder / part)
    for name, old, new in changes:
        text = (folder / name).read_text()
        if text.count(old) != 1:
            raise RuntimeError(f"{name}: this text must occur exactly once: {old!r}")
        (folder / name).write_text(text.replace(old, new))
    done = subprocess.run(["make", "WARN=-std=c11", "build/boot_sim"], cwd=folder,
                          capture_output=True, text=True)
    if done.returncode != 0:
        raise RuntimeError(done.stderr)
    return folder / "build" / "boot_sim"


def try_bug(pool, changes, size):
    with tempfile.TemporaryDirectory() as folder:
        sim = build_with(changes, Path(folder))
        found = {}
        sweeps = [sweep(pool, sim, "power", s, size) for s in SCENARIOS]
        cuts = total([{k: r[k] for k in BAD + ("cases",)} for r in sweeps])
        found["power cuts"] = dict(cases=cuts["cases"], **failures(cuts))
        uncut = [r["scenario"] for r in sweeps if fails_uncut(r)]
        if uncut:
            found["fails without a cut"] = uncut
        bad = total([{k: f[k] for k in BAD + ("cases",)}
                     for f in transfers(pool, sim, size)["faults"]])
        found["bad transfers"] = dict(cases=bad["cases"], **failures(bad))
        return found


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("--sim", default=str(ROOT / "build" / "boot_sim"))
    p.add_argument("--size", type=int, default=5000, help="bytes in the image")
    p.add_argument("--small", type=int, default=1000, help="the same, for the planted bugs")
    p.add_argument("--jobs", type=int, default=4)
    p.add_argument("--out")
    args = p.parse_args()
    ok = True
    result = {"one cut": [], "two cuts": [], "bugs": {}}

    with ThreadPoolExecutor(args.jobs) as pool:
        for mode, key in (("power", "one cut"), ("pairs", "two cuts")):
            for scenario in SCENARIOS:
                r = sweep(pool, args.sim, mode, scenario, args.size)
                bad = failures(r)
                ok = ok and not bad and not fails_uncut(r)
                print(f"{key}, {scenario:5}: {r['steps']} flash steps, {r['cases']} cuts, "
                      f"{r['bricked']} bricked; old runs {r['old runs']}, new runs {r['new runs']}"
                      f" {bad or ''}", flush=True)
                if key == "two cuts":
                    del r["per step"]
                result[key].append(r)

        t = result["transfer"] = transfers(pool, args.sim, args.size)
        for f in t["faults"]:
            bad = failures(f)
            ok = ok and not bad
            print(f"{f['fault']:21}: {f['cases']} runs, old runs {f['old runs']}, "
                  f"new runs {f['new runs']} {bad or ''}")
        r = t["replay"]
        ok = ok and r["old versions refused"] and r["runs"] == 2
        ok = ok and r["flash steps"] == 0 and r["flash steps for old versions"] == 0
        print(f"replay: {r}")

        for name, changes in BUGS.items():
            found = try_bug(pool, changes, args.small)
            caught = any(set(v) - {"cases"} for k, v in found.items() if k != "fails without a cut")
            ok = ok and caught
            result["bugs"][name] = found
            print(f"planted bug, {name}: {'caught' if caught else 'MISSED'} {found}", flush=True)

    cuts = sum(r["cases"] for r in result["one cut"] + result["two cuts"])
    bricked = sum(r["bricked"] for r in result["one cut"] + result["two cuts"])
    result["cuts"], result["bricked"] = cuts, bricked
    print(f"{cuts} power cuts, {bricked} bricked. {'ok' if ok else 'FAILED'}")
    if args.out:
        Path(args.out).write_text(json.dumps(result, indent=1) + "\n")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
