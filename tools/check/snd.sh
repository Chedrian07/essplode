# SPDX-License-Identifier: GPL-3.0-only
# sh snd.sh NAME BINARY: loop a sound in Windows, launch Solitaire, count sound trouble
SF=${SF:-$HOME/Library/Caches/superfast-test}; case $SF in /*) ;; *) SF=$PWD/$SF;; esac
D=$(dirname "$0"); case $D in /*) ;; *) D=$PWD/$D;; esac
IMG=${IMG:-$SF/keep/w11s.img}; VARS=${VARS:-$SF/keep/w11s.fd}; N=$1; B=$2; case $B in /*) ;; */*) B=$PWD/$B;; *) ;; esac
case $N in ''|*/*|.*) echo "usage: snd.sh NAME BINARY (NAME without /)"; exit 1;; esac
[ -n "$B" ] || { echo "usage: snd.sh NAME BINARY"; exit 1; }
cd "$SF" || exit 1
ps -axo args= | grep -qE '^(win|win11)/superfast |^/([^ ]| [^-])*\.app/Contents/MacOS/superfast ' && { echo RUNNING; exit 1; }
rm -f build/$N.raw; (W=-a M=8192 IMG=$IMG VARS=$VARS sh "$D/run.sh" $N $B >/dev/null 2>&1 &); sleep 95; C=build/$N.ctl
echo "key +15b 13 -15b" > $C; sleep 3; echo 'type powershell -w hidden -c "(New-Object Media.SoundPlayer C:\Windows\Media\Ring05.wav).PlayLooping(); sleep 120"' > $C; echo "key 1c" > $C; sleep 15
a=$(grep -c "holes\|dropouts" build/$N.txt)
echo "key +15b 13 -15b" > $C; sleep 3; echo 'type explorer shell:AppsFolder\Microsoft.MicrosoftSolitaireCollection_8wekyb3d8bbwe!App' > $C; echo "key 1c" > $C; sleep 30
echo "$N: idle-with-sound trouble lines $a, after Solitaire $(grep -c 'holes\|dropouts' build/$N.txt)"; grep "holes\|dropouts" build/$N.txt | tail -4
echo quit > $C; sleep 5; pkill -9 -f -- "-d win/$N.img"
