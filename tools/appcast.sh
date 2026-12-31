#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# appcast.sh DMG URL NOTES OUT [KEYFILE]: writes OUT, the signed feed that tells installed copies of Essplode about the version in DMG.
# NOTES is a plain text file. The key is the one in the keychain (build/sparkle/bin/generate_keys), or KEYFILE's.
set -eu
[ $# -ge 4 ] || { sed -n 2,3p "$0" >&2; exit 2; }
bin=$(cd "$(dirname "$0")/.." && pwd)/build/sparkle/bin
KEYFILE=${5:-}
sign() { if [ -n "$KEYFILE" ]; then "$bin/sign_update" --ed-key-file "$KEYFILE" "$@"; else "$bin/sign_update" "$@"; fi; }
m=$(mktemp -d "${TMPDIR:-/tmp}/appcast.XXXXXX")
trap 'hdiutil detach -quiet "$m" 2>/dev/null || :; rmdir "$m" 2>/dev/null || :' EXIT; trap 'exit 130' INT; trap 'exit 143' TERM HUP
hdiutil attach -quiet -readonly -nobrowse -noautoopen -mountpoint "$m" "$1"
get() { /usr/libexec/PlistBuddy -c "Print :$1" "$m/Essplode.app/Contents/Info.plist"; }
V=$(get CFBundleShortVersionString) B=$(get CFBundleVersion) MIN=$(get LSMinimumSystemVersion) ID=$(get CFBundleIdentifier)
sig=$(sign -p "$1")
V=$V B=$B MIN=$MIN ID=$ID SIG=$sig python3 - "$1" "$2" "$3" "$4" <<'PY'
import os, sys
from email.utils import formatdate
from xml.sax.saxutils import escape, quoteattr
dmg, url, notes, out = sys.argv[1:]
e = os.environ
with open(notes, encoding="utf-8") as f: text = f.read().strip()
if not text: sys.exit("appcast.sh: no release notes")
with open(out, "w", encoding="utf-8") as f:
    f.write(f'''<?xml version="1.0" encoding="utf-8"?>
<rss version="2.0" xmlns:sparkle="http://www.andymatuschak.org/xml-namespaces/sparkle">
    <channel>
        <title>Essplode</title>
        <item>
            <title>Essplode {escape(e["V"])}</title>
            <pubDate>{formatdate(usegmt=True)}</pubDate>
            <sparkle:version>{escape(e["B"])}</sparkle:version>
            <sparkle:shortVersionString>{escape(e["V"])}</sparkle:shortVersionString>
            <sparkle:minimumSystemVersion>{escape(e["MIN"])}</sparkle:minimumSystemVersion>
            <sparkle:hardwareRequirements>arm64</sparkle:hardwareRequirements>
            <sparkle:bundleIdentifier>{escape(e["ID"])}</sparkle:bundleIdentifier>
            <description sparkle:format="plain-text">{escape(text)}</description>
            <enclosure url={quoteattr(url)} length="{os.path.getsize(dmg)}" type="application/octet-stream" sparkle:edSignature={quoteattr(e["SIG"])}/>
        </item>
    </channel>
</rss>
''')
PY
sign "$4" >/dev/null
