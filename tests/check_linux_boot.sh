#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Headless direct-kernel Linux smoke test over COM1. P cores (default 1), M MiB (default 768).
cd "$(dirname "$0")/.." || exit 1
kern=linux/vmlinuz-virt
if [ ! -f "$kern" ]; then
    echo "SKIP: $kern not present"
    exit 0
fi
init=
for f in linux/shell.cpio linux/initramfs-virt linux/root.cpio; do
    if [ -f "$f" ]; then init=$f; break; fi
done
if [ -z "$init" ]; then
    echo "SKIP: no linux/shell.cpio or linux/initramfs-virt"
    exit 0
fi
if [ ! -x build/superfast ]; then
    echo "FAIL: build/superfast not built" >&2
    exit 1
fi
P=${P:-1}
M=${M:-768}
tmp=$(mktemp -d "${TMPDIR:-/tmp}/sf-linux-boot.XXXXXX") || exit 1
out=$tmp/out
err=$tmp/err
mkfifo "$tmp/in" || exit 1
pid=
clean() {
    exec 3>&- 2>/dev/null
    if [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null; then
        kill "$pid" 2>/dev/null
        i=0
        while kill -0 "$pid" 2>/dev/null && [ "$i" -lt 25 ]; do sleep 0.2; i=$((i+1)); done
        kill -9 "$pid" 2>/dev/null
    fi
    [ -n "$pid" ] && wait "$pid" 2>/dev/null
    rm -rf "$tmp"
}
trap clean EXIT
trap 'exit 129' HUP; trap 'exit 130' INT; trap 'exit 143' TERM # exit runs clean once, and the script stops
exec 3<>"$tmp/in"
HDA_MUTE=1 build/superfast -k "$kern" -r "$init" -a "console=ttyS0" -p "$P" -m "$M" <"$tmp/in" >"$out" 2>"$err" 3>&- &
pid=$!
esc=$(printf '\033') # busybox ends its prompt with ESC[6n (a cursor query)
marker='(^[^[:space:]]*[[:space:]]?[#$][[:space:]]*$)|(login:[[:space:]]*$)|((SHELL|Shell|shell)[_ -]?([Rr]eady)[[:space:]]*$)|(^READY[[:space:]]*$)|(shell>[[:space:]]*$)'
wait_out() { # pattern seconds
    lim=$(( $(date +%s) + $2 ))
    while :; do
        if tr -d '\r' < "$out" 2>/dev/null | LC_ALL=C sed "s/${esc}\[[0-9;?]*[A-Za-z]//g" | grep -aqE -- "$1"; then return 0; fi
        kill -0 "$pid" 2>/dev/null || return 1
        [ "$(date +%s)" -ge "$lim" ] && return 1
        sleep 0.2
    done
}
# the console shell may wait for a key before its first prompt: press Enter once init runs
wait_out 'Run /init|up after' 30 && printf '\n' >&3
if ! wait_out "$marker" 60; then
    echo "shell marker: FAIL (no prompt on COM1 within 60 s)"
    echo "uname -r: FAIL"
    echo "nproc: FAIL"
    echo "free -m: FAIL"
    echo "ls /sys/bus/pci/devices | wc -l: FAIL"
    echo "cpuinfo flags line: FAIL"
    echo "poweroff: FAIL"
    exit 1
fi
if tr -d '\r' < "$out" | grep -aqi 'login:[[:space:]]*$'; then
    printf 'root\n' >&3
    sleep 1
    if tr -d '\r' < "$out" | tail -n 5 | grep -aqi 'password:'; then
        printf '\n' >&3
    fi
    wait_out '([#$][[:space:]]*$)' 15 || true
fi
ok=0
result() { # name status detail
    echo "$1: $2${3:+ ($3)}"
    [ "$2" = PASS ] || ok=1
}
run_cmd() { # id command timeout
    id=$1; cmd=$2; to=${3:-10}
    : > "$tmp/res"
    beg="__SF_${id}_B__"; end="__SF_${id}_E__"
    printf "\necho __SF'_%s_B__'; %s; echo __SF'_%s_E__'\n" "$id" "$cmd" "$id" >&3 2>/dev/null || return 1
    lim=$(( $(date +%s) + to ))
    while :; do
        if tr -d '\r' < "$out" 2>/dev/null | grep -aqF -- "$end"; then break; fi
        kill -0 "$pid" 2>/dev/null || break
        [ "$(date +%s)" -ge "$lim" ] && break
        sleep 0.1
    done
    tr -d '\r' < "$out" 2>/dev/null | awk -v a="$beg" -v b="$end" '
        {
            s = $0
            p = index(s, a)
            if (p) { on = 1; s = substr(s, p + length(a)) }
            if (on) {
                q = index(s, b)
                if (q) {
                    t = substr(s, 1, q - 1)
                    if (t != "") res = res t "\n"
                    printf "%s", res
                    found = 1
                    exit
                }
                if (s != "") res = res s "\n"
            }
        }' > "$tmp/res"
    tr -d '\r' < "$out" 2>/dev/null | grep -aqF -- "$end"
}
v=
run_cmd u 'uname -r' 10
v=$(head -n 1 "$tmp/res" 2>/dev/null)
if printf '%s\n' "$v" | grep -qE '^[0-9]+\.[0-9]+'; then
    result "uname -r" PASS "$v"
else
    result "uname -r" FAIL "${v:-no output}"
fi
run_cmd n 'nproc' 10
v=$(tr -d ' \t\r' < "$tmp/res" 2>/dev/null | grep -E '^[0-9]+$' | head -n 1)
if [ -n "$v" ] && [ "$v" = "$P" ]; then
    result "nproc" PASS "$v cores"
else
    result "nproc" FAIL "got ${v:-none}, expected $P"
fi
run_cmd f 'free -m' 10
v=$(awk '/Mem:/ {print $2; found = 1; exit} END {if (!found) exit 1}' "$tmp/res" 2>/dev/null)
vline=$(awk '/Mem:/ {print; exit}' "$tmp/res" 2>/dev/null)
if printf '%s\n' "$v" | grep -qE '^[0-9]+$' && [ "$v" -gt 0 ] && [ "$v" -le "$M" ]; then
    result "free -m" PASS "$vline"
else
    result "free -m" FAIL "${vline:-no Mem line}"
fi
run_cmd p 'test -d /sys/bus/pci/devices && ls /sys/bus/pci/devices | wc -l' 10
v=$(tr -d ' \t\r' < "$tmp/res" 2>/dev/null | grep -E '^[0-9]+$' | tail -n 1)
# the direct-kernel machine (-k, no firmware) has no PCI devices: a number, even 0, means sysfs answers
if printf '%s\n' "$v" | grep -qE '^[0-9]+$'; then
    result "ls /sys/bus/pci/devices | wc -l" PASS "$v"
else
    result "ls /sys/bus/pci/devices | wc -l" FAIL "${v:-no output}"
fi
run_cmd c "grep '^flags' /proc/cpuinfo | head -n 1" 10
v=$(grep -E '^flags[[:space:]]*:' "$tmp/res" 2>/dev/null | head -n 1)
if [ -n "$v" ]; then
    result "cpuinfo flags line" PASS "$v"
else
    result "cpuinfo flags line" FAIL "no flags line"
fi
printf '\npoweroff -f || busybox poweroff -f\n' >&3 2>/dev/null
lim=$(( $(date +%s) + 20 ))
while kill -0 "$pid" 2>/dev/null && [ "$(date +%s)" -lt "$lim" ]; do sleep 0.2; done
if kill -0 "$pid" 2>/dev/null; then
    result "poweroff" FAIL "still running after 20 s"
else
    wait "$pid"
    rc=$?
    pid=
    if [ "$rc" = 0 ]; then
        result "poweroff" PASS
    else
        result "poweroff" FAIL "exit status $rc"
    fi
fi
exit $ok
