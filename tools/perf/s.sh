# SPDX-License-Identifier: GPL-3.0-only
# name binary: the desktop copy in Superfast with the bench CD; marks in build/NAME.marks
cd "${SF:-$HOME/Library/Caches/superfast-test}" || exit 1; N=$1; rm -f win/$N.img win/$N.fd build/$N.ctl; cp ${V:-keep/audit.fd} win/$N.fd; cp -c ${I:-keep/audit.img} win/$N.img; mkfifo build/$N.ctl
HDA_MUTE=1 Q35_LOG=1 SF_LOG=1 $2 -s -p ${P:-4} -m 4096 -f /opt/homebrew/share/qemu/edk2-x86_64-code.fd -v win/$N.fd -d win/$N.img -c ${C:-bench.iso} <> build/$N.ctl 2>build/$N.txt | tee build/$N.raw | python3 stamp.py build/$N.marks
