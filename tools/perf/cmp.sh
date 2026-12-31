# SPDX-License-Identifier: GPL-3.0-only
# name...: runs the benchmark in each, one after the other. Sx: Superfast with $B; Qx: QEMU
cd "${SF:-$HOME/Library/Caches/superfast-test}" || exit 1; export I=${I:-keep/bench2.img} V=${V:-keep/bench2.fd}
for N in "$@"; do rm -f build/$N.marks
case $N in S*) nohup sh s.sh $N ${B:-keep/s0} >/dev/null 2>&1 & ;; Q*) nohup sh q.sh $N >/dev/null 2>&1 & ;; esac
for i in $(seq 1 ${T:-420}); do grep -q "^end" build/$N.marks 2>/dev/null && break; sleep 1; done
case $N in S*) echo quit > build/$N.ctl;; Q*) echo quit | nc -U -w 1 build/$N.mon >/dev/null;; esac; sleep 2; rm -f win/$N.img win/$N.fd; done
python3 - "$@" <<'P'
import sys,os
d={};o=[]
for n in sys.argv[1:]:
    d[n]={}
    for l in open(f"build/{n}.marks"):
        a=l.split(); d[n][a[0]]=float(a[1]); a[0] in o or o.append(a[0])
print("%-12s"%""+"".join("%9s"%n for n in d))
for k in o: print("%-12s"%k+"".join("%9.2f"%d[n].get(k,-1) for n in d))
P
