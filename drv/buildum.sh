# SPDX-License-Identifier: GPL-3.0-only
# Builds the user-mode half (W7=1: the Windows 7 build, sfum7.dll and sfum732.dll, with SF_WIN7) with the Windows kits in wdk/: drv/out/sfum.dll, and sfum32.dll for 32-bit programs.
cd "$(dirname "$0")"; set -e
W=../wdk/microsoft.windows.wdk.x64/c; S=../wdk/microsoft.windows.sdk.cpp/c; L=../wdk/microsoft.windows.sdk.cpp.x64/c; V=10.0.26100.0
mkdir -p out
U=sfum; [ -n "$W7" ] && U=sfum7 && set -- /DSF_WIN7
[ -n "$VISTA" ] && U=sfum6 && set -- /DSF_WIN7 /DSF_VISTA # Windows Vista: sfum6.dll and sfum632.dll
X="$*"
LLVM=/opt/homebrew/opt/llvm@22/bin; LD=/opt/homebrew/opt/lld@22/bin/lld-link
half() { # TARGET NAME DEFINES...
  t=$1 n=$2; shift 2
  $LLVM/clang-cl --target=$t-pc-windows-msvc /c /O2 ${SAY:+/DSAY} /W3 /GS- /Zl -Wno-everything -Werror=incompatible-function-pointer-types -Werror=implicit-function-declaration -Werror=return-type \
    "$@" /DWIN32_LEAN_AND_MEAN /DNTDDI_VERSION=0x0A000000 /D_WIN32_WINNT=0x0A00 /DWINVER=0x0A00 /DD3D11DDI_MINOR_HEADER_VERSION=3 /DD3D_UMD_INTERFACE_VERSION=0x3004 /DCINTERFACE /DCOBJMACROS \
    -imsvc $W/Include/$V/um -imsvc $S/Include/$V/shared -imsvc $W/Include/$V/shared -imsvc $S/Include/$V/um -imsvc $W/Include/$V/km/crt \
    sfum.c /Foout/$n.obj
}
half x86_64 $U /D_AMD64_ /D_WIN64 /DAMD64 $X
$LD /nologo /dll /noentry /nodefaultlib /machine:x64 /release /out:out/$U.dll out/$U.obj /libpath:$L/um/x64 kernel32.lib
half i686 ${U}32 /D_X86_ /Oy- -msse2 $X # frame pointers, for by_unity's walk
# The kit here has no 32-bit libraries: one is made from the functions that are used
{ echo LIBRARY KERNEL32.dll; echo EXPORTS; $LLVM/llvm-nm -u out/${U}32.obj | awk '{print $2}' | sed -n 's/^__imp__//p'; } > out/k32.def
$LLVM/llvm-dlltool -k -m i386 -d out/k32.def -l out/k32.lib
$LD /nologo /dll /noentry /nodefaultlib /machine:x86 /safeseh:no /release /export:OpenAdapter10_2=_OpenAdapter10_2@4 /export:OpenAdapter=_OpenAdapter@4 /out:out/${U}32.dll out/${U}32.obj out/k32.lib
ls -l out/$U.dll out/${U}32.dll
