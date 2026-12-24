"""A time limit for a whole test run in QEMU.

When the time is up: print what every running machine has said, kill the machines, and end
with exit code 1. Without this a hang shows nothing until the CI job itself is stopped.
"""
import os
import sys
import threading

running = set()  # machines: each has .proc and .said()


def start(seconds):
    sys.stdout.reconfigure(line_buffering=True)  # so that a log shows how far the run came
    timer = threading.Timer(seconds, _stop, [seconds])
    timer.daemon = True
    timer.start()


def _stop(seconds):
    try:
        machines = list(running)
        print(f"FAIL  the run took more than {seconds} s, {len(machines)} machines running")
        for m in machines:
            m.proc.kill()
            print(f"--- last output of QEMU, process {m.proc.pid}:\n{m.said()[-2000:]}")
        sys.stdout.flush()
    finally:
        os._exit(1)  # other threads may be stuck, do not wait for them
