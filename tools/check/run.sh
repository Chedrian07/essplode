# SPDX-License-Identifier: GPL-3.0-only
# NAME BINARY: the desktop copy in Superfast with the bench CD; marks in build/NAME.marks
# Paths: SF (test folder), IMG, VARS, CD, FIRMWARE (directory), FIRMWARE_FD (code file override). $B is unquoted so BINARY may carry flags.
# SF_BACKGROUND=1: the window does not take the keyboard, or what is typed on the Mac meanwhile ends up in the guest.
# $EXTRA is unquoted likewise: VAR=VALUE words added to the binary's environment, before the fixed assignments below.
SF=${SF:-$HOME/Library/Caches/superfast-test}; case $SF in /*) ;; *) SF=$PWD/$SF;; esac
t=$(dirname "$0"); case $t in /*) ;; *) t=$PWD/$t;; esac
N=$1; shift; case $1 in /*) B=$1;; */*) B=$PWD/$1;; *) B=$1;; esac; shift
IMG=${IMG:-$SF/keep/audit.img}; VARS=${VARS:-$SF/keep/audit.fd}; CD=${CD:-$SF/bench.iso}; fw=${FIRMWARE:-/opt/homebrew/share/qemu}
code=${FIRMWARE_FD:-$fw/edk2-x86_64-code.fd}
# The branded firmware (make build/edk2-x86_64-code-cumpute.fd) unless FIRMWARE or FIRMWARE_FD names another
[ -z "$FIRMWARE_FD$FIRMWARE" ] && [ -f "$t/../../build/edk2-x86_64-code-cumpute.fd" ] && code=$t/../../build/edk2-x86_64-code-cumpute.fd
s=${STAMP:-$SF/stamp.py}; [ -f "$s" ] || s=$t/../perf/stamp.py
case $code in /*) ;; *) code=$PWD/$code;; esac
cd "$SF" || exit 1
case $N in ''|*/*|.*) echo "usage: run.sh NAME BINARY (NAME without /)"; exit 1;; esac
[ -n "$B" ] || { echo "usage: run.sh NAME BINARY"; exit 1; }
case $IMG in */win/$N.img|win/$N.img) echo "IMG is the copy itself"; exit 1;; esac
ps -axo args= | grep -qE '^(win|win11)/superfast |^/([^ ]| [^-])*\.app/Contents/MacOS/superfast '
case $? in
    0) echo "A Windows machine is running: not starting a test VM" >&2; exit 1;;
    1) ;;
    *) echo "Cannot check running machines" >&2; exit 1;;
esac
rm -f build/$N.exit
if [ "$REUSE" = 1 ]; then
    [ -f win/$N.img ] && [ -f win/$N.fd ] || { echo "REUSE: no copy win/$N.img and win/$N.fd"; exit 1; }
    mkdir -p build; rm -f build/$N.ctl; mkfifo build/$N.ctl || exit 1
else
    mkdir -p win build; rm -f win/$N.img win/$N.fd build/$N.ctl
    cp "$VARS" win/$N.fd && cp -c "$IMG" win/$N.img && mkfifo build/$N.ctl || exit 1
fi
( env SF_BACKGROUND=1 $EXTRA HDA_MUTE=1 Q35_LOG=1 SF_LOG=1 $B "$@" $W -s -p ${P:-4} -m ${M:-4096} -f "$code" -v win/$N.fd -d win/$N.img -c "$CD" <> build/$N.ctl 2>build/$N.txt; echo $? > build/$N.exit ) | tee build/$N.raw | python3 "$s" build/$N.marks
rc=$(cat "build/$N.exit") || exit 1
exit "${rc:-1}"
