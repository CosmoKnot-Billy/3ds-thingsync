#!/bin/bash
# Downloads the wolfSSL release this app is built and tested with into
# third_party/ (it isn't stored in this repository: it's 170 MB).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
VER=5.9.4-stable
DEST="$ROOT/third_party/wolfssl-$VER"
if [ -d "$DEST" ]; then echo "already there: $DEST"; exit 0; fi
mkdir -p "$ROOT/third_party"
curl -fL "https://github.com/wolfSSL/wolfssl/archive/refs/tags/v$VER.tar.gz" -o "$ROOT/third_party/wolfssl.tar.gz"
tar -xzf "$ROOT/third_party/wolfssl.tar.gz" -C "$ROOT/third_party"
rm "$ROOT/third_party/wolfssl.tar.gz"
echo "wolfSSL $VER is in $DEST"
