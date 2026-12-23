#!/bin/sh
# Get the FreeRTOS kernel from its official repository, pinned to one release.
# It is not copied into this repo. Run once from the repository root.
set -eu
TAG=V11.3.3
COMMIT=89592801dd8b73329a7583719b7e3567b50910e5
DIR=third_party/FreeRTOS-Kernel
[ -d "$DIR" ] || git -c advice.detachedHead=false clone -q --depth 1 --branch "$TAG" \
    https://github.com/FreeRTOS/FreeRTOS-Kernel "$DIR"
got=$(git -C "$DIR" rev-parse HEAD)
[ "$got" = "$COMMIT" ] || { echo "$DIR is at $got, expected $COMMIT ($TAG)" >&2; exit 1; }
echo "FreeRTOS $TAG in $DIR"
