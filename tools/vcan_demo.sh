#!/bin/sh
# Runs tools/vcan_demo on a virtual CAN interface without root.
#
# It first looks for an existing vcan0 (made by an admin with
#   sudo modprobe vcan; sudo ip link add dev vcan0 type vcan; sudo ip link set up vcan0).
# If there is none, it tries a private user + network namespace (unshare -rn), where
# an ordinary user may create vcan0 that nobody else can see. If neither works it
# prints SKIP and exits 0: the demo needs a Linux kernel with the vcan module.
#
# Usage: tools/vcan_demo.sh [logfile]
set -u
cd "$(dirname "$0")/.." || exit 1
make -s build/vcan_demo || exit 1
LOG="${1:-build/vcan_demo.log}"

if command -v ip >/dev/null 2>&1 && ip link show vcan0 >/dev/null 2>&1; then
    exec build/vcan_demo vcan0 "$LOG"
fi
if command -v unshare >/dev/null 2>&1 && command -v ip >/dev/null 2>&1; then
    if unshare -rn sh -c 'ip link add dev vcan0 type vcan && ip link set up vcan0' >/dev/null 2>&1; then
        exec unshare -rn sh -c "ip link add dev vcan0 type vcan && ip link set up vcan0 && build/vcan_demo vcan0 '$LOG'"
    fi
fi
echo "SKIP: no vcan0 and cannot create one here (kernel without the vcan module, or no user namespaces)"
exit 0
