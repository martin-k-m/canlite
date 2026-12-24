"""Worst-case response time of CAN messages.

The analysis is the one in Davis, Burns, Bril and Lukkien, "Controller Area Network
(CAN) schedulability analysis: Refuted, revisited and revised", 2007.

Bus errors: a damaged frame costs an error frame and then the frame again. The bound
can allow for a given number of them. Each one is charged ERROR_BITS bit times plus the
longest frame of this priority or higher (the error term of Tindell and Burns, kept by
Davis et al.; here with a fixed count instead of an error rate).

All times are whole nanoseconds. A response time runs from the event that asks for
the message to the end of its frame, 3 bits of intermission included.
"""
from dataclasses import dataclass
from fractions import Fraction


ERROR_BITS = 31    # longest error signalling and recovery, in bit times
MAX_ERRORS = 15    # most errors in a row that leave a sender error-active (TEC +8 each)


@dataclass(frozen=True)
class Message:
    can_id: int
    ext: bool      # True: 29-bit identifier
    size: int      # data bytes, 0 to 8
    period: int    # shortest time between two events
    jitter: int    # longest delay from the event until the frame is queued
    c: int         # longest time the frame takes on the bus


@dataclass(frozen=True)
class Bound:
    response: int            # the worst case over all instances
    per_instance: tuple      # the bound for instance 0, 1, 2, ... of the busy period
    busy: int                # length of the busy period


def priority_key(can_id, ext):
    """The arbitration field as a number. The smaller number wins the bus."""
    if not ext:
        return can_id << 21
    return (can_id >> 18) << 21 | 0b11 << 19 | (can_id & 0x3FFFF) << 1


def worst_frame_bits(size, ext):
    """Longest data frame in bits, with stuff bits and 3 bits of intermission."""
    stuffable = (54 if ext else 34) + 8 * size    # start bit to the end of the CRC
    stuff = (stuffable - 1) // 4                  # one after 5 bits, then one every 4
    return stuffable + stuff + 13                 # 10 fixed end bits, 3 intermission


def utilisation(messages):
    return sum(m.c / m.period for m in messages)


def ceil_div(a, b):
    return -(-a // b)


def fixed_point(step, start):
    """Repeat x = step(x) until x stops growing."""
    x = start
    while (new := step(x)) != x:
        x = new
    return x


def response_bound(messages, index, bit, errors=0):
    """Bound for messages[index]. The list is sorted, highest priority first.
    bit is the length of one bit. The bound holds if the bus sees at most `errors`
    transmission errors during one busy period.

    It also assumes that every sender stays error-active and resends at once. Above
    MAX_ERRORS errors on one sender that may be false (see errors_tolerated)."""
    me = messages[index]
    higher = messages[:index]
    lower = messages[index + 1:]
    # Exact: as floats, a load of exactly 1 can add to 0.999..., and then busy never stops.
    if sum(Fraction(m.c, m.period) for m in higher + [me]) >= 1:
        raise ValueError("this message and those above it need the whole bus: no bound")

    # A frame on the wire is never interrupted, so one lower frame can be in the way.
    blocking = max((k.c for k in lower), default=0)

    # Time lost to errors: each one, the error frame and one repeat of the longest frame
    # that can be sent again ahead of this message (its own included).
    lost = errors * (ERROR_BITS * bit + max(k.c for k in higher + [me]))

    # The longest time the bus can stay busy with this priority and higher ones.
    busy = fixed_point(
        lambda t: blocking + lost + sum(ceil_div(t + k.jitter, k.period) * k.c for k in higher + [me]),
        me.c)
    instances = ceil_div(busy + me.jitter, me.period)

    responses = []
    for q in range(instances):
        # When does instance q start to send, counted from the start of the busy period?
        # A higher message queued up to one bit after that moment still goes first.
        ahead = blocking + lost + q * me.c
        wait = fixed_point(
            lambda w: ahead + sum(ceil_div(w + k.jitter + bit, k.period) * k.c for k in higher),
            ahead)
        responses.append(me.jitter + wait - q * me.period + me.c)
    return Bound(max(responses), tuple(responses), busy)


def all_bounds(messages, bit, errors=0):
    return [response_bound(messages, i, bit, errors) for i in range(len(messages))]


def errors_tolerated(messages, index, bit, deadline):
    """The most errors per busy period with which messages[index] still meets the
    deadline (counted from its event). -1 if it misses with none. Never more than
    MAX_ERRORS, so that value means "at least this many": nothing is claimed beyond.

    The errors may all hit one sender, in a row. The 16th takes its transmit error
    counter from 0 to 128: it is error-passive and waits 8 more bits before it sends
    again, and a lower priority frame can get in. The bound has neither. The 32nd
    takes it to bus-off and the frame is not sent at all. The count assumes that
    every error counter starts at 0."""
    for errors in range(MAX_ERRORS + 1):
        if response_bound(messages, index, bit, errors).response > deadline:
            return errors - 1
    return MAX_ERRORS
