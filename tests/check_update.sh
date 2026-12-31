#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Lets an old copy of the app update itself from a feed on this Mac, with a throwaway key, a bundle name of its own and no window:
# the update waits for a running machine, then installs and opens again; a changed download, a changed feed and a feed signed with
# another key are refused. A copy that is still called Cumpute.app takes the new name after its update. SIGN_ID=identity signs both
# copies the way a release is signed. Needs make app with Sparkle (tools/sparkle.sh). Nothing leaves this Mac; only SIGN_ID uses the
# keychain.
set -eu
root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
src=$root/build/Essplode.app
[ -d "$src/Contents/Frameworks/Sparkle.framework" ] || { echo "check_update: skipped, no app with Sparkle (tools/sparkle.sh, then make app)"; exit 0; }
tmp=$(mktemp -d "${TMPDIR:-/tmp}/check_update.XXXXXX"); tmp=$(cd "$tmp" && pwd -P)
id=com.cumpute.updatetest server= machine=
tidy() {
    trap - EXIT
    [ -z "$server" ] || kill "$server" 2>/dev/null || :
    [ -z "$machine" ] || kill "$machine" 2>/dev/null || :
    pkill -f "^$tmp/" 2>/dev/null || :
    defaults delete $id >/dev/null 2>&1 || :
    rm -rf "$tmp" "$HOME/Library/Caches/$id" "$HOME/Library/HTTPStorages/$id"
}
trap tidy EXIT; trap 'exit 130' INT; trap 'exit 143' TERM HUP
die() { echo "check_update: $*" >&2; sed 's/^/  log: /' "$tmp/log" >&2 2>/dev/null; exit 1; }
cd "$root"
mkdir -p "$tmp/www" "$tmp/v1" "$tmp/v2" "$tmp/run" "$tmp/support/Machines/Fake" "$tmp/support/Run" "$tmp/repo"
cat > "$tmp/key.swift" <<'S'
import CryptoKit
import Foundation
let k = Curve25519.Signing.PrivateKey()
try k.rawRepresentation.base64EncodedString().write(toFile: CommandLine.arguments[1], atomically: true, encoding: .utf8)
print(k.publicKey.rawRepresentation.base64EncodedString())
S
swiftc -module-cache-path build/ModuleCache "$tmp/key.swift" -o "$tmp/key"
pub=$("$tmp/key" "$tmp/good.key"); "$tmp/key" "$tmp/other.key" >/dev/null
python3 -c 'import http.server, functools, sys
s = http.server.ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(http.server.SimpleHTTPRequestHandler, directory=sys.argv[1]))
print(s.server_port, flush=True); s.serve_forever()' "$tmp/www" > "$tmp/port" 2>/dev/null & server=$!
i=0; until [ -s "$tmp/port" ]; do i=$((i+1)); [ $i -lt 50 ] || die "no local server"; sleep 0.1; done
base=http://localhost:$(cat "$tmp/port")
swiftc -D UPDATE_TEST -F build/sparkle -framework Sparkle -Xlinker -rpath -Xlinker @executable_path/../Frameworks -module-cache-path build/ModuleCache \
    -disable-sandbox -swift-version 5 -target arm64-apple-macos14.0 app/*.swift -framework AppKit -framework SwiftUI \
    -framework UniformTypeIdentifiers -framework ServiceManagement -framework IOKit -o "$tmp/Essplode"
for v in 1 2; do
    a=$tmp/v$v/Essplode.app; cp -Rc "$src" "$a"; cp "$tmp/Essplode" "$a/Contents/MacOS/Essplode"
    p() { /usr/libexec/PlistBuddy -c "$1" "$a/Contents/Info.plist"; }
    p "Set :CFBundleIdentifier $id"; p "Set :CFBundleVersion $v"; p "Set :CFBundleShortVersionString $v.0 Public Beta"
    p "Set :SUFeedURL $base/appcast.xml"; p "Delete :SUPublicEDKey" 2>/dev/null || :; p "Add :SUPublicEDKey string $pub"
    p "Add :NSAppTransportSecurity:NSAllowsLocalNetworking bool true"; p "Add :LSUIElement bool true"
    # The app is opened again by macOS, without this shell's environment.
    for e in "UPDATE_TEST_LOG $tmp/log" "CUM_PUTE_SUPPORT $tmp/support" "CUM_PUTE_REPO $tmp/repo"; do p "Add :LSEnvironment:${e%% *} string ${e#* }"; done
    # Every part again: Sparkle's helpers only talk to an app that the same identity signed.
    f=$a/Contents/Frameworks/Sparkle.framework
    for part in "$f/Versions/B/Autoupdate" "$f/Versions/B/Updater.app" "$f" "$a"; do
        codesign --force --sign "${SIGN_ID:--}" ${SIGN_ID:+--options runtime} "$part" 2>/dev/null
    done
done
hdiutil create -quiet -volname Essplode -fs HFS+ -srcfolder "$tmp/v2" -format UDZO "$tmp/www/good.dmg"
echo "What is new & <better>" > "$tmp/notes"
feed() { sh tools/appcast.sh "$tmp/www/good.dmg" "$base/$1.dmg" "$tmp/notes" "$tmp/www/appcast.xml" "$tmp/$2.key"; }
defaults write $id AppleLanguages -array en # refused() reads the message
app=$tmp/run/Essplode.app
start() {
    pkill -f "^$tmp/run/" 2>/dev/null || :; rm -rf "$app" "$HOME/Library/Caches/$id"; cp -Rc "$tmp/v1/Essplode.app" "$app"; : > "$tmp/log"
    env UPDATE_TEST_LOG="$tmp/log" CUM_PUTE_SUPPORT="$tmp/support" CUM_PUTE_REPO="$tmp/repo" "$app/Contents/MacOS/Essplode" >/dev/null 2>&1 &
}
until_log() { i=0; until grep -q "$1" "$tmp/log"; do i=$((i+1)); [ $i -lt "${2:-60}" ] || die "no '$1'"; sleep 0.25; done; }
version() { /usr/libexec/PlistBuddy -c "Print :CFBundleVersion" "$app/Contents/Info.plist"; }
refused() { start; until_log '^refused'; ! grep -qE '^ready|^started 2' "$tmp/log" && [ "$(version)" = 1 ] || die "$1 was installed"
    grep -q '^refused.*improperly signed' "$tmp/log" || die "$1 failed for another reason"; echo "ok   $1 is refused: $(sed -n 's/^refused: //p' "$tmp/log" | head -1)"; }

cp "$tmp/www/good.dmg" "$tmp/www/bad.dmg"
printf X | dd of="$tmp/www/bad.dmg" bs=1 seek=100000 conv=notrunc 2>/dev/null
feed bad good; refused "a changed download"
feed good good; sed -i '' 's/better/worse/' "$tmp/www/appcast.xml"; refused "a changed feed"
feed good other; refused "a feed signed with another key"

# A running machine is a live process that the machine's pid file names.
echo '{"name": "Fake"}' > "$tmp/support/Machines/Fake/machine.json"
pidfile=$(printf %s "$tmp/support/Machines/Fake" | python3 -c 'import sys
h = 0xcbf29ce484222325
for b in sys.stdin.buffer.read(): h = (h ^ b) * 0x100000001b3 & (1 << 64) - 1
print("%x" % h)')
power_on() { sleep 120 & machine=$!; printf '%s\n%s\n' $machine "$tmp/support/Machines/Fake" > "$tmp/support/Run/$pidfile.pid"; }
power_off() { kill $machine; wait $machine 2>/dev/null || :; machine=; }
power_on
feed good good; start; until_log '^waiting for 1 machine'; sleep 3
[ "$(version)" = 1 ] && kill -0 $machine && ! grep -q '^started 2' "$tmp/log" || die "the update did not wait for the machine"
grep -q '^found 2.0 Public Beta: What is new & <better>$' "$tmp/log" || die "wrong release notes"
echo "ok   the update waits for a running machine"
power_off
until_log '^started 2.0' 120
[ "$(version)" = 2 ] && codesign --verify --deep --strict "$app" || die "the new version is not in place"
until_log '^no update'
echo "ok   then it installs, opens again and finds nothing newer"

# From before the app was renamed. The first copy keeps its name only because a machine runs.
new=$app; app=$tmp/run/Cumpute.app
pkill -f "^$tmp/run/" 2>/dev/null || :; rm -rf "$new"
power_on; start; until_log '^waiting for 1 machine'
[ -d "$app" ] && [ ! -e "$new" ] && ! grep -q '^renamed' "$tmp/log" || die "the app was renamed under a running machine"
power_off
until_log '^renamed' 120; until_log '^started 2.0'
[ ! -e "$app" ] || die "the old name is still there"
app=$new; [ "$(version)" = 2 ] && codesign --verify --deep --strict "$app" || die "the new version is not in place under the new name"
i=0; until pgrep -f "^$app/Contents/MacOS/Essplode" >/dev/null; do i=$((i+1)); [ $i -lt 40 ] || die "the renamed app does not run"; sleep 0.25; done
until_log '^no update'
[ "$(grep -c '^renamed' "$tmp/log")" = 1 ] || die "renamed more than once"
echo "ok   a copy called Cumpute.app updates, becomes Essplode.app and opens again"

# With another copy under the new name, both stay.
pkill -f "^$tmp/run/" 2>/dev/null || :; mkdir "$tmp/run/x"; mv "$app" "$tmp/run/x/kept"; mkdir "$app"; echo mine > "$app/file"
app=$tmp/run/Cumpute.app; cp -Rc "$tmp/v2/Essplode.app" "$app"; : > "$tmp/log"
/usr/bin/open "$app"; until_log '^started 2.0'
[ "$(cat "$new/file")" = mine ] && [ -d "$app" ] && ! grep -q '^renamed' "$tmp/log" || die "another copy was touched"
echo "ok   an Essplode.app that is there already is left alone"
