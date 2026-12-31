#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Makes build/driver7.iso: the 3D driver for Windows 7 SP1 64-bit (drv/sfkm7.inf, build7.sh), signed with SHA-1, which Windows 7 can check. KEY=dir holds sf.key (default drv/key), only read.
# Windows 7 SP1's kernel cannot check a certificate signed with SHA-256 and refuses one without extensions, so this makes its own
# test certificate from the same key: SHA-1, an end entity for code signing, fixed serial and dates so every build makes the same bytes.
set -e; cd "$(dirname "$0")"
KEY=${KEY:-key}
# VISTA=1: build/driver6.iso for Windows Vista SP1 and later (drv/sfkm6.inf, cd6/setup6.cmd; VISTA=1 build7.sh and VISTA=1 buildum.sh first)
N=7; [ -n "$VISTA" ] && N=6
export VISTA
rm -rf out/cd$N; mkdir -p out/cd$N ../build
printf '[req]\ndistinguished_name=dn\nprompt=no\n[dn]\nCN=Superfast test driver (Windows 7)\n[ext]\nbasicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=codeSigning\nsubjectKeyIdentifier=hash\n' > out/sf7.cnf
openssl req -new -x509 -sha1 -key "$KEY/sf.key" -config out/sf7.cnf -extensions ext -set_serial 0x5f37 -not_before 20261201000000Z -not_after 20361201000000Z -out out/sf7.pem
osslsigncode sign -certs out/sf7.pem -key "$KEY/sf.key" -h sha1 -in out/sfkm$N.sys -out out/cd$N/sfkm$N.sys >/dev/null
osslsigncode sign -certs out/sf7.pem -key "$KEY/sf.key" -h sha1 -in out/sfum$N.dll -out out/cd$N/sfum$N.dll >/dev/null
osslsigncode sign -certs out/sf7.pem -key "$KEY/sf.key" -h sha1 -in out/sfum${N}32.dll -out out/cd$N/sfum${N}32.dll >/dev/null
if [ $N = 7 ]; then cp cd7/setup7.cmd cd7/aero.ps1 cd7/user7.cmd out/cd7/; else cp cd6/setup6.cmd out/cd6/; fi
cp sfkm$N.inf out/cd$N/
python3 -I mkcat7.py out/cd$N out/cd$N/sfkm$N.inf out/cd$N/sfkm$N.sys out/cd$N/sfum$N.dll out/cd$N/sfum${N}32.dll # the catalog (sfkm$N.cat), so Windows can check the package
osslsigncode sign -certs out/sf7.pem -key "$KEY/sf.key" -h sha1 -in out/cd$N/sfkm$N.cat -out out/cd$N/sfkm$N.signed.cat >/dev/null && mv out/cd$N/sfkm$N.signed.cat out/cd$N/sfkm$N.cat
cp out/sfinst$N.exe out/cd$N/ # cd7/sfinst$N.c
for f in ../tests/win/out/d3d7.exe ../tests/win/out/d3d.exe; do if [ -f "$f" ]; then cp "$f" out/cd$N/; fi; done
openssl x509 -in out/sf7.pem -outform der -out out/cd$N/sf.cer
rm -f ../build/driver$N.iso; hdiutil makehybrid -quiet -iso -joliet -default-volume-name SF$N -o ../build/driver$N.iso out/cd$N
ls -l ../build/driver$N.iso
