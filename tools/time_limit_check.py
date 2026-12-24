#!/usr/bin/env python3
"""Do the QEMU test scripts end when the machine hangs, and show its output?

The machine here is not QEMU. It is a small script that prints one line and then does
nothing. Needs Python only.
"""
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

TOOLS = Path(__file__).parent
SAID = "canlite-rtos ready, and then nothing"


def main():
    failed = 0
    with tempfile.TemporaryDirectory() as folder:
        folder = Path(folder)
        pids = folder / "pids"
        fake = folder / "fake_qemu.py"
        fake.write_text("import os, time\n"
                        f"open({str(pids)!r}, 'a').write(f'{{os.getpid()}}\\n')\n"
                        f"print({SAID!r}, flush=True)\ntime.sleep(600)\n")
        for name in ("1", "2", "3", "2-hang"):
            (folder / f"app-{name}.bin").write_bytes(bytes(1024))
        qemu = ["--qemu", f"{sys.executable} {fake}", "--limit", "3"]
        for script, more in (("qemu_test.py", []), ("boot_qemu.py", ["--images", str(folder)])):
            pids.write_text("")
            start = time.monotonic()
            try:
                p = subprocess.run([sys.executable, TOOLS / script, *qemu, *more],
                                   capture_output=True, text=True, timeout=30)
            except subprocess.TimeoutExpired:
                print(f"FAIL  {script}: still running after 30 s")
                failed += 1
                continue
            seconds = time.monotonic() - start
            time.sleep(0.5)
            left = [n for n in pids.read_text().split() if alive(int(n))]
            wrong = []
            if p.returncode != 1:
                wrong.append(f"exit code {p.returncode}")
            if "took more than 3 s" not in p.stdout or SAID not in p.stdout:
                wrong.append("the output of the machine is missing")
            if left or not pids.read_text():
                wrong.append(f"machines left: {left}, started: {pids.read_text().split()}")
            if wrong:
                failed += 1
                print(f"FAIL  {script}: {'; '.join(wrong)}\n{p.stdout}{p.stderr}")
            else:
                print(f"ok    {script}: a hang ended after {seconds:.0f} s, with the output")
    return 1 if failed else 0


def alive(pid):
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    return True


if __name__ == "__main__":
    sys.exit(main())
