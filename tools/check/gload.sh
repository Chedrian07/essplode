# SPDX-License-Identifier: GPL-3.0-only
# sh gload.sh NAME BINARY: boots the Lil Gator test copy, starts the game, prints seconds until the title screen is drawn
SF=${SF:-$HOME/Library/Caches/superfast-test}; case $SF in /*) ;; *) SF=$PWD/$SF;; esac
D=$(dirname "$0"); case $D in /*) ;; *) D=$PWD/$D;; esac
IMG=${IMG:-$SF/keep/g12.img}; VARS=${VARS:-$SF/keep/g12.fd}; CD=${CD:-$SF/game.iso}; N=$1; B=$2; case $B in /*) ;; */*) B=$PWD/$B;; *) ;; esac
case $N in ''|*/*|.*) echo "usage: gload.sh NAME BINARY (NAME without /)"; exit 1;; esac
[ -n "$B" ] || { echo "usage: gload.sh NAME BINARY"; exit 1; }
ps -axo args= | grep -qE '^(win|win11)/superfast |^/([^ ]| [^-])*\.app/Contents/MacOS/superfast ' && { echo RUNNING; exit 1; }
cd "$SF" || exit 1
rm -f build/$N.raw
(EXTRA="$EXTRA" M=8192 IMG=$IMG VARS=$VARS CD=$CD sh "$D/run.sh" $N $B >/dev/null 2>&1 &)
sleep 50
printf 'key +15b 13 -15b\nwait 2\ntype "c:\\games\\Lil Gator Game\\Lil Gator Game.exe"\nkey 1c\n' > build/$N.ctl
bright() { python3 -c '
import sys
try:
 d=open(sys.argv[1],"rb").read(); p=0; t=[]
 while len(t)<4:
  while p<len(d) and d[p:p+1].isspace(): p+=1
  s=p
  while p<len(d) and not d[p:p+1].isspace(): p+=1
  if s==p: raise ValueError
  t.append(d[s:p])
 r=d[p+1:]; print(sum(r)//len(r))
except Exception:
 pass
' "$1" 2>/dev/null; }
sleep 3; t0=$(python3 -c 'import time;print(time.time())')
seen=0
for i in $(seq 1 120); do
  sleep 1; rm -f build/$N.b.ppm; echo "shot build/$N.b.ppm" > build/$N.ctl
  for k in 1 2 3 4 5 6 7 8 9 10; do [ -s build/$N.b.ppm ] && break; sleep 0.2; done
  v=; [ -n "$BRIGHT" ] && [ -f "$BRIGHT" ] && v=$(python3 "$BRIGHT" build/$N.b.ppm 2>/dev/null); [ -n "$v" ] || v=$(bright build/$N.b.ppm); [ -n "$TRACE" ] && printf "%s " "$v"
  [ -n "$v" ] && [ "$v" -gt 120 ] && [ $seen = 1 ] && { python3 -c "import time;print('$N title after %.1f s' % (time.time()-$t0))"; break; }
  [ -n "$v" ] && [ "$v" -lt 40 ] && seen=1
done
echo quit > build/$N.ctl; sleep 8; pkill -9 -f -- "-d win/$N.img"
