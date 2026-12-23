"""Bus errors in the response time bound, on paper and against the simulated bus.

    make rta-test
"""
import os
import random
import sys
import unittest
from collections import Counter
from dataclasses import replace
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import can_rta  # noqa: E402
import can_rta_check as check  # noqa: E402

MS = 1_000_000
BIT = 8000    # 125 kbit/s


def table(periods_ms, c=MS):
    return [can_rta.Message(i, False, 7, int(t * MS), 0, c) for i, t in enumerate(periods_ms)]


class ErrorsOnPaper(unittest.TestCase):
    def test_no_errors_is_the_old_bound(self):
        messages = table([2.5, 3.5, 3.5])
        self.assertEqual(can_rta.all_bounds(messages, BIT), can_rta.all_bounds(messages, BIT, 0))

    def test_one_message_alone(self):
        # Each error costs 31 bits and one repeat of the only frame there is.
        for k in range(4):
            bound = can_rta.response_bound(table([50]), 0, BIT, k)
            self.assertEqual(bound.response, MS + k * (31 * BIT + MS))

    def test_the_repeated_frame_is_the_longest_of_equal_or_higher_priority(self):
        short = can_rta.Message(1, False, 0, 50 * MS, 0, MS)
        long = can_rta.Message(2, False, 8, 50 * MS, 0, 2 * MS)
        lost = can_rta.response_bound([long, short], 1, BIT, 1).response \
            - can_rta.response_bound([long, short], 1, BIT).response
        self.assertEqual(lost, 31 * BIT + 2 * MS)
        # A longer frame of lower priority is not sent again ahead of us.
        lost = can_rta.response_bound([short, long], 0, BIT, 1).response \
            - can_rta.response_bound([short, long], 0, BIT).response
        self.assertEqual(lost, 31 * BIT + MS)

    def test_errors_tolerated(self):
        alone = table([50])
        step = 31 * BIT + MS
        self.assertEqual(can_rta.errors_tolerated(alone, 0, BIT, MS - 1), -1)
        self.assertEqual(can_rta.errors_tolerated(alone, 0, BIT, MS), 0)
        self.assertEqual(can_rta.errors_tolerated(alone, 0, BIT, MS + 3 * step), 3)
        self.assertEqual(can_rta.errors_tolerated(alone, 0, BIT, MS + 3 * step - 1), 2)

    def test_errors_tolerated_stops_where_the_sender_leaves_error_active(self):
        # 124 bits every 1 ms: the response with k errors is 0.992 + k * 1.240 ms, so
        # the arithmetic alone allows 39 within 50 ms. A sender is bus-off after 32.
        one = table([1], c=124 * BIT)
        self.assertLessEqual(can_rta.response_bound(one, 0, BIT, 39).response, 50 * MS)
        self.assertGreater(can_rta.response_bound(one, 0, BIT, 40).response, 50 * MS)
        self.assertEqual(can_rta.errors_tolerated(one, 0, BIT, 50 * MS), 15)

    def test_an_error_pushes_the_busy_period_into_a_second_instance(self):
        # 1 ms frame every 2 ms. One error costs 0.248 + 1 = 1.248 ms. Busy period:
        # 1.248 + 1 = 2.248 ms, so a second event falls in it, and 1.248 + 2 = 3.248 ms.
        # Instance 0 ends at 2.248 ms. Instance 1 waits 1.248 + 1 = 2.248 ms, was
        # asked for at 2 ms and ends at 3.248 ms: 1.248 ms after its event.
        bound = can_rta.response_bound(table([2]), 0, BIT, 1)
        self.assertEqual(bound.busy, 3_248_000)
        self.assertEqual(bound.per_instance, (2_248_000, 1_248_000))


class ErrorsOnTheBus(unittest.TestCase):
    def test_one_frame_damaged_by_hand(self):
        run = [(0, 0, 0x100, False, b"", 0)]
        length = check.frame_lengths([(0x100, False, b"")])[0]
        for k in range(4):
            done = check.play(125_000, [run], damage=[range(k)])[0]
            self.assertEqual(done[0][3], ((k + 1) * length + k * 31) * BIT)

    def test_random_sets_with_errors(self):
        sets = int(os.environ.get("RTA_ERROR_SETS", "40"))
        total = Counter()
        highest = 0.0
        for number in range(sets):
            messages, seen, bounds, old, runs = damaged_set(number)
            for s, b in zip(seen, bounds):
                self.assertLessEqual(s, b.response, f"set {number}")
                highest = max(highest, s / b.response)
            total["messages"] += len(messages)
            total["runs"] += runs
            total["above the error-free bound"] += sum(s > b.response for s, b in zip(seen, old))
        if "RTA_ERROR_SETS" in os.environ:
            print(f"\n{sets} sets, {dict(total)}, none above the bound with errors, "
                  f"highest seen/bound {highest:.1%}")
        # The errors must matter, or the test above shows nothing.
        self.assertGreater(total["above the error-free bound"], 0)


def damaged_set(number):
    """The worst-case releases of the error-free check, with 1 to 4 frames damaged: in
    a row, or spread over the first 30 attempts. Returns the messages, the longest
    response seen for each, the bounds with and without the errors, and the run count."""
    rng = random.Random(f"errors-{number}")
    errors = 1 + number % 4
    while True:
        bitrate, _, messages = check.random_set(rng)
        bit = 1_000_000_000 // bitrate
        try:
            bounds = can_rta.all_bounds(messages, bit, errors)
        except ValueError:    # no bound for this set
            continue
        nodes = check.place(rng, messages, bounds)
        if nodes is not None:
            break
    best = check.longest_payloads(rng, [(m.can_id, m.ext, m.size) for m in messages])
    measured = [replace(m, c=bits * bit) for m, (_, bits) in zip(messages, best)]
    exact = can_rta.all_bounds(measured, bit, errors)
    plan, damage = [], []
    for run in check.critical_runs(measured, nodes, [d for d, _ in best],
                                   max(b.busy for b in exact)):
        for first in (0, 1, 2, rng.randrange(20)):
            plan.append(run)
            damage.append(range(first, first + errors))
        for _ in range(4):
            plan.append(run)
            damage.append(rng.sample(range(30), errors))
    done = check.play(bitrate, plan, damage=damage)
    if None in done:
        raise RuntimeError(f"set {number}: a send queue overflowed")
    return (messages, check.longest_response(messages, done), exact,
            can_rta.all_bounds(measured, bit), len(plan))


if __name__ == "__main__":
    unittest.main()
