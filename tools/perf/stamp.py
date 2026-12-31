# SPDX-License-Identifier: GPL-3.0-only
import sys,time,os,re
t0=last=time.time(); buf=b''; out=open(sys.argv[1],'w')
while True:
    b=os.read(0,4096)
    if not b: break
    buf+=b
    while b'\n' in buf:
        l,buf=buf.split(b'\n',1); s=l.decode('latin1').strip('\r')
        if '@@' in s:
            t=time.time(); n=s[s.index('@@')+2:].strip(); out.write(f"{n} {t-last:.2f} {t-t0:.2f}\n"); out.flush(); last=t
