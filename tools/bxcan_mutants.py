"""Plant one bug at a time in the bxCAN driver and see whether the host tests notice.

The bugs were chosen by hand, so "all caught" says the tests see these mistakes and no more.
A bug that hangs the tests counts as caught (time limit). A bug that does not compile is an error.

  python3 tools/bxcan_mutants.py [name ...]              against tests/test_bxcan.c
  python3 tools/bxcan_mutants.py --adversary [name ...]  against tools/isotp_adversary.c
"""

import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
I = "src/isotp.c"
D, R, L, P = "drivers/bxcan.c", "drivers/bxcan_ring.h", "drivers/bxcan_isotp.c", "drivers/bxcan_regs.h"

# name, file, text (exactly once), replacement
MUTANTS = [
    ("btr-prescaler-off-by-one", D, "(uint32_t)(t->prescaler - 1U)", "(uint32_t)(t->prescaler)"),
    ("btr-ts1-ts2-swapped", P, "#define BXCAN_BTR_TS1_POS 16U", "#define BXCAN_BTR_TS1_POS 20U"),
    ("timing-ignores-tolerance", D, "if (ppm64 > max_error_ppm) {", "if (ppm64 > max_error_ppm && 0) {"),
    ("timing-prescaler-rounds-down", D, "((uint64_t)pclk_hz + per_step / 2U) / per_step", "((uint64_t)pclk_hz) / per_step"),
    ("timing-prescaler-unlimited", D, "if (brp == 0U || brp > 1024U) {", "if (brp == 0U) {"),
    ("timing-sjw-longer-than-ts2", D, "(ts2 < 4U) ? ts2 : 4U", "(ts2 < 4U) ? 4U : 4U"),
    ("init-leaves-sleep-set", D, "bxcan_wr(&r->MCR, BXCAN_MCR_DBF | BXCAN_MCR_INRQ);\n    if (wait_reg",
     "bxcan_wr(&r->MCR, bxcan_rd(&r->MCR) | BXCAN_MCR_INRQ);\n    if (wait_reg"),
    ("init-does-not-wait-for-inak", D, "if (wait_reg(can, &r->MSR, BXCAN_MSR_INAK | BXCAN_MSR_SLAK, BXCAN_MSR_INAK) != CL_OK) {",
     "if (0) {"),
    ("init-does-not-wait-to-join", D, "if (wait_reg(can, &r->MSR, BXCAN_MSR_INAK, 0) != CL_OK) {", "if (0) {"),
    ("wait-without-clock-limit", D, ">= can->cfg.timeout_ms) {\n            break;", ">= can->cfg.timeout_ms) {\n            (void)0;"),
    ("wait-breaks-when-clock-wraps", D, "if (can->cfg.now_ms(can->cfg.ctx) - start >= can->cfg.timeout_ms) {",
     "if (can->cfg.now_ms(can->cfg.ctx) >= start + can->cfg.timeout_ms) {"),
    ("filter-ignores-ide", D, "| BXCAN_IR_IDE | BXCAN_IR_RTR;", "| BXCAN_IR_RTR;"),
    ("filter-list-mode-forgotten", D, "lists |= 1U << bank;", "(void)0;"),
    ("filter-without-finit", D, "bxcan_wr(&r->FMR, bxcan_rd(&r->FMR) | BXCAN_FMR_FINIT);", "(void)0;"),
    ("filter-finit-left-on", D, "bxcan_wr(&r->FMR, bxcan_rd(&r->FMR) & ~BXCAN_FMR_FINIT);", "(void)0;"),
    ("filter-clobbers-can1-banks", D, "bxcan_wr(&r->FA1R, bxcan_rd(&r->FA1R) & ~mine);", "bxcan_wr(&r->FA1R, 0);"),
    ("rx-fifo-not-released", D, "bxcan_wr(&r->RF0R, BXCAN_RFR_RFOM);", "(void)0;"),
    ("rx-release-with-or-equals", D, "bxcan_wr(&r->RF0R, BXCAN_RFR_RFOM);", "bxcan_wr(&r->RF0R, bxcan_rd(&r->RF0R) | BXCAN_RFR_RFOM);"),
    ("rx-does-not-wait-for-release", D, " || (rfr & BXCAN_RFR_RFOM) != 0U) {", ") {"),
    ("rx-overrun-not-counted", D, "bump(can, BXCAN_N_OVERRUN);", "(void)0;"),
    ("rx-length-not-limited", D, "(uint8_t)((dlc > 8U) ? 8U : dlc)", "(uint8_t)dlc"),
    ("ring-one-too-many", R, "if (head - tail > r->mask) {", "if (head - tail > r->mask + 1U) {"),
    ("tx-no-abort", D, "if (!aborting && worst", "if (0 && !aborting && worst"),
    ("tx-aborts-for-less-urgent", D, "q[pos].key < can->slot[worst].key) {", "q[pos].key != can->slot[worst].key) {"),
    ("tx-aborts-most-urgent", D, "s->key > can->slot[worst].key) {", "s->key < can->slot[worst].key) {"),
    ("tx-aborted-frame-lost", D, "queue_insert(can, &s->msg, s->key, s->seq);", "(void)0;"),
    ("tx-aborted-frame-to-the-back", D, "queue_insert(can, &s->msg, s->key, s->seq);", "queue_insert(can, &s->msg, s->key, can->next_seq++);"),
    ("tx-abort-ignores-txok", D, "if ((tsr & BXCAN_TSR_TXOK(m)) != 0U) {", "if ((tsr & BXCAN_TSR_TXOK(m)) != 0U && !s->aborting) {"),
    ("tx-same-id-in-two-mailboxes", D, "if (key_in_mailbox(can, q[pos].key)) {", "if (0) {"),
    ("tx-tsr-with-or-equals", D, "bxcan_wr(&can->cfg.regs->TSR, BXCAN_TSR_ABRQ(worst));", "bxcan_wr(&can->cfg.regs->TSR, tsr | BXCAN_TSR_ABRQ(worst));"),
    ("tx-no-room-kept-for-aborted", D, "if (tx_pending(can) < can->cfg.tx_cap) {", "if (can->queued < can->cfg.tx_cap) {"),
    ("tx-txrq-before-data", D, "bxcan_wr(&box->TDTR, e->msg.len);", "bxcan_wr(&box->TIR, tir | BXCAN_IR_TXRQ);\n    bxcan_wr(&box->TDTR, e->msg.len);"),
    ("tx-send-without-critical-section", D, "    const uint32_t irq = bxcan_irq_save();\n    if (tx_pending(can)",
     "    const uint32_t irq = 0;\n    if (tx_pending(can)"),
    ("tx-ide-key-wrong", D, "| (3U << 19U) |", "| (0U << 19U) |"),
    ("sce-interrupt-storm", D, "bxcan_wr(&r->IER, ier & ~seen);", "bxcan_wr(&r->IER, ier);"),
    ("sce-never-armed-again", D, "bxcan_wr(&r->IER, ier | arm);", "(void)0;"),
    ("bus-off-keeps-old-frames", D, "            drop_all(can, CL_ERR_BUS_OFF);\n", ""),
    ("bus-off-send-accepted", D, "if (can->state != BXCAN_RUNNING || (bxcan_rd(&can->cfg.regs->ESR) & BXCAN_ESR_BOFF) != 0U) {",
     "if (can->state != BXCAN_RUNNING) {"),
    ("recovery-stays-in-init", D, "            bxcan_wr(&r->MCR, BXCAN_MCR_DBF);\n            can->state", "            can->state"),
    ("recovery-does-not-wait-for-boff", D, " && (esr & BXCAN_ESR_BOFF) == 0U) {\n            can->state = BXCAN_RUNNING;", ") {\n            can->state = BXCAN_RUNNING;"),
    ("recovery-without-pause", D, "now - can->since_ms >= can->cfg.recover_wait_ms) {", "now - can->since_ms >= 0U) {"),
    ("restart-keeps-old-frames", D, "bxcan_wr(&r->TSR, BXCAN_TSR_ABRQ(0U) | BXCAN_TSR_ABRQ(1U) | BXCAN_TSR_ABRQ(2U));", "(void)0;"),
    ("restart-does-not-wait-for-mailboxes", D, "if (wait_reg(can, &r->TSR, empty, empty) != CL_OK) {", "if (0) {"),
    ("restart-without-lock", D, "    const uint32_t irq = bxcan_irq_save();\n    bxcan_wr(&r->IER, 0);", "    const uint32_t irq = 0;\n    bxcan_wr(&r->IER, 0);"),
    ("restart-interrupts-left-on", D, "bxcan_irq_save();\n    bxcan_wr(&r->IER, 0);", "bxcan_irq_save();"),
    ("restart-forgets-bus-off", D, "can->state = off ? BXCAN_REC_LISTEN : BXCAN_RUNNING;", "can->state = (off && 0) ? BXCAN_REC_LISTEN : BXCAN_RUNNING;"),
    ("stmin-from-queueing", L, "    if (l->cf_out) {\n        return true;\n    }\n", "    if (l->cf_out) {\n        return false;\n    }\n"),
    ("stmin-one-tick-short", L, "passed <= tp->tx_stmin_ms", "passed < tp->tx_stmin_ms"),
    ("stmin-lost-behind-a-dead-go-on", L, "isotp_fc_due(l->tp, now_ms)", "l->tp->fc_pending"),
    ("isotp-ok-when-only-queued", L, "l->tp->tx_confirm = true;", "l->tp->tx_confirm = false;"),
    ("isotp-misses-a-short-bus-off", L, "} else if (dropped) {", "} else if (0) {"),
    ("isotp-frame-without-room-looks-sent", L, "== ISOTP_TX_WAIT_SENT && !message_waits(l) &&", "== ISOTP_TX_WAIT_SENT &&"),
    ("isotp-new-send-blamed-for-old-drop", L, "        l->drops = l->can->tx_drops;\n", ""),
    ("isotp-blocked-flow-control-not-timed", L, "blocked = l->has_waiting ||", "blocked = message_waits(l) ||"),
    ("isotp-old-flow-control-kept", L, "        l->has_waiting = false; /* a flow", "        /* a flow"),
    ("empty-flush-counted", D, "if (why == CL_ERR_BUS_OFF || tx_pending(can) != 0U) {", "if (1) {"),
    ("idle-bus-off-not-counted", D, "if (why == CL_ERR_BUS_OFF || tx_pending", "if (tx_pending"),
    ("isotp-old-frame-goes-out-later", L, "        l->has_waiting = l->has_waiting && !message_waits(l);\n        l->drops", "        l->drops"),
    ("isotp-waits-for-ever", L, "now_ms - l->moved_ms > l->tp->cfg.timeout_ms", "0"),
    ("isotp-slow-bus-times-out", L, "} else if (!l->timing || tx_ok != l->tx_ok) {", "} else if (!l->timing) {"),
    ("flush-not-counted", D, "        can->tx_drops = ++drop_serial;\n", ""),
    ("restart-not-counted", D, "can->tx_drops = ++drop_serial; /*", "/*"),
    ("restart-forgets-the-count", D, "can->tx_drops = ++drop_serial; /*", "can->tx_drops = 1U; /*"),
    ("isotp-dropped-frame-counts-as-sent", L, "                fail_send(l, st);\n", "                (void)0;\n"),
    ("isotp-frame-lost-when-full", L, "        if (st == CL_ERR_BUSY) {", "        if (st == CL_ERR_BUSY && 0) {"),
    ("gap-ignored", L, "if (l->can->rx_after_gap) {", "if (0) {"),
    ("gap-of-a-full-fifo-not-marked", D, "            mark_gap(can, false); /*", "            /*"),
    ("gap-of-a-full-ring-not-marked", D, "            can->rx_gap = 1; /*", "            /*"),
    ("gap-of-a-restart-not-marked", D, "    mark_gap(can, true);\n", ""),
    ("gap-of-a-bus-off-not-marked", D, "            mark_gap(can, true); /*", "            /*"),
    ("gap-marked-in-front-only", D, "(uint8_t)(held + (open ? 1U : 0U))", "(uint8_t)1U"),
    ("isotp-waiting-go-on-kept", L, "    l->has_waiting = l->has_waiting && !stale_go_on(l, now_ms);\n", ""),
    ("isotp-late-go-on-kept", L, "(int32_t)(now_ms - l->tp->rx_deadline_ms) > 0)", "0)"),
]

# Bugs that isotp_adversary has to find: these of the list above, and some in src/isotp.c.
# Three are not here, because 20,000 random runs did not find them: gap-of-a-full-fifo-not-marked,
# gap-marked-in-front-only and gap-of-a-bus-off-not-marked. tests/test_bxcan.c finds them.
ADVERSARY = [
    "tx-aborted-frame-lost", "tx-aborted-frame-to-the-back", "tx-abort-ignores-txok", "tx-same-id-in-two-mailboxes",
    "tx-send-without-critical-section", "bus-off-keeps-old-frames", "restart-keeps-old-frames",
    "recovery-stays-in-init", "ring-one-too-many", "rx-does-not-wait-for-release",
    "isotp-ok-when-only-queued", "isotp-misses-a-short-bus-off", "isotp-frame-without-room-looks-sent",
    "isotp-new-send-blamed-for-old-drop", "isotp-old-frame-goes-out-later", "isotp-waits-for-ever",
    "isotp-frame-lost-when-full", "flush-not-counted", "restart-not-counted",
    "gap-ignored", "gap-of-a-full-ring-not-marked", "gap-of-a-restart-not-marked",
    "isotp-waiting-go-on-kept", "isotp-late-go-on-kept",
    "stmin-from-queueing", "stmin-one-tick-short", "stmin-lost-behind-a-dead-go-on",
]
ISOTP_MUTANTS = [
    ("too-long-message-keeps-the-old-reception", I, "            rx_abort(it, CL_ERR_OVERFLOW);\n        }\n        it->fc", "        }\n        it->fc"),
    ("go-on-for-a-dead-reception", I, "if (it->fc_status == FC_CTS && it->rx_state", "if (0 && it->rx_state"),
    ("sequence-number-not-checked", I, "if ((f->data[0] & 0x0FU) != it->rx_sn) {", "if (0) {"),
    ("clock-wrap-breaks-the-timeouts", I, "return (int32_t)(now - deadline) > 0;", "return now > deadline;"),
    ("reception-never-times-out", I, "if (it->rx_state == ISOTP_RX_WAIT_CF && time_after(", "if (0 && time_after("),
    ("no-flow-control-never-times-out", I, "if (it->tx_state == ISOTP_TX_WAIT_FC && time_after(", "if (0 && time_after("),
    ("untaken-message-overwritten", I, "    if (it->rx_state == ISOTP_RX_READY) {\n        it->rx_dropped++; /*", "    if (0) {\n        it->rx_dropped++; /*"),
    ("message-ends-one-frame-early", I, "if (it->rx_pos >= it->rx_len) {", "if (it->rx_pos + 7U >= it->rx_len) {"),
    ("overflow-answer-ignored", I, "        tx_abort(it, CL_ERR_OVERFLOW);\n", "        it->tx_state = ISOTP_TX_SEND_CF;\n"),
]


def main():
    wanted = sys.argv[1:]
    adversary = "--adversary" in wanted
    wanted = [w for w in wanted if w != "--adversary"]
    if adversary:
        todo = [m for m in MUTANTS if m[0] in ADVERSARY] + ISOTP_MUTANTS
        if len(todo) != len(ADVERSARY) + len(ISOTP_MUTANTS):
            raise SystemExit("a name in ADVERSARY is not in MUTANTS")
        target = ["isotp-adversary", "ADVERSARY_SEEDS=20000", "ADVERSARY_STOP=stop"]
    else:
        todo = MUTANTS
        target = ["bxcan-test"]
    todo = [m for m in todo if not wanted or m[0] in wanted]
    missed = []
    with tempfile.TemporaryDirectory() as tmp:
        tree = Path(tmp) / "tree"
        shutil.copytree(ROOT, tree, ignore=shutil.ignore_patterns(".git", "third_party", "build"))
        env = dict(os.environ, MAKEFLAGS="")
        # Only warnings that a planted bug causes (an unused variable) are allowed.
        cmd = ["make", "-s", *target, "BXCAN_WARN=-std=c11"]
        first = subprocess.run(cmd, cwd=tree, env=env, capture_output=True, text=True, timeout=300)
        if first.returncode != 0:
            raise SystemExit("the tests fail without a planted bug:\n" + first.stdout[-2000:] + first.stderr[-2000:])
        for name, file, a, b in todo:
            path = tree / file
            good = path.read_text()
            if good.count(a) != 1:
                raise SystemExit(f"{name}: text found {good.count(a)} times in {file}")
            path.write_text(good.replace(a, b))
            try:
                p = subprocess.run(cmd, cwd=tree, env=env, capture_output=True, text=True, timeout=300 if adversary else 60)
                out = p.stdout + p.stderr
                failed = re.findall(r"^FAIL (\w+)", p.stdout, re.M)
                if p.returncode != 0 and not failed and "Sanitizer" not in out and "runtime error" not in out:
                    raise SystemExit(f"{name}: did not build or crashed oddly:\n{out[-2000:]}")
                how = "sanitizer" if p.returncode != 0 and not failed else ", ".join(failed)
            except subprocess.TimeoutExpired:
                how = "tests hang"
            path.write_text(good)
            print(f"{'caught' if how else 'MISSED':7} {name}: {how}", flush=True)
            if not how:
                missed.append(name)
    print(f"\n{target[0]}, planted bugs: {len(todo) - len(missed)} of {len(todo)} planted bugs caught")
    return 1 if missed else 0


if __name__ == "__main__":
    sys.exit(main())
