#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# avxapps.sh "SYSTEM ..." BINARY: programs that use AVX2 by themselves (browsers with video, OpenSSL, compression, the C library),
# in two test copies of each system side by side, one with SF_AVX=0 and one with SF_AVX=2, and compares answers and times.
# Systems: win10 win11 ubuntu fedora, from $SF/keep like all.sh. Needs ffmpeg, and clang and wasm-ld with a WebAssembly target.
# Everything stays in $SF/build/avxapps/SYSTEM-off and -on. Holds all.sh's lock.
SF=${SF:-$HOME/Library/Caches/superfast-test}; D=$(cd "$(dirname "$0")" && pwd); export SF
[ $# = 2 ] || { echo "usage: avxapps.sh \"win10 win11 ubuntu fedora\" BINARY" >&2; exit 2; }
case $2 in /*) B=$2;; *) B=$PWD/$2;; esac
A=$SF/build/avxapps; MD=$A/media; L=$SF/build/all/lock; mkdir -p "$MD" "$SF/build/all"
until mkdir "$L" 2>/dev/null; do
  [ -n "$QUEUE" ] && [ -d "$L" ] || { echo "$L exists: another test is running (QUEUE=1 waits for it)" >&2; exit 3; }
  sleep .3
done
pids=; trap 'for p in $pids; do kill $p 2>/dev/null; done; pkill -9 -f -- "-d win/avxapps-[a-z0-9]*\.img( |\$)"; rm -f "$SF"/win/avxapps-*; rmdir "$L"' EXIT; trap 'exit 130' INT TERM
rm -f "$A/superfast"; cp "$B" "$A/superfast" || exit 1; B=$A/superfast # a build in the meantime changes nothing here
src="testsrc2=s=1280x720:r=30:d=9,noise=alls=12:allf=t:all_seed=5"
clip() { f=$1; shift; [ -s "$MD/$f" ] || { ffmpeg -v error -y "$@" "$MD/t.$f" 2>/dev/null && mv "$MD/t.$f" "$MD/$f"; } || { echo "cannot make $f" >&2; exit 1; }; }
clip vp9.webm -f lavfi -i "$src" -pix_fmt yuv420p -c:v libvpx-vp9 -deadline realtime -cpu-used 7 -b:v 3M
clip vp9-10.webm -f lavfi -i "$src" -pix_fmt yuv420p10le -c:v libvpx-vp9 -profile:v 2 -deadline realtime -cpu-used 7 -b:v 3M
clip av1.webm -f lavfi -i "$src" -pix_fmt yuv420p -c:v libsvtav1 -preset 11 -b:v 3M
clip av1-10.webm -f lavfi -i "$src" -pix_fmt yuv420p10le -c:v libsvtav1 -preset 11 -b:v 3M
clip h264.mp4 -f lavfi -i "$src" -pix_fmt yuv420p -c:v libx264 -preset veryfast -b:v 3M -movflags +faststart
clip sound.opus -f lavfi -i "sine=440:d=4:r=48000,aecho=.8:.8:40:.5" -ac 2 -c:a libopus
CL=$(ls /opt/homebrew/opt/llvm/bin/clang 2>/dev/null || echo clang)
$CL --target=wasm32 -O3 -msimd128 -nostdlib -ffreestanding -fno-builtin -Wl,--no-entry -o "$MD/kernel.wasm" "$D/avxapps/kernel.c" || exit 1
cp "$D/avxapps/"* "$MD/"
one() { # SYSTEM off|on
  s=$1 n=avxapps-$1$2 O=$A/$1-$2 C=$SF/build/avxapps-$1$2.ctl T=$SF/build/avxapps-$1$2.txt; x=SF_AVX=0; [ $2 = on ] && x=SF_AVX=2
  rm -rf "$O"; mkdir -p "$O"; rm -f "$C" "$T" "$SF/build/$n.raw" "$SF/build/$n.exit"
  case $s in win10) k=w10d6;; win11) k=w11s;; *) k=$s;; esac; export IMG=$SF/keep/$k.img VARS=$SF/keep/$k.fd M=8192
  put() { [ -p "$C" ] && [ ! -s "$SF/build/$n.exit" ] && printf '%s\n' "$1" 1<> "$C"; sleep "$2"; }
  case $s in
    win*) hdiutil makehybrid -quiet -iso -joliet -default-volume-name AVXAPPS -o "$O/cd.iso" "$MD" || return 1
      EXTRA="$x${HIST:+ JIT_HIST=1}" CD=$O/cd.iso W='-a -n' sh "$D/run.sh" $n "$B" > /dev/null 2>&1 &;;
    *) cp "$MD/"* "$O/"; EXTRA="VGPU=1 XHCI=1 SHARE=$O $x${HIST:+ JIT_HIST=1}" W='-w -a -n' sh "$D/run.sh" $n "$B" > /dev/null 2>&1 &;;
  esac
  vm=$!; i=0; while [ $i -lt 150 ] && ! grep -aq "guest tools: connected" "$T" 2>/dev/null; do sleep 1; i=$((i+1)); done
  case $s in win*) sleep 25;; *) sleep 10;; esac
  res() { case $s in win*) tr -d '\r' < "$SF/build/$n.raw" | sed -n 's/^.*@@//p';; *) cat "$O/result.txt";; esac 2>/dev/null; }
  for try in 1 2 3; do
    case $s in
      win*) put "key 01" 1; put "key +15b 13 -15b" 4; put 'type d:\b.cmd' .5;;
      ubuntu) put "key +1d +38 14 -38 -1d" 6; put "type python3 /mnt/Mac/linux.py /mnt/Mac" 1;;
      fedora) [ $try = 1 ] || put "key 15b" 3; put "type terminal" 4; put "key 1c" 7; put "type python3 /mnt/Mac/linux.py /mnt/Mac" 1;;
    esac
    put "key 1c" 1; i=0; while [ $i -lt 40 ] && ! res | grep -q '^go'; do sleep 1; i=$((i+1)); done; res | grep -q '^go' && break
  done
  i=0; while [ $i -lt ${LIMIT:-1200} ] && ! res | grep -q '^all-done' && kill -0 $vm 2>/dev/null; do sleep 1; i=$((i+1)); [ $((i % 30)) = 0 ] && put "shot $O/shot.ppm" 0; done
  put "shot $O/shot.ppm" 2; res > "$O/lines.txt"; put quit 8
  pkill -9 -f -- "-d win/$n\.img( |\$)"; wait $vm; cp "$T" "$O/log.txt"; rm -f "$SF/win/$n.img" "$SF/win/$n.fd" "$O/cd.iso"
}
bad=0
for s in $1; do
  one $s off & a=$!; one $s on & b=$!; pids="$a $b"; wait $a $b; pids=
  echo "== $s"; python3 "$D/avxapps/compare.py" "$A/$s-off" "$A/$s-on" || bad=1
done
exit $bad
