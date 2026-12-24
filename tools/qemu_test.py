#!/usr/bin/env python3
"""Tests for the FreeRTOS firmware, run against QEMU from the outside.

The firmware is the same image you run by hand. The test types into its UART,
changes the simulated sensor's temperature through QEMU's control socket (QMP),
and reads what comes back. Python standard library only.
"""

import argparse
import json
import os
import re
import shlex
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time

import time_limit


class Qemu:
    """One running emulated machine, with its console on pipes."""

    def __init__(self, args, sensor=True, extra=()):
        self.dir = tempfile.TemporaryDirectory()
        self.qmp_path = os.path.join(self.dir.name, "qmp")
        cmd = shlex.split(args.qemu) + [
            "-M", "mps2-an385", "-kernel", args.elf, "-display", "none", "-monitor", "none",
            "-serial", "stdio", "-qmp", f"unix:{self.qmp_path},server=on,wait=off", *extra,
        ]
        if sensor:
            cmd += ["-device", "tmp105,address=0x48,id=sensor"]
        self.proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        self.out = ""
        self.seen = 0  # how much of the output earlier expect() calls used up
        self.lock = threading.Condition()
        time_limit.running.add(self)
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        while True:
            chunk = self.proc.stdout.read1(4096)
            if not chunk:
                return
            with self.lock:
                self.out += chunk.decode("ascii", "replace")
                self.lock.notify_all()

    def said(self):
        return self.out

    def expect(self, pattern, timeout=10.0):
        """Wait for a regular expression in the output not yet consumed.

        Output arrives in pieces, so a pattern that ends in a number or a word
        must also match the end of the line (\\r), or it can see half of it."""
        end = time.monotonic() + timeout
        with self.lock:
            while True:
                m = re.compile(pattern).search(self.out, self.seen)
                if m:
                    self.seen = m.end()
                    return m
                left = end - time.monotonic()
                if left <= 0:
                    raise AssertionError(f"no {pattern!r} in: {self.out[self.seen:]!r}")
                self.lock.wait(left)

    def type(self, text):
        self.proc.stdin.write(text.encode("ascii"))
        self.proc.stdin.flush()

    def command(self, line, pattern):
        self.type(line + "\r")
        return self.expect(pattern)

    def set_temperature(self, milli_c):
        """Change the world's temperature, as seen by QEMU's sensor."""
        with socket.socket(socket.AF_UNIX) as s:
            s.settimeout(10)  # a QEMU that hangs must not hang the test
            s.connect(self.qmp_path)
            f = s.makefile("rw")
            f.readline()  # greeting
            for msg in (
                {"execute": "qmp_capabilities"},
                {"execute": "qom-set", "arguments": {
                    "path": "/machine/peripheral/sensor", "property": "temperature",
                    "value": milli_c}},
            ):
                f.write(json.dumps(msg) + "\n")
                f.flush()
                reply = json.loads(f.readline())
                assert "return" in reply, reply

    def close(self):
        self.proc.kill()
        self.proc.wait()
        time_limit.running.discard(self)
        self.dir.cleanup()


def can_counters(q):
    m = q.command("can", r"can tx_ok=(\d+) tx_errors=(\d+) tec=(\d+) rx_ok=(\d+) state=([\w-]+)\r")
    return int(m[1]), int(m[2]), int(m[3]), int(m[4]), m[5]


# ---------------------------------------------------------------- tests
# Each gets a booted machine, unless it asks for its own.

def test_startup_copies_data_and_clears_bss(q, args):
    q.command("selftest", r"selftest ok: \.data and \.bss")


def test_console_help_and_unknown_command(q, args):
    q.command("help", r"commands: temp can isotp")
    q.command("nonsense", r"unknown command, try help")


def test_backspace_and_crlf(q, args):
    q.type("helx\bp\r\n")  # backspace, then CR LF
    q.expect(r"commands: temp")
    q.command("selftest", r"selftest ok")


def test_line_too_long_is_refused_and_console_recovers(q, args):
    q.command("x" * 100, r"line too long")
    q.command("selftest", r"selftest ok")


def test_temperature_travels_sensor_i2c_queue_can_console(q, args):
    # QEMU rounds down to 1/256 C, so 84063 is what gives exactly 84.0625.
    for milli_c, text in ((23500, r"23\.500"), (-7250, r"-7\.250"), (84063, r"84\.062")):
        q.set_temperature(milli_c)
        time.sleep(1.2)  # the sensor task reads every 500 ms
        m = q.command("temp", rf"temp {text} C, (\d+) ms old")
        assert int(m[1]) < 700, f"stale reading: {m[1]} ms"


def test_can_frames_keep_flowing(q, args):
    first = can_counters(q)
    time.sleep(1.6)
    second = can_counters(q)
    assert second[0] >= first[0] + 2, (first, second)
    assert second[3] >= first[3] + 2, "node B did not receive"
    assert second[1:3] == (0, 0) and second[4] == "error-active", second


def test_isotp_multi_frame_message(q, args):
    # 40 bytes = 1 first frame + 1 flow control + 5 consecutive frames
    q.command("isotp", r"isotp ok: 40 bytes in 7 CAN frames")


def test_damaged_frames_drive_node_to_bus_off_and_recover(q, args):
    q.command("canfault", r"damaging the next 32 frames")
    time.sleep(0.8)
    _, errors, tec, _, state = can_counters(q)
    assert (errors, tec, state) == (32, 256, "bus-off"), (errors, tec, state)
    q.command("recover", r"state=error-active")
    q.set_temperature(30000)
    time.sleep(1.2)
    q.command("temp", r"temp 30\.000 C")


def test_no_input_lost_and_stacks_have_room(q, args):
    for _ in range(20):
        q.command("selftest", r"selftest ok")
    m = q.command("stats", r"uptime_ms=(\d+) rx_irq=(\d+) rx_dropped=(\d+) readings_dropped=(\d+)\r")
    assert int(m[1]) > 0 and int(m[2]) > 0, m[0]
    assert (m[3], m[4]) == ("0", "0"), m[0]
    m = q.expect(r"stack_free_words sensor=(\d+) can=(\d+) console=(\d+)\r")
    assert min(int(m[1]), int(m[2]), int(m[3])) > 64, m[0]


def test_hard_fault_reports_the_faulting_line(args):
    q = Qemu(args)
    try:
        q.expect(r"ready")
        q.type("fault\r")
        m = q.expect(r"HARDFAULT pc=0x([0-9a-f]{8}) lr=0x[0-9a-f]{8} cfsr=0x([0-9a-f]{8})"
                     r" bfar=0x([0-9a-f]{8})")
        assert m[3] == "cafe0000", m[0]
        where = subprocess.run([args.cross + "addr2line", "-f", "-e", args.elf, "0x" + m[1]],
                               capture_output=True, text=True, check=True).stdout
        assert "cause_fault" in where and "main.c" in where, where
    finally:
        q.close()


def test_missing_sensor_is_reported_once_and_console_lives(args):
    q = Qemu(args, sensor=False)
    try:
        q.expect(r"sensor error CL_ERR_NACK_ADDR")
        time.sleep(1.6)
        q.command("temp", r"temp: nothing received yet")
        assert q.out.count("sensor error") == 1, q.out
    finally:
        q.close()


def test_no_heap_in_the_image(args):
    names = subprocess.run([args.cross + "nm", args.elf], capture_output=True, text=True,
                           check=True).stdout.split()
    bad = {"malloc", "calloc", "realloc", "free", "_sbrk", "_malloc_r", "pvPortMalloc"}
    assert not bad & set(names), bad & set(names)


def test_gdb_tour(args):
    """The walkthrough in firmware/DEBUGGING.md, run as a script."""
    sock = os.path.join(tempfile.mkdtemp(), "gdb")
    q = Qemu(args, extra=("-chardev", f"socket,path={sock},server=on,wait=off,id=gdb0",
                          "-gdb", "chardev:gdb0", "-S"))
    try:
        q.type("temp\rfault\r")
        run = subprocess.run(
            shlex.split(args.gdb) + ["-q", "-batch", "-nx", args.elf,
                                     "-ex", f"target remote {sock}", "-x", "tools/gdb/tour.gdb"],
            capture_output=True, text=True, timeout=60)
        log = run.stdout + run.stderr
        for want in ("first stack pointer 0x20400000", "data_check 0x12345678",
                     "exception number 16", 'running task "console"', 'command "temp"',
                     "cause_fault + ", "CFSR 0x8200 BFAR 0xcafe0000"):
            assert want in log, f"missing {want!r} in gdb output:\n{log}"
    finally:
        q.close()
        shutil.rmtree(os.path.dirname(sock), ignore_errors=True)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--qemu", default="qemu-system-arm")
    p.add_argument("--gdb", default="gdb-multiarch")
    p.add_argument("--cross", default="arm-none-eabi-")
    p.add_argument("--elf", default="build/rtos/canlite-rtos.elf")
    p.add_argument("-k", default="", help="run only tests whose name contains this")
    p.add_argument("--limit", type=int, default=240, help="seconds for the whole run")
    args = p.parse_args()
    time_limit.start(args.limit)

    tests = [(n, f) for n, f in globals().items() if n.startswith("test_") and args.k in n]
    failed = 0
    for name, fn in tests:
        q = None
        try:
            if fn.__code__.co_argcount == 2:
                q = Qemu(args)
                q.expect(r"canlite-rtos ready")
                fn(q, args)
            else:
                fn(args)
            print(f"ok    {name}")
        except Exception as e:  # report and go on to the next test
            failed += 1
            print(f"FAIL  {name}: {e}")
        finally:
            if q:
                q.close()
    print(f"{len(tests)} tests in QEMU, {failed} failures")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
