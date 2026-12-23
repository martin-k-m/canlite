#!/bin/sh
# Download a pinned Renode release into third_party/renode. Meant for CI.
set -eu
cd "$(dirname "$0")/.."
VERSION=1.17.1
SHA=ac94177678f0ad8f76f0a95bb1b8ad666b448d9a71545b1a06c80b3a847f8d9c # from GitHub's release page
FILE=renode-$VERSION.linux-portable.tar.gz
mkdir -p third_party/renode
curl -fsSL --retry 3 -o "third_party/$FILE" \
    "https://github.com/renode/renode/releases/download/v$VERSION/$FILE"
echo "$SHA  third_party/$FILE" | sha256sum -c -
tar -xzf "third_party/$FILE" -C third_party/renode --strip-components=1
rm "third_party/$FILE"
echo "Renode $VERSION in third_party/renode"
