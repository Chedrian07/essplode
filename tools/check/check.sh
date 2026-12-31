#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# --suspend checks three emulator restores (RESUME_B=binary resumes with another build: old suspend files), --hibernate checks ACPI S4.
# --suspend3d runs only the Solitaire restore and Run dialog check.
# CHECK_NAME=NAME (default ck) names the test copy, so two checklists can run at once in one SF folder.
# GFX=1 also runs the 3D steps (Solitaire drawing, Lil Gator title): needed for changes to the GPU/3D path
# (src/gpu*, src/render.m, nine/sm4 shaders, drv/); skipped otherwise.
# WIN7=1: the image is Windows 7, whose network, sound and Solitaire steps run win7.ps1 (dropped onto the Desktop), with a
# step for Aero; it has no curl, Get-PnpDevice or Store apps. Lil Gator is skipped.
# VISTA=1, with WIN7=1: Windows Vista, whose steps are in vista.cmd; it runs on 2 cores with the network card it has a driver for.
# EXTRA='VAR=VALUE ...' is passed to every VM's environment (via run.sh) and printed at the top and in the summary.
SF=${SF:-$HOME/Library/Caches/superfast-test}; case $SF in /*) ;; *) SF=$PWD/$SF;; esac
D=$(dirname "$0"); case $D in /*) ;; *) D=$PWD/$D;; esac
IMG=${IMG:-$SF/keep/w11s.img}; VARS=${VARS:-$SF/keep/w11s.fd}; N=${CHECK_NAME:-ck}; do_cd=0; mode=; B=
usage() {
  echo "usage: check.sh [--cd] [--suspend | --hibernate] BINARY or check.sh --suspend3d BINARY" >&2
  exit 2
}
for a in "$@"; do
  case $a in
    --cd) do_cd=1;;
    --suspend|--hibernate|--suspend3d) [ -z "$mode" ] || usage; mode=${a#--};;
    -*) usage;;
    *) [ -z "$B" ] || usage; B=$a;;
  esac
done
[ -n "$B" ] || usage
[ "${WIN7:-0}" != 1 ] || [ "$mode" != suspend3d ] || { echo "--suspend3d uses a Store app that Windows 7 does not have" >&2; exit 2; }
[ "$mode" != suspend3d ] || [ "$do_cd" = 0 ] || usage
case $B in /*) ;; */*) B=$PWD/$B;; *) ;; esac
cd "$SF" || exit 1
ps -axo args= | grep -qE '^(win|win11)/superfast |^/([^ ]| [^-])*\.app/Contents/MacOS/superfast '
case $? in
    0) echo "A Windows machine is running: not starting a test VM" >&2; exit 1;;
    1) ;;
    *) echo "Cannot check running machines" >&2; exit 1;;
esac
[ "${WIN7:-0}" = 1 ] && EXTRA="UHCI=1${EXTRA:+ $EXTRA}" # with the USB controllers it has a driver for
[ "${VISTA:-0}" = 1 ] && { EXTRA="NIC=82573${EXTRA:+ $EXTRA}"; export P=2; }
pkill -9 -f -- "-d win/$N.img"; rm -f build/$N.raw build/$N.exit build/$N.ppm build/$N.sol.ppm
xs=; [ -z "$EXTRA" ] || { xs=" EXTRA=$EXTRA"; echo "EXTRA=$EXTRA"; }
tap=build/$N.tap; rm -f "$tap"; [ "${WIN7:-0}" = 1 ] && EXTRA="$EXTRA HDA_TAP=$tap" # what Windows plays, as the Mac gets it
EXTRA="$EXTRA" REUSE=0 W='-a -n' M=8192 IMG=$IMG VARS=$VARS sh "$D/run.sh" "$N" "$B" >/dev/null 2>&1 &
vp=$!
C=build/$N.ctl; ok=1; r() { echo "$1: $2"; [ "$2" = PASS ] || ok=0; }
if [ "$mode" = suspend3d ]; then
chg=0; run=0; msg=""; res=FAIL
alive() { [ ! -s build/$N.exit ] && kill -0 "$vp" 2>/dev/null; }
put() { alive || return 1; echo "$1" > $C; }
shotf() { rm -f "$1"; put "shot $PWD/$1" || return 1; for i in $(seq 1 30); do [ -s "$1" ] && return 0; sleep 1; done; return 1; }
diffpx() { python3 -c '
import sys
def load(p):
 d=open(p,"rb").read(); t=[]; i=0
 while len(t)<4:
  while d[i:i+1].isspace(): i+=1
  j=i
  while not d[j:j+1].isspace(): j+=1
  t.append(d[i:j]); i=j
 return int(t[1]),int(t[2]),d[i+1:]
wa,ha,a=load(sys.argv[1]); wb,hb,b=load(sys.argv[2]); x0,y0,x1,y1=map(int,sys.argv[3:7]); n=0
x1=min(x1,wa,wb); y1=min(y1,ha,hb)
for y in range(y0,y1):
 for x in range(x0,x1):
  oa=(y*wa+x)*3; ob=(y*wb+x)*3
  if abs(a[oa]-b[ob])+abs(a[oa+1]-b[ob+1])+abs(a[oa+2]-b[ob+2])>24: n+=1
print(n)
' "$1" "$2" "$3" "$4" "$5" "$6" 2>/dev/null; }
sleep 95
put "key +15b 13 -15b"; sleep 3; put 'type explorer shell:AppsFolder\Microsoft.MicrosoftSolitaireCollection_8wekyb3d8bbwe!App'; put "key 1c"; sleep 45
shotf build/$N.sol.ppm; v=$(python3 -c "d=open('build/$N.sol.ppm','rb').read().split(b'\n',1); w=int(d[0].split()[1]); d=d[1]; print(sum(d[((600*w)+x)*3+k] for x in range(300,700) for k in range(3))//1200)" 2>/dev/null)
if [ "${v:-255}" -lt 120 ]; then
rm -f build/$N.suspend; put "suspend $PWD/build/$N.suspend"
for i in $(seq 1 60); do alive || break; sleep 2; done
if alive; then rc=timeout; else wait "$vp"; rc=$?; fi
if [ "$rc" = 5 ] && [ -s build/$N.suspend ]; then
rm -f build/$N.exit
EXTRA="$EXTRA" REUSE=1 W='-a -n' M=8192 IMG=$IMG VARS=$VARS sh "$D/run.sh" "$N" "$B" -r "$PWD/build/$N.suspend" >/dev/null 2>&1 &
vp=$!
sleep 10
if alive && shotf build/$N.a.ppm; then
sleep 3; shotf build/$N.b.ppm; chg=$(diffpx build/$N.a.ppm build/$N.b.ppm 200 100 1080 700)
put "key +15b 13 -15b"; sleep 3; shotf build/$N.run.ppm; run=$(diffpx build/$N.b.ppm build/$N.run.ppm 300 200 980 600)
msg="Solitaire changes ${chg:-0} px after restore, Run box ${run:-0} px"
[ "${chg:-0}" -gt 50 ] && [ "${run:-0}" -gt 2000 ] && res=PASS
else msg="restored machine did not draw"; fi
else msg="suspend failed (status $rc or missing file)"; fi
else msg="Solitaire did not draw (dark sample $v)"; fi
alive && { echo quit > $C; sleep 6; }
pkill -9 -f -- "-d win/$N.img"
r "--suspend3d ($msg)" $res
[ $ok = 1 ] && echo "ALL PASS$xs" || { echo "SOMETHING FAILED$xs"; exit 1; }
exit 0
fi
sleep 95
if [ ! -p "$C" ] || [ -s build/$N.exit ] || ! kill -0 "$vp" 2>/dev/null; then
  echo "Initial test machine failed to start or exited early" >&2
  exit 1
fi
echo "shot $PWD/build/$N.ppm" > $C; sleep 2; [ -s build/$N.ppm ] && r boot PASS || r boot FAIL
echo "key +15b 13 -15b" > $C; sleep 3; echo "type cmd /c echo kbok>COM1" > $C; echo "key 1c" > $C
for i in $(seq 1 24); do sleep 1; [ $i -ge 6 ] && grep -aq kbok build/$N.raw && break; done # the first command after a start can take a while
grep -aq kbok build/$N.raw && r keyboard PASS || r keyboard FAIL
cnt() { grep -ao "$1" build/$N.raw 2>/dev/null | wc -l | tr -d ' '; }
winrun() { # winrun MARKER CMD: Run cmd /c "CMD" in Windows until MARKER appears in COM1 (up to 3 tries)
  m=$1; shift; b=$(cnt "$m")
  for a in 1 2 3; do
    echo "key +15b 13 -15b" > $C; sleep 5
    printf '%s\n' "type cmd /c \"$*\"" > $C; echo "key 1c" > $C
    for i in $(seq 1 15); do sleep 2; [ "$(cnt "$m")" -gt "$b" ] && return 0; done
    echo "key 01" > $C; sleep 5
  done
  return 1
}
get_since() {
  for t in 1 2 3; do
    winrun statdone 'echo statgo>COM1&net statistics workstation>COM1&echo statdone>COM1' || return 1
    l=$(tr -d '\r' < build/$N.raw | grep -a 'Statistics since' | tail -1)
    [ -n "$l" ] && { printf '%s\n' "$l"; return 0; }
    sleep 5
  done
  return 1
}
sleep 5; a=0; [ "${WIN7:-0}" = 1 ] && a=3
while [ $a -lt 3 ]; do
  a=$((a+1)); g=$(cnt netgo); d=$(cnt netdone); b=$(cnt netok200)
  echo "key +15b 13 -15b" > $C; sleep 5
  echo "type cmd.exe" > $C; echo "key 1c" > $C; sleep 8
  printf '%s\n' 'type echo netgo>COM1&(for /l %i in (1,1,20) do @curl -s -m 3 -o nul -w netok%{http_code}_ http://www.msftconnecttest.com/connecttest.txt)>COM1&echo netdone>COM1' > $C; echo "key 1c" > $C
  for i in $(seq 1 15); do sleep 2; if [ $(cnt netgo) -gt $g ] || [ $(cnt netok200) -gt $b ]; then break; fi; done
  if [ $(cnt netgo) -le $g ] && [ $(cnt netok200) -le $b ]; then echo "key 01" > $C; sleep 5; continue; fi
  for i in $(seq 1 90); do sleep 2; if [ $(cnt netok200) -ge 20 ] || [ $(cnt netdone) -gt $d ]; then break; fi; done
  break
done
[ "${WIN7:-0}" = 1 ] || { echo "type exit" > $C; echo "key 1c" > $C; sleep 2; }
k=$(cnt netok200); [ "${WIN7:-0}" = 1 ] || { [ "$k" -ge 20 ] && r "network (20 of 20 web fetches)" PASS || r "network ($k of 20 web fetches)" FAIL; }
# The pointer steps run with the guest tools, as on an ordinary machine (exact placement; without them the Mac nudges, which
# lags by design): start sftools.exe from the driver CD (copied to %TEMP%, so the bench CD can go back in), when it exists.
T=${TOOLS_ISO:-$D/../../build/driver.iso}; tools=" (no guest tools: nudging)"
if [ -f "$T" ]; then
  T=$(cd "$(dirname "$T")" && pwd)/$(basename "$T")
  # Windows opens AutoPlay for a new disc, 3 s after the old one is out; it would take the keys typed next: wait, then Esc.
  # Vista opens the disc's folder, where a dropped file would go: Win+M clears the desktop.
  echo "cd insert $T" > $C; sleep 12; echo "key 01" > $C; sleep 2
  winrun tooldone 'copy /y d:\sftools.exe %TEMP%\sftools.exe>nul&start %TEMP%\sftools.exe&echo tooldone>COM1' && tools=" (guest tools)"
  echo "cd insert ${CD:-$SF/bench.iso}" > $C; sleep 12; echo "key 01" > $C; sleep 2; echo "key +15b 32 -15b" > "$C"; sleep 2
  # Copy, paste and drag all hang on sftools: it must connect, start again at sign-in (the installed copy under
  # HKLM Run, else the copy it makes of itself under HKCU Run: Windows 11 once lost the installed one), and take
  # a file dropped from the Mac onto the Desktop.
  for i in $(seq 1 15); do grep -q "guest tools: connected" build/$N.txt && break; sleep 2; done
  grep -q "guest tools: connected" build/$N.txt && r "guest tools connect" PASS || r "guest tools connect" FAIL
  # two short commands: the Run box takes at most 259 characters; winrun's loop owns $a
  st=FAIL
  winrun hklmdone '(reg query HKLM\Software\Microsoft\Windows\CurrentVersion\Run /v SuperfastClipboard>nul 2>&1&&if exist "%ProgramFiles%\Superfast\sftools.exe" (echo autook>COM1))&echo hklmdone>COM1'
  grep -aq autook build/$N.raw || winrun hkcudone '(reg query HKCU\Software\Microsoft\Windows\CurrentVersion\Run /v SuperfastClipboard>nul 2>&1&&if exist "%LOCALAPPDATA%\Superfast\sftools.exe" (echo autook>COM1))&echo hkcudone>COM1'
  grep -aq autook build/$N.raw && st=PASS
  r "guest tools start at sign-in (Run key and its file)" $st
  printf 'dropped from the Mac\n' > build/$N.drop.txt
  echo "drop 32768 32768 $PWD/build/$N.drop.txt" > $C; sleep 10
  d=FAIL; winrun dropdone '(if exist "%USERPROFILE%\Desktop\'$N'.drop.txt" (echo dropok>COM1))&del "%USERPROFILE%\Desktop\'$N'.drop.txt"&echo dropdone>COM1' && grep -aq dropok build/$N.raw && d=PASS
  r "drag from the Mac (a dropped file reaches the Desktop)" $d
fi
# Right after its shape changes, Windows may give the corner of a text pointer's picture for a moment: ask again before it counts.
m=PASS; for p in "500 300" "100 600" "900 50"; do
  echo "point $p" > $C; sleep 2; set -- $p; h=FAIL
  for t in 1 2 3; do
    echo where > $C; sleep 0.5
    python3 -c "import sys; a=sys.argv[1].split(); sys.exit(0 if len(a)==3 and abs(int(a[1])-$1)<=2 and abs(int(a[2])-$2)<=2 else 1)" "$(grep '^control: pointer' build/$N.txt | tail -1 | sed 's/^control: //')" && { h=PASS; break; }
  done
  [ $h = PASS ] || m=FAIL
done; r mouse $m
# pointer following: sweep 120 targets at 60 Hz, `where` after each; Windows reports the previous
# frame's position, so each reply is scored against the target before it. The first point is one
# step back along the sweep, giving that first reply a previous target too. Under a text pointer Windows
# gives the picture's corner, not the tip: a reply is as good as the nearer of the two.
ptg=build/$N.ptr.tg; pgt=build/$N.ptr.gt; pst=build/$N.ptr.st; : > "$ptg"
n0=$(grep -c '^control: pointer' build/$N.txt 2>/dev/null || true); n0=${n0:-0}
printf 'point 188 295\nwhere\n' > "$C"; echo "188 295" >> "$ptg"; sleep 0.016
for row in 1 2; do for i in $(seq 0 59); do x=$((200+i*12)); y=$((300+i*5)); printf 'point %d %d\nwhere\n' "$x" "$y" > "$C"; echo "$x $y" >> "$ptg"; sleep 0.016; done; done
for i in $(seq 1 10); do c=$(grep -c '^control: pointer' build/$N.txt 2>/dev/null || true); [ "${c:-0}" -ge $((n0+121)) ] && break; sleep 0.5; done
sleep 0.2; awk -v skip="$n0" '/^control: pointer/{n++; p=$3" "$4} /^control: route/&&p!=""{if(n>skip)print "pointer",p,$5+0,$6+0; p=""}' build/$N.txt 2>/dev/null | head -n 121 > "$pgt"
paste "$ptg" "$pgt" | awk 'function off(x,y){return (x<0?-x:x)+(y<0?-y:y)} BEGIN{s=0;ok=0;n=0} {if(NR>1&&NF>=5){e=off($4-px,$5-py);t=off($4+$6-px,$5+$7-py);if(t<e)e=t;s+=e;if(e<=4)ok++;n++} px=$1;py=$2} END{printf "%.1f %d %d\n",n?s/n:0,ok,n}' > "$pst"
read -r pe po pn < "$pst"; pe=${pe:-0}; po=${po:-0}; pn=${pn:-0}
pp=FAIL; [ "$pn" -eq 120 ] && [ $((po*100)) -ge $((90*pn)) ] && pp=PASS
r "pointer$tools (mean error $pe px, $po of $pn within 4 px of previous target)" "$pp"
rm -f "$ptg" "$pgt" "$pst"
z=PASS; for s in "1600 900" "1000 700" "1280 800"; do echo "size $s" > $C; sleep 10; rm -f build/$N.ppm; echo "shot $PWD/build/$N.ppm" > $C; sleep 2; [ "$(head -c 20 build/$N.ppm | head -1 | cut -d" " -f2,3)" = "$s" ] || z=FAIL; done; r resize $z
if [ "${WIN7:-0}" = 1 ]; then # a game controller, which Windows installs its driver for when it is plugged in first
  p=FAIL; i=0; while [ $i -lt 45 ]; do echo "pad 1 none" > $C; sleep 2; tail -3 build/$N.txt | grep -aq "pad: controller 1 in use" && { p=PASS; break; }; i=$((i+2)); done
  echo "pad 1 off" > $C; sleep 1; r "game controller (Windows has a driver on it)" $p
  w7=win7.ps1; [ "${VISTA:-0}" = 1 ] && w7=vista.cmd
  echo "drop 32768 32768 $D/$w7" > $C; sleep 10; rm -f build/$N.w7.ppm
  gx=; [ "${GFX:-0}" = 1 ] && gx=" -Gfx"
  if [ "${VISTA:-0}" = 1 ]; then winrun w7go '"%USERPROFILE%\Desktop\vista.cmd"'
  else winrun w7go 'powershell -ExecutionPolicy Bypass -File "%USERPROFILE%\Desktop\win7.ps1"'"$gx"; fi
  for i in $(seq 1 60); do grep -aqE "w7solitaire|w7done" build/$N.raw && break; sleep 2; done
  sleep 5; echo "shot $PWD/build/$N.w7.ppm" > $C; sleep 2
  for i in $(seq 1 15); do grep -aq w7done build/$N.raw && break; sleep 2; done
  sleep 4; rm -f build/$N.w72.ppm; echo "shot $PWD/build/$N.w72.ppm" > $C; sleep 2 # Solitaire is closed: its table must be gone (a stuck desktop keeps it)
  k=$(cnt netok200); [ "$k" -ge 20 ] && r "network (20 of 20 web fetches)" PASS || r "network ($k of 20 web fetches)" FAIL
  snd=$(python3 -c "d=open('$tap','rb').read(); print(len(d)-d.count(0))" 2>/dev/null) # bytes that are not silence
  grep -aq w7sndok build/$N.raw && [ "${snd:-0}" -gt 20000 ] && r "sound (a sound Windows plays reaches the Mac, $snd bytes)" PASS || r "sound (${snd:-0} bytes)" FAIL
  grep -aq w7aero build/$N.raw && r "Aero (Windows composes the desktop)" PASS || r Aero FAIL
else
echo "key +15b 13 -15b" > $C; sleep 3; echo "type cmd /c \"powershell -c Get-PnpDevice -Class AudioEndpoint -Status OK | findstr OK && echo sndok>COM1\"" > $C; echo "key 1c" > $C; for i in $(seq 1 30); do sleep 2; grep -aq sndok build/$N.raw && break; done
grep -aq sndok build/$N.raw && r "sound (Windows sees a working speaker)" PASS || r sound FAIL
fi
if [ $do_cd = 1 ]; then
  rm -rf build/$N.cd build/$N.cd.iso; mkdir -p build/$N.cd; printf 'cd-swap-ok\n' > build/$N.cd/second.txt
  c=FAIL
  if hdiutil makehybrid -iso -joliet -default-volume-name SFCD -o build/$N.cd.iso build/$N.cd >/dev/null 2>&1; then
    echo "cd insert $PWD/build/$N.cd.iso" > $C; sleep 12; echo "key 01" > $C; sleep 2
    for t in 1 2; do
      winrun cddone 'echo cdgo>COM1&vol d:>COM1&type d:\second.txt>COM1&echo cddone>COM1'
      if grep -aq SFCD build/$N.raw && grep -aq cd-swap-ok build/$N.raw; then c=PASS; break; fi
      sleep 5
    done
    echo "cd eject" > $C; sleep 2
  fi
  r "CD swap (SFCD label and second.txt, ejected)" $c
fi
if [ "${VISTA:-0}" = 1 ]; then echo "3D: Solitaire skipped (not on Windows Vista)"
elif [ "${GFX:-0}" = 1 ] && [ "${WIN7:-0}" = 1 ]; then
# its own Solitaire (Direct3D 9): still running with its green table on the screen, and the table gone once it is closed
green() { python3 -c "d=open('$1','rb').read().split(b'\\n',1)[1]; print(sum(d[i+1]>d[i]+25 and d[i+1]>d[i+2]+25 for i in range(0,len(d)-2,3*97))*100//(len(d)//(3*97)))" 2>/dev/null; }
v=$(green build/$N.w7.ppm); w=$(green build/$N.w72.ppm)
grep -aq w7solok build/$N.raw && [ "${v:-0}" -ge 10 ] && [ "${w:-100}" -lt $((v/2)) ] && r "3D: Solitaire draws and closes (green $v% of the screen, then $w%)" PASS || r "3D: Solitaire (green ${v:-?}%, then ${w:-?}%)" FAIL
elif [ "${GFX:-0}" = 1 ]; then
echo "key +15b 13 -15b" > $C; sleep 3; echo 'type explorer shell:AppsFolder\Microsoft.MicrosoftSolitaireCollection_8wekyb3d8bbwe!App' > $C; echo "key 1c" > $C; sleep 45
echo "shot $PWD/build/$N.sol.ppm" > $C; sleep 2; v=$(python3 -c "d=open('build/$N.sol.ppm','rb').read().split(b'\\n',1)[1]; w=1280; print(sum(d[((600*w)+x)*3+k] for x in range(300,700) for k in range(3))//1200)"); [ "${v:-255}" -lt 120 ] && r "3D: Solitaire draws (dark, $v)" PASS || r "3D: Solitaire" FAIL
else echo "3D: Solitaire skipped (GFX=1 runs it)"; fi
if [ "$mode" = hibernate ]; then
  since=$(get_since)
  echo sleep > $C
  i=0; while [ ! -s build/$N.exit ] && [ $i -lt 150 ]; do sleep 2; i=$((i+1)); done
  if [ -s build/$N.exit ]; then wait $vp; rc=$?; else pkill -9 -f -- "-d win/$N.img"; kill $vp 2>/dev/null; wait $vp 2>/dev/null; rc=timeout; fi
  s=PASS; why=
  [ "$rc" = 4 ] || { s=FAIL; why="sleep exit status $rc"; }
  if [ "$s" = PASS ]; then
    EXTRA="$EXTRA" REUSE=1 W='-a -n' M=8192 IMG=$IMG VARS=$VARS sh "$D/run.sh" "$N" "$B" >/dev/null 2>&1 &
    vp=$!
    sleep 45
    after=$(get_since)
    if [ -z "$since" ] || [ "$after" != "$since" ]; then s=FAIL; why="Statistics since '${since:-none}' -> '${after:-none}'"; fi
    echo quit > $C; sleep 6; pkill -9 -f -- "-d win/$N.img"
  fi
  [ "$s" = PASS ] && why="exit 4, same Statistics since"
  r "hibernate/resume ($why)" $s
elif [ "$mode" = suspend ]; then
  s=PASS; why=
  since=$(get_since)
  [ -n "$since" ] || { s=FAIL; why="no Statistics since before suspend"; }
  ticks() { grep -ao 'sftick[0-9][0-9]*' "$1" 2>/dev/null | wc -l | tr -d ' '; }
  lasttick() { grep -ao 'sftick[0-9][0-9]*' "$1" 2>/dev/null | sed 's/sftick//' | sort -n | tail -1; }
  if [ "$s" = PASS ]; then
    echo "key +15b 13 -15b" > $C; sleep 5
    echo "type cmd.exe" > $C; echo "key 1c" > $C; sleep 8
    echo "type echo off" > $C; echo "key 1c" > $C; sleep 1
    printf '%s\n' 'type for /l %i in (1,1,10000) do ((echo sftick%i&time /t)>COM1&ping -n 2 127.0.0.1>nul)' > $C
    echo "key 1c" > $C
    i=0; while [ "$(ticks build/$N.raw)" -lt 3 ] && [ $i -lt 60 ]; do sleep 1; i=$((i+1)); done
    [ "$(ticks build/$N.raw)" -ge 3 ] || { s=FAIL; why="COM1 loop did not start"; }
  fi
  for k in 1 2 3; do
    [ "$s" = PASS ] || break
    before=$(lasttick build/$N.raw)
    f=build/$N.sus.$k; rm -f "$f"
    echo "suspend $f" > $C
    i=0; while [ ! -s build/$N.exit ] && [ $i -lt 150 ]; do sleep 2; i=$((i+1)); done
    if [ -s build/$N.exit ]; then wait $vp; rc=$?; else pkill -9 -f -- "-d win/$N.img"; kill $vp 2>/dev/null; wait $vp 2>/dev/null; rc=timeout; fi
    [ "$rc" = 5 ] || { s=FAIL; why="suspend $k exit status $rc"; break; }
    [ -f "$f" ] && [ -s "$f" ] || { s=FAIL; why="suspend $k file $f missing or empty"; break; }
    rm -f build/$N.raw build/$N.exit
    EXTRA="$EXTRA" REUSE=1 W='-a -n' M=8192 IMG=$IMG VARS=$VARS sh "$D/run.sh" "$N" "${RESUME_B:-$B}" -r "$f" >/dev/null 2>&1 &
    vp=$!
    i=0; while [ ! -s build/$N.exit ] && [ "$(ticks build/$N.raw)" -lt 2 ] && [ $i -lt 120 ]; do sleep 1; i=$((i+1)); done
    if [ -s build/$N.exit ] || [ "$(ticks build/$N.raw)" -lt 2 ]; then s=FAIL; why="resume $k: COM1 loop did not continue"; break; fi
    first=$(grep -ao 'sftick[0-9][0-9]*' build/$N.raw | sed 's/sftick//' | head -n 1)
    post=$(lasttick build/$N.raw)
    case $before:$first:$post in *[!0-9:]*|:*|*:|*::*) s=FAIL; why="resume $k: bad counter '$before' '$first' '$post'"; break;; esac
    [ "$first" -gt "$before" ] && [ "$post" -gt "$first" ] || { s=FAIL; why="resume $k: counter restarted $before -> $first..$post"; break; }
    rm -f "$f" # the loop has continued and the disk has moved on
    after=$(get_since)
    [ -n "$since" ] && [ "$after" = "$since" ] || { s=FAIL; why="resume $k: Statistics since '${since:-none}' -> '${after:-none}'"; break; }
  done
  [ "$s" = PASS ] && why="3x exit 5, FILE saved, loop continued, same Statistics since"
  r "suspend/resume ($why)" $s
  if [ "$s" = PASS ]; then echo quit > $C; sleep 6; fi
  pkill -9 -f -- "-d win/$N.img"
else
  echo quit > $C; sleep 6; pkill -9 -f -- "-d win/$N.img"
fi
if [ "${GFX:-0}" = 1 ] && [ "${WIN7:-0}" != 1 ] && [ ! -f "${GAME_IMG:-$SF/keep/g12.img}" ]; then echo "3D: Lil Gator skipped (no image ${GAME_IMG:-$SF/keep/g12.img})"
elif [ "${GFX:-0}" = 1 ] && [ "${WIN7:-0}" != 1 ]; then
g=$(EXTRA="$EXTRA" IMG=${GAME_IMG:-$SF/keep/g12.img} VARS=${GAME_VARS:-$SF/keep/g12.fd} sh "$D/gload.sh" ${N}g "$B" | grep "title after"); [ -n "$g" ] && r "3D ($g)" PASS || r 3D FAIL
else echo "3D: Lil Gator skipped (GFX=1 runs it, except on Windows 7)"; fi
[ $ok = 1 ] && echo "ALL PASS$xs" || { echo "SOMETHING FAILED$xs"; exit 1; }
