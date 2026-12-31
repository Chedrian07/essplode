#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Builds "Essplode Chip Test.app": the emulator's tests for a Mac whose chip nobody has tried yet (M1 to M3 have no FEAT_AFP).
#   sh tools/chiptest/build.sh OUTDIR        SIGN_ID=... signs it with that identity instead of ad hoc
# It is built from the last commit, for macOS 15 and later, in a copy of its own.
set -e
[ -n "$1" ] || { echo "usage: $0 OUTDIR" >&2; exit 1; }
cd "$(dirname "$0")/../.."
mkdir -p "$1"
out=$(cd "$1" && pwd)
src=$(mktemp -d "${TMPDIR:-/tmp}/chiptest.XXXXXX")
trap 'rm -rf "$src"' EXIT
rev=$(git rev-parse --short HEAD)
git archive HEAD | tar -x -C "$src"
cd "$src"
make -j8 MACOSX_DEPLOYMENT_TARGET=15.0 build/superfast build/check_jit build/sys.x86 build/smp.x86 build/bench.x86 > make.log 2>&1 || { tail -20 make.log >&2; exit 1; }
app="$out/Essplode Chip Test.app"
rm -rf "$app"
mkdir -p "$app/Contents/MacOS" "$app/Contents/Resources/tests"
cp build/superfast build/check_jit build/sys.x86 build/smp.x86 build/bench.x86 "$app/Contents/Resources/tests/"
swiftc -O -parse-as-library -target arm64-apple-macos15.0 tools/chiptest/main.swift -o "$app/Contents/MacOS/ChipTest"
cat > "$app/Contents/Info.plist" <<P
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleIdentifier</key><string>limited.cum.cumpute.chiptest</string>
<key>CFBundleName</key><string>Essplode Chip Test</string>
<key>CFBundleExecutable</key><string>ChipTest</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>CFBundleShortVersionString</key><string>$rev</string>
<key>CFBundleVersion</key><string>1</string>
<key>LSMinimumSystemVersion</key><string>15.0</string>
<key>NSHighResolutionCapable</key><true/>
</dict></plist>
P
xattr -cr "$app"
stamp=; [ -n "$SIGN_ID" ] && stamp=--timestamp
for f in superfast check_jit; do
    codesign -f -s "${SIGN_ID:--}" -o runtime $stamp --entitlements src/hv.entitlements "$app/Contents/Resources/tests/$f"
done
for f in sys smp bench; do # the guest programs are Mach-O files too, and Apple's notary wants every one signed
    codesign -f -s "${SIGN_ID:--}" -o runtime $stamp "$app/Contents/Resources/tests/$f.x86"
done
codesign -f -s "${SIGN_ID:--}" -o runtime $stamp "$app"
codesign --verify --deep --strict "$app"
ditto -c -k --keepParent "$app" "$out/Essplode-Chip-Test.zip"
echo "$app"
