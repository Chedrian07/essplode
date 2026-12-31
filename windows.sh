#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Windows in a window, without the Essplode app. sh windows.sh [-i] [-a] [-n] [CD image]: -a sound, -n network, -i (first) puts the 3D driver's disc in: run
# setup.cmd on it. SHARE=~/Shared sh windows.sh -a -n shares that Mac folder with Windows as WebDAV drive Z:;
# SHARE may list several folders as Name=/path:/path2. SF_CLIPBOARD=0 / SF_DROP=0 turn clipboard sync / drag and drop off.
# FWD='tcp:8080:80,udp:5353:53' sh windows.sh -a -n forwards 127.0.0.1 host ports to the guest.
# The disk as it was is kept as win/disk-before-driver.img. The disk and the firmware's variables are in
# win/.  P: cores, M: MB of memory. VM=win11 uses win11/ instead (see windows11.sh), with build/ctl-win11 and build/win11.log.
case ${FIRMWARE_FD:-} in ""|/*) ;; *) FIRMWARE_FD=$PWD/$FIRMWARE_FD;; esac
cd "$(dirname "$0")" && make -s build/superfast || exit 1
SHARE=${SHARE-}
HZ=${HZ:-60}
FWD=${FWD-}
SF_CPU_LIMIT=${SF_CPU_LIMIT:-100}
SF_CLIPBOARD=${SF_CLIPBOARD-}
SF_DROP=${SF_DROP-}
export SHARE HZ FWD SF_CPU_LIMIT SF_CLIPBOARD SF_DROP
V=${VM:-win}
mkdir -p "$V" build || exit 1
if [ "$V" = win ]; then ctl=build/ctl log=build/windows.log; else ctl=build/ctl-$V log=build/$V.log; fi
opt= cd=
if [ "$1" = -i ]; then
    shift
    pgrep -qf "^$V/superfast " && { echo "Windows is running; shut it down first"; exit 1; }
    [ -f build/driver.iso ] || { echo "no build/driver.iso, see drv/cd.sh"; exit 1; }
    [ -f $V/disk-before-driver.img ] || { cp -c $V/disk.img $V/tmp.img && cp $V/vars.fd $V/vars-before-driver.fd && mv $V/tmp.img $V/disk-before-driver.img; } || exit 1
    cd=build/driver.iso
fi
while [ "$1" = -a ] || [ "$1" = -n ] || [ "$1" = -g ]; do opt="$opt $1"; shift; done
cd=${cd:-$1}
fw=${FIRMWARE:-/opt/homebrew/share/qemu}
code=${FIRMWARE_FD:-$fw/edk2-x86_64-code.fd}
# Fresh vars: a copy of $fw/edk2-i386-vars.fd when there is one, else a blank 540672-byte store
# (tools/make-vars.sh); superfast also makes that store itself from a missing or empty -v file.
if [ -f tools/make-vars.sh ]; then FIRMWARE=$fw sh tools/make-vars.sh $V/vars.fd || exit 1; else [ -s $V/vars.fd ] || : > $V/vars.fd; fi
[ -f $V/disk.img ] || mkfile -n ${SIZE:-64g} $V/disk.img
[ -p $ctl ] || mkfifo $ctl # commands, see src/control.c: echo 'shot x.ppm' > build/ctl
cp -f build/superfast $V/superfast.tmp && mv $V/superfast.tmp $V/superfast # builds do not touch the one that runs
echo "Windows is starting. What it notices (sound dropouts, stalls) goes to $log"
{ echo; echo "== started $(date)"; } >> $log
exec 2>> $log
w=-w; [ -n "$HEADLESS" ] && w= # HEADLESS=1: no window (tests)
exec $V/superfast $opt $w -s -p "${P:-4}" -m "${M:-8192}" -f "$code" -v $V/vars.fd -d $V/disk.img ${cd:+-c "$cd"} <> $ctl
