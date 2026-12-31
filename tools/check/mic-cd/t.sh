#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Runs inside a Linux guest for tools/check/mic.sh: records 4 s at 48 kHz 16-bit
# stereo with arecord and writes @@ marks to OUT (default /mnt/Mac/out.txt).
out=${1:-/mnt/Mac/out.txt}
wav=/tmp/sfmic.wav
say() { printf '%s\n' "$1" >> "$out"; }

say '@@start'
if ! command -v arecord >/dev/null 2>&1; then
  say '@@mic error arecord not found'
  say '@@end'
  exit 0
fi
if ! command -v python3 >/dev/null 2>&1; then
  say '@@mic error python3 not found'
  say '@@end'
  exit 0
fi

devs=$(arecord -l 2>/dev/null | grep -c '^card ' || true)
devs=${devs:-0}
say "@@mic devices $devs"
if [ "$devs" -lt 1 ]; then
  say '@@mic error no capture devices'
  say '@@end'
  exit 0
fi

rm -f "$wav"
err=$(arecord -q -d 4 -f S16_LE -r 48000 -c 2 -t wav "$wav" 2>&1)
rc=$?
if [ "$rc" -ne 0 ] || [ ! -s "$wav" ]; then
  msg=$(printf '%s' "$err" | tr '\r\n' '  ' | sed 's/  */ /g; s/^ //; s/ $//')
  say "@@mic error arecord exit $rc: ${msg:-no output}"
  rm -f "$wav"
  say '@@end'
  exit 0
fi

res=$(python3 - "$wav" <<'PY'
import struct, sys, wave

path = sys.argv[1]
try:
    with wave.open(path, 'rb') as w:
        ch = w.getnchannels()
        sw = w.getsampwidth()
        rate = w.getframerate()
        nframes = w.getnframes()
        raw = w.readframes(nframes)
except Exception as e:
    print(f"error wave read: {e}")
    sys.exit(0)

if ch != 2 or sw != 2 or rate != 48000:
    print(f"error unexpected format {ch}ch {sw*8}bit {rate}Hz")
    sys.exit(0)

total = len(raw) // 4
want = 2 * rate
if total < want:
    print(f"error short recording {total} frames")
    sys.exit(0)

tail = raw[(total - want) * 4 : total * 4]
samples = struct.unpack(f"<{want * 2}h", tail)

peak_l = 0
peak_r = 0
zrun = 0
holes = 0
crossings = 0
first_cross = -1
last_cross = -1
prev_l = 0
hole_frames = 240  # 5 ms at 48 kHz

for i in range(want):
    l = samples[2 * i]
    r = samples[2 * i + 1]
    al = -l if l < 0 else l
    ar = -r if r < 0 else r
    if al > peak_l:
        peak_l = al
    if ar > peak_r:
        peak_r = ar
    if i > 0 and prev_l <= 0 and l > 0:
        if first_cross < 0:
            first_cross = i
        last_cross = i
        crossings += 1
    prev_l = l
    if l == 0 and r == 0:
        zrun += 1
    else:
        if zrun >= hole_frames:
            holes += 1
        zrun = 0
if zrun >= hole_frames:
    holes += 1

freq = 0.0
if crossings >= 2 and last_cross > first_cross:
    freq = (crossings - 1) * float(rate) / float(last_cross - first_cross)

print(f"peak {peak_l} {peak_r} freq {freq:.1f} holes {holes}")
PY
)
rm -f "$wav"
say "@@mic ${res:-error analysis failed}"
say '@@end'
