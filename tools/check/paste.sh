#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Each probe starts PowerShell in the guest (several seconds), so the limits are loose; the seconds printed are the real measure.
# Clipboard through the guest tools on a disposable Windows test copy: Mac to Windows
# (text, PNG images, file, and apps that fill the pasteboard slowly) and Windows back to a private pasteboard.
# PASTE_NAME=NAME (default pb) names the test copy and its pasteboard, so two can run at once in one SF folder.
# IMG needs the guest tools installed and starting at sign-in; a copy left by "check.sh --cd" has them. Without them every
# step fails after "guest tools: not connected".
SF=${SF:-$HOME/Library/Caches/superfast-test}; case $SF in /*) ;; *) SF=$PWD/$SF;; esac
D=$(dirname "$0"); case $D in /*) ;; *) D=$PWD/$D;; esac
IMG=${IMG:-$SF/keep/w11s.img}; VARS=${VARS:-$SF/keep/w11s.fd}; N=${PASTE_NAME:-pb}; B=
usage() {
  echo "usage: paste.sh BINARY" >&2
  exit 2
}
[ $# = 1 ] || usage
case $1 in -*) usage;; esac
B=$1; case $B in /*) ;; */*) B=$PWD/$B;; *) ;; esac
cd "$SF" || exit 1
ps -axo args= | grep -qE '^(win|win11)/superfast |^/([^ ]| [^-])*\.app/Contents/MacOS/superfast '
case $? in
    0) echo "A Windows machine is running: not starting a test VM" >&2; exit 1;;
    1) ;;
    *) echo "Cannot check running machines" >&2; exit 1;;
esac
PD=$(mktemp -d "${TMPDIR:-/tmp}/sfpaste.XXXXXX") || exit 1
C=build/$N.ctl; vp=
cleanup() {
    trap - EXIT INT TERM HUP
    if [ -n "$vp" ] && kill -0 "$vp" 2>/dev/null && [ -p "$C" ] && [ ! -s "build/${N}.exit" ]; then echo quit > "$C"; sleep 6; fi
    pkill -9 -f -- "-d win/$N.img"
    rm -rf "$PD"
}
trap cleanup EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM
pkill -9 -f -- "-d win/$N.img"; rm -f build/$N.raw build/$N.exit build/$N.ppm build/$N.sol.ppm
REUSE=0 W="-w -n" M=8192 IMG=$IMG VARS=$VARS SF_PASTEBOARD=sfpaste-$N sh "$D/run.sh" "$N" "$B" >/dev/null 2>&1 &
vp=$!
ok=1; r() { echo "$1: $2"; [ "$2" = PASS ] || ok=0; }
cnt() { grep -ao "${1}" "build/${N}.raw" 2>/dev/null | wc -l | tr -d ' '; }
winrun() { # winrun MARKER CMD: Run cmd /c "CMD" in Windows until MARKER appears in COM1 (up to 3 tries)
  m=$1; shift; b=$(cnt "$m")
  for a in 1 2 3; do
    echo "key +15b 13 -15b" > "$C"; sleep 5
    printf '%s\n' "type cmd /c \"$*\"" > "$C"; echo "key 1c" > "$C"
    for i in $(seq 1 15); do sleep 2; [ "$(cnt "$m")" -gt "$b" ] && return 0; done
    echo "key 01" > "$C"; sleep 5
  done
  return 1
}
sleep 95
if [ ! -p "$C" ] || [ -s "build/${N}.exit" ] || ! kill -0 "$vp" 2>/dev/null; then
    echo "Initial test machine failed to start or exited early" >&2
    pkill -9 -f -- "-d win/$N.img"; rm -rf "$PD"
    exit 1
fi
T=${TOOLS_ISO:-$D/../../build/driver.iso}
if [ -f "$T" ]; then
    T=$(cd "$(dirname "$T")" && pwd)/$(basename "$T")
    echo "cd insert $T" > "$C"; sleep 12; echo "key 01" > "$C"; sleep 2
    winrun tooldone 'copy /y d:\sftools.exe %TEMP%\sftools.exe>nul&start %TEMP%\sftools.exe&echo tooldone>COM1'
    echo "cd insert ${CD:-$SF/bench.iso}" > "$C"; sleep 12; echo "key 01" > "$C"; sleep 2; echo "key +15b 32 -15b" > "$C"; sleep 2
fi
i=0
while [ "$i" -lt 30 ] && ! grep -aq 'guest tools: connected' "build/${N}.txt" 2>/dev/null; do
    sleep 1; i=$((i+1))
done
grep -aq 'guest tools: connected' "build/${N}.txt" 2>/dev/null || echo "guest tools: not connected after 30 s" >&2
echo "key +15b 13 -15b" > "$C"; sleep 3
echo "key +1d 1e -1d" > "$C"; sleep 1
echo "type cmd.exe" > "$C"; echo "key 1c" > "$C"; sleep 6
cat > "$PD/pb.js" <<'JS'
ObjC.import('AppKit');
function run(argv) {
    var pb = $.NSPasteboard.pasteboardWithName(argv.shift());
    if (argv[0] === 'declared') { // the older way: the types first, what they stand for later
        pb.declareTypesOwner($.NSArray.arrayWithObject($.NSPasteboardTypeString), $());
        delay(0.7);
        pb.setStringForType($(argv[1]), $.NSPasteboardTypeString);
        return;
    }
    if (argv[0] === 'get') {
        var s = pb.stringForType($.NSPasteboardTypeString);
        return s ? ObjC.unwrap(s) : '';
    }
    if (argv[0] === 'files') { // file URLs on the board, one path per line
        var a = pb.readObjectsForClassesOptions($.NSArray.arrayWithObject($.NSURL), $());
        var out = [];
        if (a) for (var i = 0; i < a.count; i++) out.push(ObjC.unwrap(a.objectAtIndex(i).path));
        return out.join('\n');
    }
    pb.clearContents;
    if (argv[2]) delay(parseFloat(argv[2])); // longer than the emulator waits between two looks
    if (argv[0] === 'text')
        pb.setStringForType($(argv[1]), $.NSPasteboardTypeString);
    else if (argv[0] === 'png')
        pb.setDataForType($.NSData.dataWithContentsOfFile($(argv[1])), $.NSPasteboardTypePNG);
    else if (argv[0] === 'file')
        pb.writeObjects($.NSArray.arrayWithObject($.NSURL.fileURLWithPath($(argv[1]))));
}
JS
printf 'sfpaste mac text\n' > "$PD/drop.txt"
python3 - "$PD/16.png" "$PD/big.png" <<'PY'
import struct, sys, zlib
def png(path, w, h):
    raw = b''.join(b'\0' + bytes([(y * 17) & 255, 80, 200]) * w for y in range(h))
    def ch(t, d):
        return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    d = b'\x89PNG\r\n\x1a\n' + ch(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) + ch(b'IDAT', zlib.compress(raw)) + ch(b'IEND', b'')
    open(path, 'wb').write(d)
png(sys.argv[1], 16, 16)
png(sys.argv[2], 1024, 768)
PY
PCMD='type powershell -sta -c "Add-Type -A System.Windows.Forms;'"'"'MARK'"'"'+([Windows.Forms.Clipboard]::GetDataObject().GetFormats() -join '"'"','"'"')" >COM1'
ICMD='type powershell -sta -c "Add-Type -A System.Windows.Forms;$o=[Windows.Forms.Clipboard]::GetDataObject();$d=$o.GetData('"'"'DeviceIndependentBitmap'"'"');$w=0;$h=0;if($d){$b=New-Object byte[] 12;[void]$d.Read($b,0,12);$w=[BitConverter]::ToInt32($b,4);$h=[Math]::Abs([BitConverter]::ToInt32($b,8))};$g=[Windows.Forms.Clipboard]::GetImage();'"'"'MARK'"'"'+($o.GetFormats() -join '"'"','"'"')+'"'"',dib '"'"'+$w+'"'"'x'"'"'+$h+'"'"',gdi '"'"'+$g.Width+'"'"'x'"'"'+$g.Height" >COM1'
# The size is read from the DIB header itself (GetImage alone returned nothing in a real run); gdi is printed for information.
probe() {
    b=$(cnt MARK); b=${b:-0}
    printf '%s\n' "${1:-$PCMD}" > "$C"; echo "key 1c" > "$C"
    for i in $(seq 1 40); do
        sleep 0.5
        [ "$(cnt MARK)" -gt "$b" ] && break
    done
    if [ "$(cnt MARK)" -gt "$b" ]; then
        fm=$(tr -d '\r' < "build/${N}.raw" 2>/dev/null | grep -a 'MARK' | tail -1 | sed 's/.*MARK//')
    else
        fm=
    fi
}
waitfmt() {
    lim=$1; pat=$2; pc=${3:-$PCMD}; t0=$(date +%s); res=FAIL; fm=; secs=0
    while :; do
        probe "$pc"
        secs=$(( $(date +%s) - t0 ))
        if printf '%s\n' "${fm}" | grep -Eq "(^|,)(${pat})(,|$)"; then
            [ "$secs" -le "$lim" ] && res=PASS
            break
        fi
        [ "$secs" -ge "$lim" ] && break
        sleep 1
    done
    secs=$(( $(date +%s) - t0 ))
}
osascript -l JavaScript "$PD/pb.js" sfpaste-$N text 'sfpaste mac text' >/dev/null 2>&1
waitfmt 30 'UnicodeText'
r "(1) Mac text shows UnicodeText within 30 s (formats: ${fm:-none}, ${secs}s)" "$res"
osascript -l JavaScript "$PD/pb.js" sfpaste-$N png "$PD/16.png" >/dev/null 2>&1
waitfmt 60 'dib 16x16' "$ICMD"
r "(2) 16x16 PNG shows a 16x16 bitmap within 60 s (formats: ${fm:-none}, ${secs}s)" "$res"
osascript -l JavaScript "$PD/pb.js" sfpaste-$N text 'before-big' >/dev/null 2>&1
waitfmt 30 'UnicodeText'
osascript -l JavaScript "$PD/pb.js" sfpaste-$N png "$PD/big.png" >/dev/null 2>&1
waitfmt 120 'dib 1024x768' "$ICMD"
r "(3) 1024x768 PNG shows a 1024x768 bitmap within 120 s (formats: ${fm:-none}, took ${secs} s)" "$res"
osascript -l JavaScript "$PD/pb.js" sfpaste-$N file "$PD/drop.txt" >/dev/null 2>&1
waitfmt 60 'FileDrop'
r "(4) Mac file shows FileDrop within 60 s (formats: ${fm:-none}, ${secs}s)" "$res"
# typed again every 10 s: a clipboard probe still running in the same window swallows keystrokes typed meanwhile
got=; res=FAIL; t0=$(date +%s); secs=0; typed=-10
while [ "$secs" -lt 40 ]; do
    [ $((secs - typed)) -ge 10 ] && { echo 'type echo hi| clip' > "$C"; echo "key 1c" > "$C"; typed=$secs; }
    got=$(osascript -l JavaScript "$PD/pb.js" sfpaste-$N get 2>/dev/null | tr -d '\r\n')
    [ "$got" = hi ] && { res=PASS; break; }
    sleep 1; secs=$(( $(date +%s) - t0 ))
done
r "(5) copy inside Windows reaches the Mac as hi (got: ${got:-none}, ${secs}s)" "$res"
# (6) files copied in Windows reach the Mac board as file URLs with their original names and contents
W6=$(cat <<'PS'
type powershell -sta -c "$d='C:\sfw';rm -r -fo $d -ea 0;md \"$d\Folder A\">$null;sc \"$d\Report 2026.txt\" winfile;sc \"$d\Folder A\inner.txt\" inner;Set-Clipboard -Path \"$d\Report 2026.txt\",\"$d\Folder A\""
PS
)
res=FAIL; t0=$(date +%s); secs=0; typed=-45; fl=
while [ "$secs" -lt 90 ]; do
    [ $((secs - typed)) -ge 45 ] && { printf '%s\n' "$W6" > "$C"; echo "key 1c" > "$C"; typed=$secs; }
    fl=$(osascript -l JavaScript "$PD/pb.js" sfpaste-$N files 2>/dev/null)
    f1=$(printf '%s\n' "$fl" | grep '/Report 2026.txt$' | head -1); f2=$(printf '%s\n' "$fl" | grep '/Folder A$' | head -1)
    if [ -n "$f1" ] && [ -n "$f2" ] && [ "$(tr -d '\r\n' < "$f1" 2>/dev/null)" = winfile ] && [ "$(tr -d '\r\n' < "$f2/inner.txt" 2>/dev/null)" = inner ]; then res=PASS; break; fi
    sleep 2; secs=$(( $(date +%s) - t0 ))
done
r "(6) Windows file and folder reach the Mac with original names and contents (got: $(printf '%s' "$fl" | tr '\n' ' ' | cut -c1-160), ${secs}s)" "$res"
waitfmt 60 'FileDrop'; sleep 3 # everything (6) typed has run, and its files have been sent
# (7) to (9) what an app puts there late still arrives, not the clipboard from before
TCMD='type powershell -sta -c "'"'"'MARK'"'"'+(Get-Clipboard)" >COM1'
osascript -l JavaScript "$PD/pb.js" sfpaste-$N text 'slow text' 0.7 >/dev/null 2>&1
waitfmt 40 'slow text' "$TCMD"
r "(7) text put there 0.7 s after emptying (got: ${fm:-none}, ${secs}s)" "$res"
[ "$res" = PASS ] || { probe; echo "    Windows has: ${fm:-none}; the Mac has: $(osascript -l JavaScript "$PD/pb.js" sfpaste-$N get) $(osascript -l JavaScript "$PD/pb.js" sfpaste-$N files)"; }
osascript -l JavaScript "$PD/pb.js" sfpaste-$N declared 'declared text' >/dev/null 2>&1
waitfmt 40 'declared text' "$TCMD"
r "(8) text put there 0.7 s after its type (got: ${fm:-none}, ${secs}s)" "$res"
osascript -l JavaScript "$PD/pb.js" sfpaste-$N file "$PD/drop.txt" 0.7 >/dev/null 2>&1
waitfmt 60 'FileDrop'
r "(9) a file put there 0.7 s after emptying (formats: ${fm:-none}, ${secs}s)" "$res"
echo quit > "$C"; sleep 6; pkill -9 -f -- "-d win/$N.img"
grep -aE 'clipboard:|guest tools:' "build/${N}.txt" 2>/dev/null
rm -rf "$PD"
[ $ok = 1 ] && echo "ALL PASS" || { echo "SOMETHING FAILED"; exit 1; }
