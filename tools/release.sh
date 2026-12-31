#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# release.sh: builds, signs, notarizes and publishes the version in app/Info.plist, with docs/releases/VERSION.txt as its notes
# (a space in the version is a hyphen in file names).
# release.sh --dry-run: everything on this Mac; nothing goes to Apple or to the server.
# It asks before it publishes. Settings are read from ~/.config/cumpute/release.conf (shell syntax, not in the repository):
#   FTP_HOST, FTP_USER   where to upload, over FTP with TLS
#   FTP_DIR              the folder that SUFeedURL names, from where that account opens (leave it out when it opens there)
#   FTP_KEYCHAIN         the keychain entry with that account's password (security add-generic-password -s NAME -a USER -w)
#   NOTARY_PROFILE       the entry that xcrun notarytool store-credentials made
#   OLD_FEED, OLD_FTP_HOST, OLD_FTP_USER, OLD_FTP_KEYCHAIN   where versions from before the app's move look for updates, and the
#                        account that opens in that folder: the same feed is put there too, and it names the download at SUFeedURL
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
NOTES=docs/releases/$F.txt DMG=build/release/Essplode-$F.dmg CAST=build/release/appcast.xml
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
    : "${FTP_HOST:?}" "${FTP_USER:?}" "${FTP_KEYCHAIN:?}" "${NOTARY_PROFILE:?}" "${OLD_FEED:?}" "${OLD_FTP_HOST:?}" "${OLD_FTP_USER:?}" "${OLD_FTP_KEYCHAIN:?}"
    # A version that is out stays as it is: people have its file, and its signature.
    code=$(status "$BASE/Essplode-$F.dmg") || die "cannot reach $BASE"
    [ "$code" = 404 ] || die "$BASE/Essplode-$F.dmg: answer $code, expected 404. Raise CFBundleShortVersionString in app/Info.plist for a new version."
    for u in "$FEED" "$OLD_FEED"; do
        code=$(status "$u") || die "cannot reach $u"
        case $u$code in
            "$FEED"404) old=0;; # the first release there
            *200) old=$(fetch "$u" | sed -n 's|.*<sparkle:version>\([0-9][0-9]*\)</.*|\1|p'); [ -n "$old" ] || die "cannot read $u";;
            *) die "$u: answer $code";;
        esac
        [ "$old" -lt "$(git rev-list --count HEAD)" ] || die "the published build $old at $u is not older than this one"
    done
fi
rm -rf build/release; mkdir -p build/release
make dmg
[ -d build/Essplode.app/Contents/Frameworks/Sparkle.framework ] || die "the app was built without Sparkle"
[ -d build/Essplode.app/Contents/Resources/seabios ] || die "the app was built without SeaBIOS (tools/seabios/build.sh)"
[ -d build/Essplode.app/Contents/Resources/setup ] || die "the app was built without the files for new machines (build/driver.iso)"
mv build/Essplode.dmg "$DMG"
if [ -z "$DRY" ]; then
    xcrun notarytool submit "$DMG" --keychain-profile "$NOTARY_PROFILE" --wait
    xcrun stapler staple "$DMG" # fails when Apple did not accept it
fi
sh tools/appcast.sh "$DMG" "$BASE/Essplode-$F.dmg" "$NOTES" "$CAST"
echo; echo "Essplode $V, build $(sed -n 's|.*<sparkle:version>\([0-9]*\)</.*|\1|p' "$CAST"), $(du -h "$DMG" | cut -f1 | tr -d ' ')"; echo; cat "$NOTES"; echo
[ -z "$DRY" ] || { echo "Dry run: $DMG and $CAST are ready, nothing was sent."; exit 0; }
printf 'Publish this to everyone who has Essplode? Type %s to go on: ' "$V"; read -r a; [ "$a" = "$V" ] || die "not published"
password() { security find-generic-password -s "$1" -a "$2" -w || die "no password $1 for $2 in the keychain"; }
pw=$(password "$FTP_KEYCHAIN" "$FTP_USER"); oldpw=$(password "$OLD_FTP_KEYCHAIN" "$OLD_FTP_USER")
# The password goes to curl through a pipe, so it is on no command line.
login() { u=$1 p=$2; shift 2; printf '%s:%s' "$u" "$p" | sed 's/[\\"]/\\&/g; s/^/user = "/; s/$/"/' | curl -sS -f --ssl-reqd -K - "$@"; }
ftp() { login "$FTP_USER" "$pw" --ftp-method nocwd "$@"; } # names are sent as written, so renaming works from outside the folder
dir=${FTP_DIR:-}; dir=${dir%/}; dir=${dir:+$dir/}
oldftp() { login "$OLD_FTP_USER" "$oldpw" "$@"; }
# Under another name until it is known to be whole, so a broken upload can simply be tried again.
ftp -T "$DMG" "ftp://$FTP_HOST/${dir}Essplode-$F.dmg.part"
[ "$(fetch "$BASE/Essplode-$F.dmg.part" | shasum -a 256)" = "$(shasum -a 256 < "$DMG")" ] || die "the uploaded file is not the same; nothing is published"
ftp -l -o /dev/null -Q "RNFR ${dir}Essplode-$F.dmg.part" -Q "RNTO ${dir}Essplode-$F.dmg" "ftp://$FTP_HOST/"
# The feed goes last: it is what installed copies look at. In one step, unless the server refuses to replace a file by renaming.
feed() { "$1" -T "$CAST" -Q "-RNFR $3appcast.new" -Q "-RNTO $3appcast.xml" "ftp://$2/$3appcast.new" || "$1" -T "$CAST" "ftp://$2/$3appcast.xml"; }
shows() { fetch "$1" | cmp -s - "$CAST" || die "Essplode $V is uploaded, but $1 does not show it yet: look again in a moment"; }
feed ftp "$FTP_HOST" "$dir"; shows "$FEED"
feed oldftp "$OLD_FTP_HOST" ""; shows "$OLD_FEED" # last, when the download it names is known to be there
echo "Essplode $V is out: $BASE/Essplode-$F.dmg"
