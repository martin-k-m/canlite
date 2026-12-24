#!/bin/sh
# Mutation check: do the tests notice when the code is wrong?
#
# For each entry in MUTANTS, this copies the repo to a scratch folder, makes one
# small deliberate bug in one file, and runs `make test` (and the fuzz replay, and
# the vcan interop demo for ISO-TP bugs), and reports every check that fails. A
# mutant is "caught" if at least one does. A mutant that nothing catches is a hole in the tests.
#
# These are bugs I chose by hand, not a random sample, so "all caught" shows the
# tests are sensitive to these particular mistakes and nothing more.
#
# Usage: tools/mutation-check.sh [name ...]      (default: all)
# Needs: make, a C compiler, python3. The vcan part needs Linux with the vcan module.
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
WORK=$(mktemp -d "${TMPDIR:-/tmp}/canlite-mutants.XXXXXX")
trap 'rm -rf "$WORK"' EXIT

# name|file|text to find (exactly once)|replacement
MUTANTS='
skip-crc-compare|src/can.c|if (got_crc != want_crc) {|if (got_crc != want_crc && 0) {
stuff-after-six|src/can.c|if (e->run == 5U) {|if (e->run == 6U) {
dlc-table-typo|src/can.c|20, 24, 32, 48, 64}|20, 24, 32, 48, 63}
delimiter-unchecked|src/can.c|if (tail[0] != 1U || tail[2] != 1U) {|if (tail[0] != 1U) {
crc17-poly-typo|src/can.c|#define CRC17_POLY 0x1685BU|#define CRC17_POLY 0x1685AU
fd-crc-width-boundary|src/can.c|(f.len <= 16U) ? 17U : 21U);|(f.len < 16U) ? 17U : 21U);
stuff-bit-after-crc-ignored|src/can.c|TRY(dec_skip_stuff(&d)); /* a stuff bit may follow the last CRC bit */|(void)0;
bus-tec-step-wrong|src/can_bus.c|n->tec = (uint16_t)(n->tec + 8U);|n->tec = (uint16_t)(n->tec + 7U);
bus-arbitration-never-lost|src/can_bus.c|if (b == 1U && wire == 0U) {|if (b == 1U && wire == 0U && t > 100U) {
bus-priority-queue-reversed|src/can_bus.c|if (arb_key(before) <= arb_key(f)) {|if (arb_key(before) >= arb_key(f)) {
bus-idle-ignores-queued-frames|src/can_bus.c|n->state != CAN_NODE_BUS_OFF \&\& n->tx_count > 0U) {|n->state != CAN_NODE_BUS_OFF \&\& 0) {
isotp-sequence-number-wrong|src/isotp.c|it->tx_sn = (uint8_t)((it->tx_sn + 1U) & 0x0FU);|it->tx_sn = (uint8_t)((it->tx_sn + 1U) \& 0x07U);
isotp-block-size-ignored|src/isotp.c|if (it->tx_bs != 0U) {|if (it->tx_bs != 0U \&\& 0) {
isotp-stmin-ignored|src/isotp.c|it->tx_next_ms = now_ms + ((it->tx_stmin_ms == 0U) ? 0U : it->tx_stmin_ms + 1U);|it->tx_next_ms = now_ms;
i2c-arbitration-ignored|src/i2c.c|master_finish(m, CL_ERR_ARB_LOST); /* I sent 1, the wire says 0 */|(void)0;
i2c-ack-polarity|src/i2c.c|m->slave_acked = !sda;|m->slave_acked = sda;
i2c-no-repeated-start-wait|src/i2c.c|if (sda \&\& scl \&\& !m->bus_busy) {|if (sda \&\& scl) {
spi-slave-edges-swapped|src/spi.c|const bool leading = (sck != cpol_of(s->mode));|const bool leading = (sck == cpol_of(s->mode));
flash-driver-skips-wel-check|drivers/spi_flash.c|if ((f->rx[1] \& FLASH_SR_WEL) == 0U) {|if (0) {
temp-sign-bug|drivers/temp_sensor.c|if (raw >= 2048) {|if (raw > 2048) {
tmp-extended-shift-wrong|models/temp_model.c|<< 3U|<< 2U
tmp-fault-queue-table-wrong|models/temp_model.c|{1U, 2U, 4U, 6U}|{1U, 2U, 3U, 6U}
tmp-interrupt-not-cleared-by-read|models/temp_model.c|m->int_active = false; /* a read of any register clears the interrupt-mode alert */|(void)0;
tmp-comparator-never-releases|models/temp_model.c|else if (m->comp_active|else if (0 \&\& m->comp_active
tmp-read-only-bits-writable|models/temp_model.h|#define TEMP_CFG_WRITABLE 0x9FD0U|#define TEMP_CFG_WRITABLE 0xFFFFU
flash-fast-read-without-dummy|models/flash_model.c|f->state = FM_FAST_DUMMY; /* one dummy byte before the data */|f->state = FM_READ_DATA;
flash-power-down-ignored|models/flash_model.c|f->powered_down = true;|f->powered_down = false;
flash-block32-erases-64k|models/flash_model.c|? FLASH_BLOCK32 : FLASH_BLOCK64;|? FLASH_BLOCK64 : FLASH_BLOCK64;
i2c-bus-clear-ten-pulses|src/i2c.c|m->bit >= 9U|m->bit >= 10U
busoff-127-groups|src/can_bus.c|#define RECOVERY_GROUPS 128U|#define RECOVERY_GROUPS 127U
busoff-10-bit-groups|src/can_bus.c|#define RECOVERY_GROUP_BITS 11U|#define RECOVERY_GROUP_BITS 10U
busoff-short-run-kept|src/can_bus.c|n->recovery_ns = 0U;\n        n->recovery_count++;|n->recovery_count++;
busoff-split-idle-lost|src/can_bus.c|n->recovery_ns = total % group;|n->recovery_ns = 0U;
busoff-frames-not-counted|src/can_bus.c|    recovery_frame_slot(bus);\n    return true;|    return true;
busoff-recover-on-busy-bus|src/can_bus.c|other->tx_count > 0U) {|other->tx_count > 0U \&\& 0) {
busoff-waiting-frame-skipped|src/can_bus.c|if (frames_waiting \&\& bus->now_ns < t_ns) {|if (frames_waiting \&\& 0) {
rec-not-capped|src/can_bus.c|nd->rec = 127U;|nd->rec--;
i2c-bus-clear-no-stop|src/i2c.c|m->state = I2C_M_STOP_SDA; /* SDA is free: finish with a STOP */|master_finish(m, CL_OK);
'

caught=0
total=0
missed=""
printf '%s\n' "$MUTANTS" | while IFS='|' read -r name file find repl; do
    [ -z "$name" ] && continue
    if [ $# -gt 0 ]; then
        wanted=0
        for n in "$@"; do [ "$n" = "$name" ] && wanted=1; done
        [ $wanted -eq 1 ] || continue
    fi
    rm -rf "$WORK/tree"
    mkdir -p "$WORK/tree"
    (cd "$ROOT" && tar --exclude=./build --exclude=./.git -cf - .) | (cd "$WORK/tree" && tar xf -)
    # \& in the table above is a literal & (the shell would otherwise read it as part of the line)
    find_t=$(printf '%s' "$find" | sed 's/\\&/\&/g')
    repl_t=$(printf '%s' "$repl" | sed 's/\\&/\&/g')
    if ! FIND="$find_t" REPL="$repl_t" python3 - "$WORK/tree/$file" <<'PY'
import os, sys
p = sys.argv[1]
s = open(p).read()
# \n in a table entry stands for a new line
a, b = (os.environ[k].replace("\\n", "\n") for k in ("FIND", "REPL"))
if s.count(a) != 1:
    sys.stderr.write("  mutation text found %d times (want 1): %s\n" % (s.count(a), a))
    sys.exit(1)
open(p, "w").write(s.replace(a, b))
PY
    then
        echo "MUTANT $name: could not be applied"
        continue
    fi
    how=""
    (cd "$WORK/tree" && make test >/dev/null 2>&1) || how="unit tests"
    (cd "$WORK/tree" && make fuzz-replay >/dev/null 2>&1) || how="${how:+$how, }fuzz replay"
    if [ "${name#isotp-}" != "$name" ]; then
        out=$(cd "$WORK/tree" && tools/vcan_demo.sh "$WORK/vcan.log" 2>&1)
        if echo "$out" | grep -q "SOME FAILED"; then how="${how:+$how, }vcan interop"; fi
    fi
    if [ -n "$how" ]; then
        echo "MUTANT $name: caught by $how"
    else
        echo "MUTANT $name: NOT CAUGHT"
    fi
done
