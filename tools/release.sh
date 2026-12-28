#!/bin/sh
# release.sh: builds, signs, notarizes and publishes the version in app/Info.plist, with docs/releases/VERSION.txt as its notes
# (a space in the version is a hyphen in file names).
# release.sh --dry-run: everything on this Mac; nothing goes to Apple or to the server.
# It asks before it publishes. Settings are read from ~/.config/cumpute/release.conf (shell syntax, not in the repository):
#   FTP_HOST, FTP_USER   where to upload, over FTP with TLS; the account opens in the folder that SUFeedURL names
#   FTP_KEYCHAIN         the keychain entry with that account's password (security add-generic-password -s NAME -a USER -w)
#   NOTARY_PROFILE       the entry that xcrun notarytool store-credentials made
set -eu
cd "$(dirname "$0")/.."
die() { echo "release.sh: $*" >&2; exit 1; }
case "$#${1:-}" in 0) DRY=;; 1--dry-run) DRY=1;; *) die "usage: release.sh [--dry-run]";; esac
unset UPDATE_TEST # that build has no window and says yes to everything
fetch() { curl -fsS -H 'Cache-Control: no-cache' "$1?$(date +%s)"; } # the query keeps caches out
status() { curl -sS -o /dev/null -w '%{http_code}' "$1?$(date +%s)"; }
plist() { /usr/libexec/PlistBuddy -c "Print :$1" app/Info.plist 2>/dev/null; }
V=$(plist CFBundleShortVersionString); FEED=$(plist SUFeedURL); BASE=${FEED%/*}; KEY=$(plist SUPublicEDKey || :)
F=$(printf %s "$V" | tr " " -) # the version in file names and addresses
NOTES=docs/releases/$F.txt DMG=build/release/Cumpute-$F.dmg CAST=build/release/appcast.xml
[ -s "$NOTES" ] || die "write what is new in $NOTES first"
[ -x build/sparkle/bin/sign_update ] || die "run tools/sparkle.sh first"
[ -n "$KEY" ] || die "app/Info.plist has no SUPublicEDKey (build/sparkle/bin/generate_keys makes the key and shows it)"
[ "$(build/sparkle/bin/generate_keys -p)" = "$KEY" ] || die "the update key in the keychain is not the one in app/Info.plist: installed copies would refuse the update"
SIGN_ID=${SIGN_ID:-$(security find-identity -v -p codesigning | awk '/Developer ID Application/{print $2; exit}')}
[ -n "$SIGN_ID" ] || die "no Developer ID Application certificate"
export SIGN_ID
if [ -z "$DRY" ]; then
    [ -z "$(git status --porcelain)" ] || die "commit the changes first (git status shows them)"
    . "${CUMPUTE_RELEASE_CONF:-$HOME/.config/cumpute/release.conf}"
    : "${FTP_HOST:?}" "${FTP_USER:?}" "${FTP_KEYCHAIN:?}" "${NOTARY_PROFILE:?}"
    # A version that is out stays as it is: people have its file, and its signature.
    code=$(status "$BASE/Cumpute-$F.dmg") || die "cannot reach $BASE"
    [ "$code" = 404 ] || die "$BASE/Cumpute-$F.dmg: answer $code, expected 404. Raise CFBundleShortVersionString in app/Info.plist for a new version."
    code=$(status "$FEED") || die "cannot reach $FEED"
    case $code in
        404) old=0;; # the first release
        200) old=$(fetch "$FEED" | sed -n 's|.*<sparkle:version>\([0-9][0-9]*\)</.*|\1|p'); [ -n "$old" ] || die "cannot read $FEED";;
        *) die "$FEED: answer $code";;
    esac
    [ "$old" -lt "$(git rev-list --count HEAD)" ] || die "the published build $old is not older than this one"
fi
rm -rf build/release; mkdir -p build/release
make dmg
[ -d build/Cumpute.app/Contents/Frameworks/Sparkle.framework ] || die "the app was built without Sparkle"
[ -d build/Cumpute.app/Contents/Resources/seabios ] || die "the app was built without SeaBIOS (tools/seabios/build.sh)"
[ -d build/Cumpute.app/Contents/Resources/setup ] || die "the app was built without the files for new machines (build/driver.iso)"
mv build/Cumpute.dmg "$DMG"
if [ -z "$DRY" ]; then
    xcrun notarytool submit "$DMG" --keychain-profile "$NOTARY_PROFILE" --wait
    xcrun stapler staple "$DMG" # fails when Apple did not accept it
fi
sh tools/appcast.sh "$DMG" "$BASE/Cumpute-$F.dmg" "$NOTES" "$CAST"
echo; echo "Cumpute $V, build $(sed -n 's|.*<sparkle:version>\([0-9]*\)</.*|\1|p' "$CAST"), $(du -h "$DMG" | cut -f1 | tr -d ' ')"; echo; cat "$NOTES"; echo
[ -z "$DRY" ] || { echo "Dry run: $DMG and $CAST are ready, nothing was sent."; exit 0; }
printf 'Publish this to everyone who has Cumpute? Type %s to go on: ' "$V"; read -r a; [ "$a" = "$V" ] || die "not published"
pw=$(security find-generic-password -s "$FTP_KEYCHAIN" -a "$FTP_USER" -w) || die "no password $FTP_KEYCHAIN for $FTP_USER in the keychain"
# The password goes to curl through a pipe, so it is on no command line.
ftp() { printf '%s:%s' "$FTP_USER" "$pw" | sed 's/[\\"]/\\&/g; s/^/user = "/; s/$/"/' | curl -sS -f --ssl-reqd -K - "$@"; }
# Under another name until it is known to be whole, so a broken upload can simply be tried again.
ftp -T "$DMG" "ftp://$FTP_HOST/Cumpute-$F.dmg.part"
[ "$(fetch "$BASE/Cumpute-$F.dmg.part" | shasum -a 256)" = "$(shasum -a 256 < "$DMG")" ] || die "the uploaded file is not the same; nothing is published"
ftp -l -o /dev/null -Q "RNFR Cumpute-$F.dmg.part" -Q "RNTO Cumpute-$F.dmg" "ftp://$FTP_HOST/"
# The feed goes last: it is what installed copies look at. In one step, unless the server refuses to replace a file by renaming.
ftp -T "$CAST" -Q "-RNFR appcast.new" -Q "-RNTO appcast.xml" "ftp://$FTP_HOST/appcast.new" || ftp -T "$CAST" "ftp://$FTP_HOST/appcast.xml"
fetch "$FEED" | cmp -s - "$CAST" || die "Cumpute $V is uploaded, but $FEED does not show it yet: look again in a moment"
echo "Cumpute $V is out: $BASE/Cumpute-$F.dmg"
