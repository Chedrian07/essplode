#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Fetches Sparkle (MIT licence), the framework that updates the Mac app, into build/sparkle, and checks that it is the expected file.
# sparkle.sh [FILE]: FILE is a copy of the archive that is already on this Mac.
set -eu
f=${1:-}; case $f in ''|/*) ;; *) f=$PWD/$f;; esac
cd "$(dirname "$0")/.."
V=2.11.1 SUM=d1ab0b72bb04127d1bc3c530a65521a69399149c772d18937e4b5a18a73ade98
tmp=$(mktemp -d "${TMPDIR:-/tmp}/sparkle.XXXXXX"); trap 'rm -rf "$tmp"' EXIT
[ -n "$f" ] || { f=$tmp/a.tar.xz; curl -fsSL -o "$f" "https://github.com/sparkle-project/Sparkle/releases/download/$V/Sparkle-$V.tar.xz"; }
echo "$SUM  $f" | shasum -a 256 -c - >/dev/null || { echo "sparkle.sh: $f is not Sparkle $V" >&2; exit 1; }
mkdir "$tmp/x"; tar xf "$f" -C "$tmp/x"
rm -rf build/sparkle; mkdir -p build/sparkle
cp -R "$tmp/x/Sparkle.framework" "$tmp/x/LICENSE" "$tmp/x/bin" build/sparkle/
echo "Sparkle $V is in build/sparkle"
