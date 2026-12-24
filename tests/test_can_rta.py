"""Tests for tools/can_rta.py, on paper and against the simulated bus.

    make rta-test
"""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import can_rta  # noqa: E402
import can_rta_check as check  # noqa: E402

MS = 1_000_000


def table(periods_ms, c=MS):
    return [can_rta.Message(i, False, 7, int(t * MS), 0, c) for i, t in enumerate(periods_ms)]


class OnPaper(unittest.TestCase):
    def test_frame_length_formula(self):
        # The closed forms given by the authors: 55 + 10 s and 80 + 10 s bits.
        for size in range(9):
            self.assertEqual(can_rta.worst_frame_bits(size, False), 55 + 10 * size)
            self.assertEqual(can_rta.worst_frame_bits(size, True), 80 + 10 * size)

    def test_published_table(self):
        # Messages A, B, C at 125 kbit/s, 1 ms each. The numbers are the authors'.
        a, b, c = can_rta.all_bounds(table([2.5, 3.5, 3.5]), 8000)
        self.assertEqual((a.busy, a.per_instance), (2 * MS, (2 * MS,)))
        self.assertEqual((b.busy, b.per_instance), (5 * MS, (3 * MS, 1.5 * MS)))
        self.assertEqual((c.busy, c.per_instance), (7 * MS, (3 * MS, 3.5 * MS)))

    def test_overload_has_no_bound(self):
        # Periods of 2.5, 3.25 and 3.25 ms ask for 102 % of the bus.
        with self.assertRaises(ValueError):
            can_rta.response_bound(table([2.5, 3.25, 3.25]), 2, 8000)

    def test_exactly_full_bus_with_inexact_floats(self):
        # These add to exactly 1, but to 0.9999999999999999 as floats. It used to
        # pass the overload check and, with a lower message to block, never finish.
        load = [(1, 3), (1, 27), (1, 45), (1, 38), (1, 53), (1, 22), (772774, 1495395)]
        msgs = [can_rta.Message(i, False, 7, p, 0, c) for i, (c, p) in enumerate(load)]
        msgs.append(can_rta.Message(len(load), False, 7, 10**9, 0, 1))
        with self.assertRaises(ValueError):
            can_rta.response_bound(msgs, len(load) - 1, 1)

    def test_jitter(self):
        # By hand. High: period 10, jitter 4. Low: 3 ms long, so both can be queued at 0
        # and high again at 6. Low starts at 2 and ends at 5.
        high = can_rta.Message(1, False, 0, 10 * MS, 4 * MS, 2 * MS)
        low = can_rta.Message(2, False, 0, 20 * MS, 1 * MS, 3 * MS)
        self.assertEqual(can_rta.response_bound([high, low], 1, 1000).response, 6 * MS)
        self.assertEqual(can_rta.response_bound([high, low], 0, 1000).response, 9 * MS)


class OnTheBus(unittest.TestCase):
    def test_no_short_frame_is_longer_than_the_formula(self):
        frames = [(i, False, b"") for i in range(2048)]
        self.assertLessEqual(max(check.frame_lengths(frames)), can_rta.worst_frame_bits(0, False))

    def test_priority_key_is_the_order_on_the_wire(self):
        ids = [(0x300, False), (0x100 << 18, True), (0x100, False), (0x7FF, False), (0x40001, True)]
        run = [(0, node, i, ext, b"", 0) for node, (i, ext) in enumerate(ids)]
        sent = [(i, ext) for i, ext, _, _ in check.play(500_000, [run])[0]]
        self.assertEqual(sent, sorted(ids, key=lambda m: can_rta.priority_key(*m)))

    def test_response_time_by_hand(self):
        # The low frame starts at 0. The high one is queued 1 ns later and has to wait.
        run = [(0, 0, 0x200, False, b"", 0), (1, 1, 0x100, False, b"", 1)]
        low, high = check.frame_lengths([(0x200, False, b""), (0x100, False, b"")])
        done = check.play(500_000, [run])[0]
        self.assertEqual(done, [(0x200, False, 0, low * 2000), (0x100, False, 1, (low + high) * 2000)])

    def test_published_example_breaks_the_older_bound(self):
        e = check.published_example()
        self.assertEqual("".join(name for name, _, _ in e["frames"]), "ABCABAC")
        self.assertGreater(max(e["seen ns"]), e["older bound, formula length ns"])
        self.assertLessEqual(max(e["seen ns"]), e["corrected bound ns"])
        self.assertLessEqual(max(e["seen ns"]), e["corrected bound, formula length ns"])

    def test_random_sets(self):
        mutants = {name: check.load_mutant(name) for name in check.MUTANTS}
        sets = [check.check_set("unit", n, mutants) for n in range(40)]
        for s in sets:
            self.assertEqual(sum(s["too low"].values()), 0)
            self.assertEqual(s["longer frames"], 0)
        for name in ("no blocking", "no stuff bits", "no jitter from others"):
            self.assertTrue(any(sum(s["mutants"][name].values()) for s in sets), name)


if __name__ == "__main__":
    unittest.main()
