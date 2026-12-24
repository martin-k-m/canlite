#!/usr/bin/env python3
"""Update the FreeRTOS firmware on an emulated Cortex-M3, and pull the plug.

The bootloader and the firmware run in QEMU. The flash is a file on this computer.
"Power cut" means: the flash step stops part way, and QEMU is killed (SIGKILL). RAM,
registers and peripherals are gone. A new QEMU then starts with the same flash file.

This script is the tester. It has its own ISO-TP, written here in Python, and talks to
the bootloader with CAN frames in slcan text form on the second UART.

    python3 tools/boot_qemu.py                    every flash step, stopped after 7 bytes
    python3 tools/boot_qemu.py --stride 8         every 8th step (quick)
    python3 tools/boot_qemu.py --random-kills 200 also kill at random moments

Python standard library only.
"""
import argparse
import json
import os
import random
import re
import select
import shlex
import socket
import struct
import subprocess
import sys
import tempfile
import time
import zlib
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import time_limit
from boot_image import make_image

SECTOR, SLOT_SIZE, PAGE = 0x1000, 0x20000, 256
SLOT = (2 * SECTOR, 2 * SECTOR + SLOT_SIZE)
FLASH_SIZE = 2 * SECTOR + 2 * SLOT_SIZE
MACHINE_RAM = 16 << 20
MAILBOX, UPDATE_REQUEST = 0x203FFF00, 0x55504454
NEVER = -1


class PowerCut(Exception):
    pass


class Device:
    """One power-on of the machine. Leaving the with block pulls the plug."""

    def __init__(self, args, flash, cut=NEVER, tear=0, update=False, link=False):
        self.dir = tempfile.TemporaryDirectory()
        words = [(MAILBOX + 4, cut + 1), (MAILBOX + 8, tear)]
        if update:  # like holding a "stay in the bootloader" button while switching on
            words.append((MAILBOX, UPDATE_REQUEST))
        cmd = shlex.split(args.qemu) + [
            "-M", "mps2-an385,memory-backend=flash", "-m", "16M", "-object",
            f"memory-backend-file,id=flash,size=16M,mem-path={flash},share=on",
            "-kernel", args.bootloader, "-display", "none", "-monitor", "none",
            "-device", "tmp105,address=0x48,id=sensor", "-serial", "stdio"]
        for addr, value in words:
            cmd += ["-device", f"loader,addr={addr:#x},data={value:#x},data-len=4"]
        self.can = None
        path = os.path.join(self.dir.name, "can")
        if link:
            cmd += ["-serial", f"unix:{path},server=on,wait=on"]
        else:
            # Time from the number of instructions (32 ns each), not from this computer's
            # clock. So a slow computer cannot make the watchdog run out early.
            cmd += ["-serial", "null", "-icount", "shift=5,sleep=off"]
        self.errors = open(os.path.join(self.dir.name, "stderr"), "w+")
        self.proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=self.errors)
        self.text, self.seen, self.can_in = "", 0, b""
        time_limit.running.add(self)
        if link:
            self.can = socket.socket(socket.AF_UNIX)
            self.can.settimeout(30)  # a machine that stops reading must not hang the test
            for _ in range(500):
                try:
                    self.can.connect(path)
                    break
                except OSError:
                    time.sleep(0.01)
            else:
                self.__exit__()
                raise AssertionError("QEMU did not open its CAN socket: " + self.text[-400:])

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.proc.kill()  # SIGKILL: QEMU gets no chance to tidy up
        self.proc.wait()
        time_limit.running.discard(self)
        self.proc.stdin.close()
        self.proc.stdout.close()
        self.errors.close()
        if self.can:
            self.can.close()
        self.dir.cleanup()

    def said(self):
        """All output, also what nobody has read yet. Only after QEMU was killed."""
        try:
            rest = os.read(self.proc.stdout.fileno(), 65536).decode("ascii", "replace")
        except (OSError, ValueError):  # another thread is closing this machine
            rest = ""
        return self.text + rest

    def pump(self, timeout):
        """Read whatever arrives within the timeout, on either UART."""
        sources = [self.proc.stdout] + ([self.can] if self.can else [])
        for s in select.select(sources, [], [], timeout)[0]:
            data = os.read(s.fileno(), 65536)
            if not data:
                self.errors.seek(0)
                raise AssertionError("QEMU ended: " + self.errors.read()[-400:])
            if s is self.can:
                self.can_in += data
            else:
                self.text += data.decode("ascii", "replace")
        if "POWER CUT\r\n" in self.text:
            raise PowerCut

    def expect(self, pattern, timeout=60.0):
        end = time.monotonic() + timeout
        while True:
            m = re.compile(pattern).search(self.text, self.seen)
            if m:
                self.seen = m.end()
                return m
            if time.monotonic() > end:
                raise AssertionError(f"no {pattern!r} in {self.text[-400:]!r}")
            self.pump(0.2)

    def type(self, line):
        self.proc.stdin.write(line.encode() + b"\r")
        self.proc.stdin.flush()

    # ---------------------------------------------------------- CAN and ISO-TP

    def send_frame(self, data):
        data = data.ljust(8, b"\xCC")
        self.can.sendall(b"t7E08" + data.hex().upper().encode() + b"\r")

    def frame(self, timeout=30.0):
        end = time.monotonic() + timeout
        while b"\r" not in self.can_in:
            if time.monotonic() > end:
                raise AssertionError("no CAN frame from the device")
            self.pump(0.2)
        line, self.can_in = self.can_in.split(b"\r", 1)
        assert line[:4] == b"t7E8", line
        return bytes.fromhex(line[5:].decode())

    def ask(self, request):
        """Send one ISO-TP message and return the answer."""
        if len(request) <= 7:
            self.send_frame(bytes([len(request)]) + request)
        else:
            self.send_frame(bytes([0x10 | len(request) >> 8, len(request) & 0xFF]) + request[:6])
            rest, number, room = request[6:], 1, 0
            while rest:
                if room == 0:
                    fc = self.frame()
                    assert fc[0] == 0x30, fc.hex()
                    room = fc[1] or len(request)
                self.send_frame(bytes([0x20 | number]) + rest[:7])
                rest, number, room = rest[7:], (number + 1) & 15, room - 1
        first = self.frame()
        if first[0] >> 4 == 0:
            return first[1:1 + first[0]]
        length, data = (first[0] & 15) << 8 | first[1], first[2:]
        self.send_frame(b"\x30\x00\x00")
        while len(data) < length:
            data += self.frame()[1:]
        return data[:length]


def update(dev, image):
    """The whole update. Returns b"" or the refusal."""
    requests = [b"\x34" + image[:20]]
    for i in range(0, len(image), PAGE):
        requests.append(bytes([0x36, (i // PAGE + 1) & 0xFF]) + image[i:i + PAGE])
    for request in requests + [b"\x37", b"\x11\x01"]:
        answer = dev.ask(request)
        if answer[0] != request[0] + 0x40:
            return answer
    return b""


# --------------------------------------------------------------------- flash

def record(seq, slot, prev, confirmed, tries):
    raw = b"BDCR" + struct.pack("<IBBBB", seq, slot, prev, confirmed, tries)
    return raw + struct.pack("<I", zlib.crc32(raw))


def factory(path, image):
    """A new device: the image in slot 0, confirmed. The file is sparse."""
    flash = bytearray(b"\xFF" * FLASH_SIZE)
    flash[0:16] = record(1, 0, 0xFF, 1, 0)
    flash[SLOT[0]:SLOT[0] + len(image)] = image
    path.write_bytes(flash)
    os.truncate(path, MACHINE_RAM)


def in_slot(path, slot, image):
    with open(path, "rb") as f:
        f.seek(SLOT[slot])
        return f.read(len(image)) == image


# --------------------------------------------------------------------- cases

class Bench:
    def __init__(self, args):
        self.args = args
        folder = Path(args.images)
        self.image = {name: make_image((folder / f"app-{name}.bin").read_bytes(), int(name[0]))
                      for name in ("1", "2", "3", "2-hang")}
        shm = "/dev/shm" if os.access("/dev/shm", os.W_OK) else None
        self.dir = tempfile.TemporaryDirectory(dir=shm)
        self.seconds = {}  # how long each phase takes, for the random kills

    def flash(self, name):
        path = Path(self.dir.name) / name
        factory(path, self.image["1"])
        return path

    def settle(self, path, **power):
        """Switch on, wait until some firmware says it is confirmed. Returns its version
        and the number of flash steps it took."""
        with Device(self.args, path, **power) as dev:
            m = dev.expect(r"\nversion (\d+) slot (\d) confirmed, flash steps (\d+)\r")
            version, slot = int(m[1]), int(m[2])
            assert in_slot(path, slot, self.image[str(version)]), "the slot is not that image"
            return version, int(m[3])

    def learn(self, name):
        """One update without a cut: flash steps before and after the reset."""
        path = self.flash("learn-" + name)
        t0 = time.monotonic()
        with Device(self.args, path, update=True, link=True) as dev:
            assert update(dev, self.image[name]) == b""
            first = int(dev.expect(r"reset, flash steps (\d+)\r")[1])
        t1 = time.monotonic()
        version, second = self.settle(path)
        self.seconds["update", name], self.seconds["start", name] = t1 - t0, time.monotonic() - t1
        assert version == (2 if name == "2" else 1), version
        return first, second

    def recover(self, path, name):
        """After the cut: does good firmware run, and does the next update work?"""
        version, _ = self.settle(path)
        assert version in ((1, 2) if name == "2" else (1,)), f"version {version} runs"
        with Device(self.args, path, update=True, link=True) as dev:
            assert update(dev, self.image["3"]) == b"", "the next update was refused"
        assert self.settle(path)[0] == 3, "the next update did not start"
        return version

    def cut(self, name, first, step, tear):
        """Cut the power at one flash step, counted from the start of the update."""
        path = self.flash(f"cut-{name}-{step}-{tear}")
        try:
            if step < first:
                with Device(self.args, path, cut=step, tear=tear, update=True, link=True) as dev:
                    update(dev, self.image[name])
            else:
                with Device(self.args, path, update=True, link=True) as dev:
                    assert update(dev, self.image[name]) == b""
                self.settle(path, cut=step - first, tear=tear)
        except PowerCut:
            return self.recover(path, name)
        raise AssertionError("the cut did not happen")

    def random_kill(self, name, seed):
        """No help from the flash model: kill QEMU after a random time."""
        rng = random.Random(seed)
        path = self.flash(f"kill-{name}-{seed}")
        phase = rng.choice(("update", "start"))
        real_pump = Device.pump

        class Doomed(Device):
            def pump(self, timeout):
                left = killer_at - time.monotonic()
                if left <= 0:
                    raise PowerCut
                real_pump(self, min(timeout, left))

        if phase == "start":
            with Device(self.args, path, update=True, link=True) as dev:
                assert update(dev, self.image[name]) == b""
        killer_at = time.monotonic() + rng.uniform(0, self.seconds[phase, name])
        try:
            with Doomed(self.args, path, update=phase == "update", link=phase == "update") as dev:
                if phase == "update":
                    update(dev, self.image[name])
                else:
                    dev.expect(r"\nversion \d+ slot \d confirmed")
        except PowerCut:
            pass
        return self.recover(path, name)


# ------------------------------------------------------------- single tests

def test_update_from_the_running_firmware(b):
    """No button: the running firmware restarts into the bootloader by itself."""
    path = b.flash("live")
    with Device(b.args, path, link=True) as dev:
        dev.expect(r"\nversion 1 slot 0 confirmed")
        dev.type("update")
        dev.expect(r"boot: waiting for an update")
        assert update(dev, b.image["2"]) == b""
        dev.expect(r"boot: slot 1 version 2 on trial, tries left 2")
        dev.expect(r"\nversion 2 slot 1 confirmed")
        dev.type("isotp")  # it is the whole FreeRTOS firmware, not a stub
        dev.expect(r"isotp ok: 40 bytes in 7 CAN frames")


def test_firmware_that_hangs_is_rolled_back_by_the_watchdog(b):
    path = b.flash("hang")
    with Device(b.args, path, update=True, link=True) as dev:
        assert update(dev, b.image["2-hang"]) == b""
    with Device(b.args, path) as dev:
        for left in (2, 1, 0):
            dev.expect(rf"boot: slot 1 version 2 on trial, tries left {left}\r")
        dev.expect(r"boot: slot 0 version 1 confirmed")
        dev.expect(r"\nversion 1 slot 0 confirmed")


def test_old_and_damaged_images_are_refused(b):
    path = b.flash("refuse")
    before = path.read_bytes()[:SLOT[1]]
    good = b.image["2"]
    damaged = good[:5000] + bytes([good[5000] ^ 1]) + good[5001:]
    with Device(b.args, path, update=True, link=True) as dev:
        assert dev.ask(b"\x22\xF1\x89") == b"\x62\xF1\x89\x01\0\0\0\0\x01"
        assert update(dev, b.image["1"]) == b"\x7F\x34\x22"     # same version
        assert update(dev, damaged) == b"\x7F\x37\x72"          # CRC, found at the end
        assert dev.ask(b"\x36\x01" + good[:256]) == b"\x7F\x36\x24"  # no update running
        assert dev.ask(b"\x34" + good[:20])[0] == 0x74
        assert dev.ask(b"\x36\x02" + good[256:512]) == b"\x7F\x36\x73"  # out of order
        assert dev.ask(b"\x36\x01" + good[:256]) == b"\x76\x01"
        assert dev.ask(b"\x37") == b"\x7F\x37\x24"              # cut short
    assert path.read_bytes()[:SLOT[1]] == before, "the record or the running image changed"
    assert b.recover(path, "2") == 1


def test_empty_device_waits_and_takes_a_first_image(b):
    path = b.flash("empty")
    with open(path, "r+b") as f:
        f.write(b"\xFF" * FLASH_SIZE)
    with Device(b.args, path, link=True) as dev:
        dev.expect(r"boot: no image to start")
        assert update(dev, b.image["1"]) == b""
        dev.expect(r"\nversion 1 slot 0 confirmed")


# ---------------------------------------------------------------------- main

def run_all(pool, what, fn, cases):
    """Run the cases in parallel. Returns {version that ran after: count}, failures."""
    ran, failed = {}, []

    def one(case):
        try:
            return fn(*case), None
        except Exception as e:  # a failed case is a result, not a crash
            return None, f"{what} {case}: {type(e).__name__} {e}"

    for version, error in pool.map(one, cases):
        if error:
            failed.append(error)
        else:
            ran[version] = ran.get(version, 0) + 1
    print(f"{what}: {len(cases)} cases, firmware after recovery {ran}, {len(failed)} failed",
          flush=True)
    for line in failed[:5]:
        print("  FAIL " + line)
    return {"cases": len(cases), "ran after": {f"version {k}": v for k, v in sorted(ran.items())},
            "failed": len(failed)}


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--qemu", default="qemu-system-arm")
    p.add_argument("--bootloader", default="build/rtos/bootloader.elf")
    p.add_argument("--images", default="build/rtos", help="folder with app-*.bin")
    p.add_argument("--stride", type=int, default=1, help="test every n-th flash step")
    p.add_argument("--tear", type=int, default=7, help="bytes the interrupted step completes")
    p.add_argument("--random-kills", type=int, default=0)
    p.add_argument("--jobs", type=int, default=4)
    p.add_argument("--out", help="write the results as JSON")
    p.add_argument("--limit", type=int, default=3600, help="seconds for the whole run")
    args = p.parse_args()
    time_limit.start(args.limit)
    b = Bench(args)
    failed = 0

    tests = [f for n, f in globals().items() if n.startswith("test_")]
    for fn in tests:
        try:
            fn(b)
            print(f"ok    {fn.__name__}")
        except Exception as e:
            failed += 1
            print(f"FAIL  {fn.__name__}: {type(e).__name__} {e}")

    result = {"image bytes": len(b.image["2"]), "tests": len(tests), "tests failed": failed}
    with ThreadPoolExecutor(args.jobs) as pool:
        started = time.monotonic()
        for name, title in (("2", "good update"), ("2-hang", "update that hangs")):
            first, second = b.learn(name)
            steps = list(range(first + second))
            # Always the last steps: there the switch, the tries and the confirm happen.
            steps = [s for s in steps if s % args.stride == 0 or s >= first - 2]
            r = run_all(pool, f"power cut, {title}",
                        lambda step, tear: b.cut(name, first, step, tear),
                        [(s, args.tear) for s in steps])
            r.update({"flash steps": first + second, "steps before the reset": first})
            result[title] = r
            failed += r["failed"]
        if args.random_kills:
            r = run_all(pool, "killed at a random moment", b.random_kill,
                        [("2" if i % 2 else "2-hang", i) for i in range(args.random_kills)])
            result["random kills"] = r
            failed += r["failed"]
        print(f"{time.monotonic() - started:.0f} s, {failed} failures")
    if args.out:
        Path(args.out).write_text(json.dumps(result, indent=1) + "\n")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
