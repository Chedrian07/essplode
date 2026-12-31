#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Builds the Windows XP x64 display driver into drv/out/xp with Homebrew's mingw-w64: sfxp.sys, sfxp.inf and setupxp.exe
set -e
cd "$(dirname "$0")"; out=../out/xp; mkdir -p $out
G=x86_64-w64-mingw32; tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
printf 'LIBRARY videoprt.sys\nEXPORTS\n' > "$tmp/videoprt.def"
for f in $(grep -oE 'VideoPort[A-Za-z]+' sfxp.c | sort -u); do echo "$f"; done >> "$tmp/videoprt.def"
$G-dlltool -d "$tmp/videoprt.def" -l "$tmp/libvideoprt.a"
$G-gcc -O2 -Wall -Wno-parentheses -Wno-misleading-indentation -Wno-unused-parameter -ffreestanding -mno-stack-arg-probe -D_WIN32_WINNT=0x0502 -I"$($G-gcc -print-sysroot)/$G/include/ddk" -I"$(dirname "$(dirname "$($G-gcc -print-file-name=libntoskrnl.a)")")/include/ddk" \
    -shared -nostdlib -Wl,--subsystem,native:5.02 -Wl,--major-os-version,5 -Wl,--minor-os-version,2 -Wl,--image-base,0x10000 -Wl,--file-alignment,0x200 -Wl,--section-alignment,0x1000 \
    -Wl,--exclude-all-symbols -Wl,--entry,DriverEntry -Wl,--no-insert-timestamp -Wl,--disable-dynamicbase -s sfxp.c -L"$tmp" -lvideoprt -o $out/sfxp.sys
$G-gcc -Os -Wall -D_WIN32_WINNT=0x0502 -nostdlib -mwindows -Wl,--subsystem,windows:5.02 -Wl,--entry,start -Wl,--no-insert-timestamp -s setupxp.c -lnewdev -lkernel32 -luser32 -o $out/setupxp.exe
sed 's/$/\r/' sfxp.inf > $out/sfxp.inf
ls -l $out
