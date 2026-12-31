#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# web.sh [ROUNDS]: the numbers for the website, from build/superfast, as a table in build/web-bench.md. Each round (default 3) starts a fresh
# copy of the Windows 11 test machine twice: apps.sh times startup and opening programs, work.sh times fixed work. The processor
# test runs beside them on its own, natively, under Rosetta 2 and in Superfast. Every figure is the median of the rounds, with
# the lowest and highest. Other work on the Mac spoils the numbers, so it does not start while the Mac is busy; FORCE=1 runs
# anyway (to try the script) and says so in the table. P is the number of cores (default 6, what Essplode gives a new machine).
D=$(cd "$(dirname "$0")" && pwd); R=$D/../..
n=${1:-3}
case $n in ''|*[!0-9]*|0) echo "ROUNDS is a number from 1" >&2; exit 2;; esac
export P=${P:-6}; cd "$R" || exit 1
make -s build/superfast build/bench.arm build/bench.ros build/bench.x86 || exit 1; B=$PWD/build/superfast
O=build/web-bench; mkdir -p $O; rm -f $O/*.txt
# Busy: more than a core and a half in use by anything else, over ten seconds.
busy() { top -l 2 -s 10 -n 0 | awk -v c="$(sysctl -n hw.ncpu)" '/^CPU usage/ {u = $3 + $5} END {printf "%.1f", u * c / 100}'; }
note=; most=0
quiet() {
    b=$(busy); most=$(awk "BEGIN {print ($b > $most) ? $b : $most}")
    awk "BEGIN {exit !($b < 1.5)}" && return 0
    [ "$FORCE" = 1 ] && { note="**Not for publishing:** the Mac was busy with other work."; return 0; }
    return 1
}
wait_quiet() { for i in $(seq 1 "${WAIT:-30}"); do quiet && return 0; echo "the Mac is busy ($b cores), waiting" >&2; sleep 50; done; echo "the Mac stayed busy: no numbers" >&2; exit 1; }
wait_quiet
python3 bench/run.py "$n" 'native,Rosetta 2,superfast' > $O/cpu.txt || exit 1
for r in $(seq 1 "$n"); do
    for k in apps work; do
        wait_quiet
        sh "$D/$k.sh" "web-$k" "$B" > "$O/$k$r.txt" || { echo "$k, round $r failed" >&2; exit 1; }
        cat "$O/$k$r.txt"
    done
done
MOST=$most NOTE=$note ROUNDS=$n VER=$(git describe --always --dirty --exclude '*') python3 - <<'PY'
import glob, os, re, statistics as st, subprocess
sh = lambda *a: subprocess.run(a, capture_output=True, text=True).stdout.strip()
d = {}
def add(k, ms): d.setdefault(k, []).append(ms / 1000)
apps = {'edge': 'Edge', 'firefox': 'Firefox', 'notepad': 'Notepad', 'mspaint': 'Paint', 'explorer': 'File Explorer', 'taskmgr': 'Task Manager'}
work = {'launch': 'Start 150 small programs', 'pshell': 'Start PowerShell twice', 'files': 'Write and delete 1,500 files', 'window': 'Open three windows', 'switch': '60,000 thread handovers'}
for f in sorted(glob.glob('build/web-bench/apps*.txt')):
    for l in open(f):
        a = l.split()
        if a[:1] == ['desktop']: add('Windows 11 from power on to the desktop', int(a[1]) * 1000)
        elif a and a[0] in apps and len(a) == 5:
            for name, v in (('first time', a[1]), ('again', a[3])):
                if v.isdigit(): add(f'Open {apps[a[0]]}, {name}', int(v))
                elif v != 'missing': print(f'{f}: {apps[a[0]]} {name} gave no time')
for f in sorted(glob.glob('build/web-bench/work*.txt')):
    for l in open(f):
        a = l.split()
        if a and a[0] in work: add(work[a[0]], int(a[1]))
o = ['# Essplode benchmarks', '']
if os.environ['NOTE']: o += [os.environ['NOTE'], '']
o += [f"{sh('sysctl', '-n', 'machdep.cpu.brand_string')}, macOS {sh('sw_vers', '-productVersion')}, Essplode {os.environ['VER']}, {sh('date', '+%Y-%m-%d')}. "
      f"Windows 11 (x86-64), {os.environ['P']} cores, 8 GB. Median of {os.environ['ROUNDS']} rounds. Other work on the Mac: at most {os.environ['MOST']} cores.", '',
      '| | median | lowest | highest |', '| --- | ---: | ---: | ---: |']
for k, v in d.items():
    o.append(f'| {k} | {st.median(v):.2f} s | {min(v):.2f} | {max(v):.2f} |')
    if len(v) != int(os.environ['ROUNDS']): print(f'{k}: {len(v)} times, not {os.environ["ROUNDS"]}')
for l in open('build/web-bench/cpu.txt'):
    if l.startswith('geometric mean'):
        n, r, s = map(float, l.split()[2:5])
        o += ['', f'Processor test (best of the rounds, geometric mean, lower is better): the same C code as a native ARM program {n:.0f} ms, '
              f'as an x86-64 program under Rosetta 2 {r:.0f} ms, in Essplode {s:.0f} ms ({s / n:.2f} times native).']
open('build/web-bench.md', 'w').write('\n'.join(o) + '\n'); print('\n'.join(o))
PY
