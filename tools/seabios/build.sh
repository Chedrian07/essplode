#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Builds SeaBIOS and its VGA BIOS with Homebrew's mingw-w64 and LLVM (llvm, lld): sh tools/seabios/build.sh SEABIOS-SOURCE OUT-DIR
# The source is copied, not changed. The results are LGPL programs of their own: ship them as separate files with SeaBIOS's
# licence files and source, which this puts next to them (seabios-source.tar.gz also has these build scripts).
set -e
here=$(cd "$(dirname "$0")" && pwd)
src=$(cd "$1" && pwd); mkdir -p "$2"; out=$(cd "$2" && pwd)
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
mkdir "$tmp/bin"; cp "$here"/i386-elf-* "$tmp/bin"; chmod +x "$tmp"/bin/*
for t in objcopy objdump strip; do ln -s "$(command -v i686-w64-mingw32-$t)" "$tmp/bin/i386-elf-$t"; done
export PATH="$tmp/bin:$PATH" PYTHONPATH="$here/py" PYTHONDONTWRITEBYTECODE=1
one() { # name, configuration, target
    cp -R "$src" "$tmp/$1"; cd "$tmp/$1"; rm -rf out; printf "$2" > .config
    set -- "$1" "$3" CROSS_PREFIX=i386-elf- PYTHON=python3 HOSTCC=cc CPP=i686-w64-mingw32-cpp
    n=$1 t=$2; shift 2
    { make "$@" olddefconfig && make -j6 "$@" "out/$t"; } > "$out/$n.log" 2>&1 || { tail -20 "$out/$n.log"; exit 1; }
    cp "out/$t" "$out/$n.bin"
}
one seabios 'CONFIG_QEMU=y\nCONFIG_DEBUG_LEVEL=3\n' bios.bin & a=$!
one vgabios 'CONFIG_QEMU=y\nCONFIG_VGA_BOCHS=y\nCONFIG_BUILD_VGABIOS=y\n' vgabios.bin & b=$!
wait $a; wait $b
cp "$src/COPYING" "$src/COPYING.LESSER" "$out/"
mkdir "$tmp/src"; cp -R "$src" "$tmp/src/seabios"; rm -rf "$tmp/src/seabios/.git" "$tmp/src/seabios/out" "$tmp/src/seabios/.config"
cp -R "$here" "$tmp/src/build-scripts"
printf 'SeaBIOS %s, unmodified, and the scripts Superfast builds it with:\nsh build-scripts/build.sh seabios OUT-DIR\nHome: https://www.seabios.org. Licence: seabios/COPYING.LESSER (LGPLv3) and the notices in each file.\n' \
    "$(git -C "$src" describe --tags 2>/dev/null || cat "$src/.version" 2>/dev/null || echo '(version unknown)')" > "$tmp/src/README"
COPYFILE_DISABLE=1 tar -czf "$out/seabios-source.tar.gz" --uid 0 --gid 0 --uname root --gname wheel -C "$tmp/src" README seabios build-scripts
ls -l "$out/seabios.bin" "$out/vgabios.bin"
