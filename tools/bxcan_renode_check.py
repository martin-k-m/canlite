"""Run the bxCAN firmware on two STM32F4 boards in Renode and check what happened.

Three independent looks at one run:
  1. what the tester firmware printed,
  2. what the ECU counted (filter, FIFO overrun),
  3. the frames on Renode's CAN hub, put back together by the small ISO-TP reader below. Both
     nodes run the same C code, so a mistake made the same way in sending and receiving
     (say, swapped data words) cancels out between them. It does not cancel out here.

  python3 tools/bxcan_renode_check.py --renode third_party/renode/renode
  python3 tools/bxcan_renode_check.py --renode ... --mutants   also: planted bugs must fail
"""

import argparse
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SIZES = [1, 6, 7, 8, 20, 62, 200, 1000, 4095]
FRAME = re.compile(
    r"Received from [^:]*: \[Message: Data=(?P<data>.*?), Remote=(?P<rtr>\w+), "
    r"Extended=(?P<ext>\w+),.*? Id=(?P<id>\d+), DataLength=(?P<len>\d+)\]"
)

# name, file, text (exactly once), replacement
MUTANTS = [
    ("data words swapped both ways", "drivers/bxcan.c",
     [("bxcan_wr(&box->TDLR, word_of(&e->msg.data[0]));", "bxcan_wr(&box->TDHR, word_of(&e->msg.data[0]));"),
      ("bxcan_wr(&box->TDHR, word_of(&e->msg.data[4]));", "bxcan_wr(&box->TDLR, word_of(&e->msg.data[4]));"),
      ("{bxcan_rd(&box->RDLR), bxcan_rd(&box->RDHR)}", "{bxcan_rd(&box->RDHR), bxcan_rd(&box->RDLR)}")]),
    ("message never released from the FIFO", "drivers/bxcan.c",
     [("bxcan_wr(&r->RF0R, BXCAN_RFR_RFOM);", "(void)0;")]),
    ("SLEEP not cleared", "drivers/bxcan.c",
     [("bxcan_wr(&r->MCR, BXCAN_MCR_DBF | BXCAN_MCR_INRQ);\n    bxcan_wr(&r->IER, 0);",
       "bxcan_wr(&r->MCR, bxcan_rd(&r->MCR) | BXCAN_MCR_INRQ);\n    bxcan_wr(&r->IER, 0);")]),
    ("filter does not compare", "drivers/bxcan.c",
     [("lists |= 1U << bank;", "fr2 = 0;")]),
    ("overrun flag not cleared", "drivers/bxcan.c",
     [("bxcan_wr(&r->RF0R, BXCAN_RFR_FOVR);", "(void)0;")]),
]


def pattern(length):
    return bytes([ord("E")] + [(i * 7 + (i >> 8)) & 0xFF for i in range(1, length)])


def reassemble(frames, can_id):
    """ISO-TP messages sent with one identifier, read from single, first and consecutive frames."""
    done, cur, want, sn = [], None, 0, 0
    for fid, ext, data in frames:
        if fid != can_id or ext:
            continue
        kind = data[0] >> 4
        if kind == 0:
            done.append(data[1:1 + (data[0] & 15)])
        elif kind == 1:
            want, cur, sn = ((data[0] & 15) << 8) | data[1], data[2:], 1
        elif kind == 2 and cur is not None:
            if data[0] & 15 != sn:
                raise ValueError(f"id {can_id:X}: consecutive frame {data[0] & 15}, expected {sn}")
            cur, sn = cur + data[1:], (sn + 1) & 15
            if len(cur) >= want:
                done.append(cur[:want])
                cur = None
    return done


def run(args, tree, out):
    """Build and run one tree. Returns a list of problems and a summary."""
    out.mkdir(parents=True, exist_ok=True)
    subprocess.run(["make", "-f", "firmware/stm32f4/Makefile", f"OUT={out}"], cwd=tree, check=True,
                   stdout=subprocess.DEVNULL)
    logs = {k: out / f"{k}.log" for k in ("tester", "ecu", "bus")}
    for p in logs.values():
        p.unlink(missing_ok=True)
    setup = "; ".join([
        f"$tester=@{out}/tester.elf", f"$ecu=@{out}/ecu.elf",
        f"$repl=@{tree}/firmware/stm32f4/node.repl",
        f"$testerlog=@{logs['tester']}", f"$eculog=@{logs['ecu']}", f"$buslog=@{logs['bus']}",
        f"include @{tree}/firmware/stm32f4/two_nodes.resc"])
    try:
        p = subprocess.run([args.renode, "--disable-gui", "--console", "--plain", "-e", setup],
                           capture_output=True, text=True, timeout=args.timeout, stdin=subprocess.DEVNULL)
        console = p.stdout + p.stderr
    except subprocess.TimeoutExpired as e:
        return [f"Renode did not finish in {args.timeout} s"], str(e.stdout)[-3000:]
    text = {k: (p.read_text(errors="replace") if p.exists() else "") for k, p in logs.items()}
    problems = []
    if not text["tester"]:
        return ["no output from the tester"], console[-4000:]

    # 1. the tester's own verdict
    if "DONE" not in text["tester"]:
        problems.append("the tester did not finish")
    problems += [f"{k}: {ln}" for k in ("tester", "ecu") for ln in text[k].split("\n") if "FAIL" in ln]
    for n in SIZES:
        if not re.search(rf"^echo ok {n}\r?$", text["tester"], re.M):
            problems.append(f"no good echo of {n} bytes")

    # 2. the ECU's counters, before and after the overrun test
    def values(name):
        return [int(v) for v in re.findall(rf"^{name} (\d+)", text["tester"], re.M)]
    raw, foreign = values("ecu_raw"), values("ecu_foreign")
    overruns, ring = values("ecu_overruns"), values("ecu_ring_full")
    if foreign != [0, 0]:
        problems.append(f"frames that the filter should stop: {foreign}")
    if raw != [1, 4]:
        problems.append(f"raw frames {raw}, expected 1 and then 3 more out of 8")
    if len(overruns) != 2 or overruns[0] != 0 or overruns[1] < 1:
        problems.append(f"FIFO overruns {overruns}, expected none and then some")
    if ring != [0, 0]:
        problems.append(f"ring buffer overflowed: {ring}")

    # 3. the wire
    frames = []
    for m in FRAME.finditer(text["bus"]):
        data = bytes(int(b, 16) for b in re.findall(r"0x([0-9A-Fa-f]{1,2})", m["data"]))
        if len(data) != int(m["len"]):
            problems.append(f"cannot read the bus log line: {m[0]}")
            break
        frames.append((int(m["id"]), m["ext"] == "True", data))
    if sum(1 for f in frames if f[0] == 0x123 and not f[1]) != 5:
        problems.append("the 5 frames with id 0x123 were not on the bus")
    if sum(1 for f in frames if f[0] == 0x7E0 << 18 and f[1]) != 5:
        problems.append("the 5 frames with a 29-bit id were not on the bus")
    try:
        asked = [m for m in reassemble(frames, 0x7E0) if m[:1] == b"E"]
        answered = [m for m in reassemble(frames, 0x7E8) if m[:1] == b"E"]
        want = [pattern(n) for n in SIZES + [62]]
        if asked != want:
            problems.append("requests on the bus are not the bytes that were meant")
        if answered != [bytes([w[0]]) + bytes(b ^ 0x5A for b in w[1:]) for w in want]:
            problems.append("answers on the bus are not the bytes that were meant")
    except (ValueError, IndexError) as e:
        problems.append(f"bus: {e}")
    return problems, f"{len(frames)} frames on the hub\n" + text["tester"]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--renode", required=True)
    ap.add_argument("--timeout", type=int, default=240)
    ap.add_argument("--mutants", action="store_true")
    args = ap.parse_args()
    args.renode = str(Path(args.renode).resolve())

    problems, detail = run(args, ROOT, ROOT / "build/renode")
    print(detail)
    if problems:
        print("\n".join("PROBLEM " + p for p in problems))
        return 1
    print("bxcan-renode: ok")
    if not args.mutants:
        return 0
    missed = 0
    for name, file, edits in MUTANTS:
        with tempfile.TemporaryDirectory() as tmp:
            tree = Path(tmp) / "tree"
            shutil.copytree(ROOT, tree, ignore=shutil.ignore_patterns("build", ".git", "third_party", "fuzz"))
            src = (tree / file).read_text()
            for a, b in edits:
                if src.count(a) != 1:
                    raise SystemExit(f"mutant '{name}': text found {src.count(a)} times: {a}")
                src = src.replace(a, b)
            (tree / file).write_text(src)
            problems, _ = run(args, tree, Path(tmp) / "out")
        print(f"MUTANT {name}: " + (f"caught ({problems[0]})" if problems else "NOT CAUGHT"))
        missed += not problems
    print(f"bxcan-renode: {len(MUTANTS) - missed} of {len(MUTANTS)} planted bugs caught")
    return 1 if missed else 0


if __name__ == "__main__":
    sys.exit(main())
