# SPDX-License-Identifier: GPL-3.0-only
# NAME PROFSTART SECONDS: start a copy with network, profile from PROFSTART, print busy programs
cd "${SF:-$HOME/Library/Caches/superfast-test}" || exit 1; N=$1; rm -f build/$N.*; (PROF=$2 I=${I:-keep/w11calm.img} V=${V:-keep/w11calm.fd} C=${CD:-idle.iso} nohup sh s.sh $N "${B:-keep/now} -n -a" >/dev/null 2>&1 &)
t0=$(date +%s); while [ $(( $(date +%s)-t0 )) -lt $3 ]; do for a in "$@"; do :; done; sleep 1; e=$(( $(date +%s)-t0 )); [ $((e%5)) = 0 ] && echo "shot build/$N.$e.ppm" > build/$N.ctl; [ "$e" = "${EDGE:-0}" ] && printf 'key +15b 13 -15b\nwait 1\ntype %s\nkey 1c\n' "${CMD:-msedge}" > build/$N.ctl; done
echo quit > build/$N.ctl; sleep 4
grep -a "^prof: PROF core\|^prof: PROF second" build/$N.txt | cut -c1-170 | awk '/second/{n++; if(n%3==1) print; next}{print}'
grep -a "^prof: PROFPC" build/$N.txt | sed 's/^prof: //' | awk '{c=$2;n=$3; for(i=4;i<NF-1;i++)n=n" "$i; s[n]+=c; t+=c} END{for(i in s) if(s[i]*200>t) printf "%6.1f%% %s\n",s[i]*100/t,i}' | sort -rn | head -25
