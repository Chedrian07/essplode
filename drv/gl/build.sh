#!/bin/sh
# build.sh MESA.tar.xz: OpenGL for the Windows guest (README.md), from Mesa 26.3.3's source and mesa.patch. Runs on Linux with
# podman or docker; the container is Fedora with its MinGW compilers. Leaves sfgl.dll (64-bit), sfgl32.dll (32-bit) and
# Mesa-License.txt in ../out/gl (or $OUT), where ../cd.sh takes them for the guest tools disc.
set -eu
[ $# = 1 ] && [ -f "$1" ] || { sed -n '2,4s/^# //p' "$0" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd); tar=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
out=${OUT:-$here/../out/gl}; mkdir -p "$out"; out=$(cd "$out" && pwd)
run=$(command -v podman || command -v docker)
"$run" run --rm --security-opt label=disable -v "$tar:/mesa.tar.xz:ro" -v "$here/mesa.patch:/mesa.patch:ro" -v "$out:/out" "${IMAGE:-registry.fedoraproject.org/fedora:latest}" sh -euc '
command -v i686-w64-mingw32-g++ > /dev/null && command -v meson > /dev/null && command -v patch > /dev/null || dnf -y -q install meson ninja-build gcc gcc-c++ flex bison patch \
    python3-mako python3-pyyaml python3-packaging glslang mingw64-gcc-c++ mingw64-winpthreads-static mingw32-gcc-c++ mingw32-winpthreads-static tar xz
mkdir /src; tar xf /mesa.tar.xz -C /src --strip-components=1; cd /src; patch -s -p1 < /mesa.patch
for a in "x86_64 x86_64 sfgl.dll" "i686 x86 sfgl32.dll"; do
    set -- $a; t=$1-w64-mingw32
    printf "[binaries]\nc = \"$t-gcc\"\ncpp = \"$t-g++\"\nar = \"$t-ar\"\nstrip = \"$t-strip\"\nwindres = \"$t-windres\"\n[host_machine]\nsystem = \"windows\"\ncpu_family = \"$2\"\ncpu = \"$1\"\nendian = \"little\"\n" | tr "\"" "\047" > /$1.txt
    meson setup /b-$1 --cross-file /$1.txt --wrap-mode=nofallback -Dbuildtype=release -Dgallium-drivers=softpipe,svga -Dvulkan-drivers= \
        -Dllvm=disabled -Dplatforms=windows -Dopengl=true -Dgles1=disabled -Dgles2=disabled -Degl=disabled -Dzlib=disabled -Dzstd=disabled \
        -Dshared-glapi=enabled -Dmin-windows-version=7 -Dc_link_args=-static -Dcpp_link_args=-static > /dev/null
    ninja -C /b-$1 src/gallium/targets/wgl/libgallium_wgl.dll > /b-$1.log 2>&1 || { tail -40 /b-$1.log; exit 1; }
    $t-strip -o /out/$3 /b-$1/src/gallium/targets/wgl/libgallium_wgl.dll
done
{
    echo "OpenGL for Windows guests: Mesa 26.3.3 (https://www.mesa3d.org) with a layer on Direct3D 11 by Cumlimited LLC, under the MIT license."
    echo "The source is Mesa 26.3.3 and drv/gl/mesa.patch in the project."
    for f in docs/license.rst licenses/MIT licenses/SGI-B-2.0 licenses/BSL-1.0 licenses/Apache-2.0; do printf "\n==== Mesa: $f ====\n\n"; cat $f; done
    for f in crt winpthreads libgcc; do
        g=/usr/share/licenses/mingw64-$f/COPYING; [ $f != libgcc ] || g=$g.RUNTIME
        printf "\n==== MinGW-w64: $f ====\n\n"; cat $g || exit 1
    done
    printf "\n==== Copyright notices in the Mesa files used ====\n\n"
    grep -rhIoiE "copyright (\(c\)|©|[0-9]{4}).*" src/util src/compiler src/mesa src/gallium/auxiliary src/gallium/include src/gallium/frontends/wgl \
        src/gallium/drivers/svga src/gallium/drivers/softpipe src/gallium/winsys/svga/d3d11 src/gallium/winsys/sw src/gallium/targets/wgl include |
        sed "s/[ *\/]*$//" | sort -fu
} > /license; sed "s/$/\r/" /license > /out/Mesa-License.txt
chmod 644 /out/*'
ls -l "$out"
