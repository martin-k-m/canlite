#!/bin/sh
# Fetch ST's CMSIS header (pinned) into build/ and compare our register definitions with it.
# The header is not copied into this repository.
set -eu
cd "$(dirname "$0")/.."
TAG=v2.6.12
SHA=9187d896fe3c9c34a42c1460ffbb805eb3325d38e3cebde80933ff779a8c2971
DIR=build/cmsis
mkdir -p "$DIR"
if ! echo "$SHA  $DIR/stm32f407xx.h" | sha256sum -c --status 2>/dev/null; then
    curl -fsSL --retry 3 --max-time 60 -o "$DIR/stm32f407xx.h" \
        "https://raw.githubusercontent.com/STMicroelectronics/cmsis_device_f4/$TAG/Include/stm32f407xx.h"
    echo "$SHA  $DIR/stm32f407xx.h" | sha256sum -c -
fi
# The header includes Arm's core header, which defines these words and nothing we compare.
printf '#define __I volatile const\n#define __O volatile\n#define __IO volatile\n' > "$DIR/core_cm4.h"
: > "$DIR/system_stm32f4xx.h"
${CC:-gcc} -std=c11 -Wall -Wextra -Werror -Idrivers -Ifirmware/stm32f4 -isystem "$DIR" \
    firmware/stm32f4/regs_check.c -o build/bxcan_regs_check
build/bxcan_regs_check
