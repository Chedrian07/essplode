# SPDX-License-Identifier: GPL-3.0-only
# NAME: plays the tone in a hidden copy, analyses the recording
cd "${SF:-$HOME/Library/Caches/superfast-test}" || exit 1; N=$1; rm -f build/$N.marks build/$N.pcm; export HDA_LOG=1 HDA_DUMP=build/$N.pcm I=${I:-keep/bench2.img} V=${V:-keep/bench2.fd} C=${C:-snd.iso}
(nohup sh s.sh $N "${SB:-keep/s10} -a" >/dev/null 2>&1 &); for i in $(seq 1 150); do grep -q "^end" build/$N.marks 2>/dev/null && break; sleep 1; done; cat build/$N.marks; sleep 2; echo quit > build/$N.ctl; sleep 1
python3 - build/$N.pcm <<'P'
import struct,sys
b=open(sys.argv[1],'rb').read(); n=len(b)//4; L=struct.unpack('<%dh'%(2*n),b[:4*n])[0::2]
nz=[i for i,x in enumerate(L) if x]; print(n/48000,'s recorded; nonzero',len(nz)/48000)
if nz:
    a,z=nz[0],nz[-1]; s=L[a:z+1]; print('sound from',a/48000,'to',z/48000,'peak',max(s)); print('frequency about',sum(1 for i in range(1,len(s)) if s[i-1]<0<=s[i])/(len(s)/48000))
    run=g=0
    for x in s: run=run+1 if x==0 else 0; g=max(g,run)
    print('longest silent gap',g/48,'ms; jumps',sum(1 for i in range(1,len(s)) if abs(s[i]-s[i-1])>max(s)*0.2))
P
