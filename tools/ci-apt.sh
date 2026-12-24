#!/bin/sh
# Install packages on a CI runner: tools/ci-apt.sh PACKAGE...
#
# The Ubuntu mirror is sometimes very slow. A plain apt-get install then runs for an hour or
# more. Here every download has a time limit and three tries. apt keeps the part it has and
# goes on from there. Recommended packages are left out: for the Arm compiler they include
# the C++ library (487 MB), and there is no C++ here.
set -eu

# Only downloads are stopped by the limit, never an installation half way.
limited() {
    seconds=$1
    shift
    for try in 1 2 3; do
        sudo timeout -k 10 "$seconds" apt-get -o Acquire::http::Timeout=30 "$@" && return 0
        echo "apt-get $1: try $try of 3 failed or took more than $seconds s" >&2
    done
    return 1
}

limited 90 update
limited 240 install -y --no-install-recommends --download-only "$@"
sudo apt-get install -y --no-install-recommends --no-download "$@"
