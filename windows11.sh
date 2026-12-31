#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Without the Essplode app: Windows 11 beside the Windows 10 in win/: sh windows11.sh [-a] [-n] [ISO]. The first run installs it from the ISO (default: the
# newest Windows 11 ISO in ~/Downloads) into win11/, unattended: no TPM/Secure Boot/CPU checks, no Microsoft account, a local
# account named after the Mac user with no password (add one in Windows if wanted), and the 3D driver (build/driver.iso's files).
# That takes about 15 minutes and Windows restarts a few times. Later runs start it, like windows.sh (VM=win11 sh windows.sh ...).
cd "$(dirname "$0")" || exit 1
export VM=${VM:-win11}
[ -f $VM/disk.img ] && exec sh windows.sh "$@"
opt=; while [ "$1" = -a ] || [ "$1" = -n ]; do opt="$opt $1"; shift; done
iso=${1:-$(ls -t ~/Downloads/Win*11*.iso 2>/dev/null | head -1)}
[ -f "$iso" ] || { echo "No Windows 11 ISO in ~/Downloads; give its path: sh windows11.sh path/to/Win11.iso"; exit 1; }
[ -f drv/out/cd/sfkm.inf ] || sh drv/cd.sh || exit 1
user=$(id -un | tr -cd 'A-Za-z0-9._-' | cut -c1-20); user=${user:-user}
tz=$(python3 -c 'import time; print({-8:"Pacific Standard Time",-7:"Mountain Standard Time",-6:"Central Standard Time",-5:"Eastern Standard Time",0:"GMT Standard Time",1:"W. Europe Standard Time"}.get(-time.timezone//3600,"UTC"))' 2>/dev/null)
[ "$(readlink /etc/localtime | sed 's|.*zoneinfo/||')" = America/Phoenix ] && tz="US Mountain Standard Time"
rm -rf build/win11-setup && mkdir -p build/win11-setup || exit 1
cp -R drv/out/cd/* drv/cd/setup.cmd drv/cd/remove.cmd tools/win11/startup.nsh build/win11-setup/ || exit 1
sed -e "s/@USER@/$user/g" -e "s/@TZ@/${tz:-UTC}/" tools/win11/autounattend.xml > build/win11-setup/autounattend.xml
rm -f build/win11-setup.iso; hdiutil makehybrid -quiet -iso -joliet -default-volume-name SETUP -o build/win11-setup.iso build/win11-setup || exit 1
mkdir -p $VM; [ -p build/ctl-$VM ] || mkfifo build/ctl-$VM
echo "Installing Windows 11 from $iso, account \"$user\" with no password. Leave the window alone until the desktop shows."
# The CD asks "press any key"; press space for it for a while (the firmware's shell finds startup.nsh if this misses).
# <> opens read-write, so this never blocks forever on the FIFO if windows.sh fails before starting superfast.
(i=0; exec 3<>build/ctl-$VM; while [ $i -lt 20 ]; do echo "key 39" >&3; sleep 1; i=$((i + 1)); done) &
SIZE=${SIZE:-128g} CD2="$iso" exec sh windows.sh $opt build/win11-setup.iso
