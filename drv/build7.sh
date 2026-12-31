# SPDX-License-Identifier: GPL-3.0-only
# Builds drv/out/sfkm7.sys, the kernel half for Windows 7 (WDDM 1.1), from the same source as sfkm.sys (SF_WIN7).
# VISTA=1: sfkm6.sys for Windows Vista SP1 and later (WDDM 1.0; SF_VISTA as well).
cd "$(dirname "$0")"; set -e
W=../wdk/microsoft.windows.wdk.x64/c; S=../wdk/microsoft.windows.sdk.cpp/c; V=10.0.26100.0
mkdir -p out
if [ -n "$VISTA" ]; then N=6 VER=0x0600 DDI=0x1053 SUB=6.00 X=/DSF_VISTA; else N=7 VER=0x0601 DDI=0x2005 SUB=6.01 X=; fi
/opt/homebrew/opt/llvm@22/bin/clang-cl --target=x86_64-pc-windows-msvc /c /O2 ${SAY:+/DSAY} ${TRACING:+/DTRACING} /W3 /GS- /Gz /kernel /Zl -Wno-everything -Werror=incompatible-function-pointer-types -Werror=implicit-function-declaration \
  /D_AMD64_ /D_WIN64 /DAMD64 /DNTDDI_VERSION=${VER}0000 /D_WIN32_WINNT=$VER /DWINVER=$VER /DDXGKDDI_INTERFACE_VERSION=$DDI /DSF_WIN7 $X \
  -imsvc $W/Include/$V/km -imsvc $W/Include/$V/shared -imsvc $S/Include/$V/shared -imsvc $S/Include/$V/um -imsvc $W/Include/$V/km/crt \
  sfkm.c /Foout/sfkm$N.obj
/opt/homebrew/opt/lld@22/bin/lld-link /nologo /driver /tsaware:no /subsystem:native,$SUB /entry:DriverEntry /nodefaultlib /machine:x64 /release /integritycheck:no /out:out/sfkm$N.sys out/sfkm$N.obj \
  /libpath:$W/Lib/$V/km/x64 ntoskrnl.lib hal.lib displib.lib
ls -l out/sfkm$N.sys
# sfinst7.exe, the installer helper on the Windows 7 disc (cd7/sfinst7.c): a console program for Windows 7 64-bit
L=../wdk/microsoft.windows.sdk.cpp.x64/c
/opt/homebrew/opt/llvm@22/bin/clang-cl --target=x86_64-pc-windows-msvc /c /O2 /GS- /Zl -Wno-everything -Werror=implicit-function-declaration /D_AMD64_ /DAMD64 /D_WIN32_WINNT=$VER /DWINVER=$VER \
  -imsvc $S/Include/$V/shared -imsvc $S/Include/$V/um -imsvc $W/Include/$V/km/crt cd7/sfinst7.c /Foout/sfinst$N.obj
/opt/homebrew/opt/lld@22/bin/lld-link /nologo /nodefaultlib /machine:x64 /subsystem:console,$SUB /entry:start /out:out/sfinst$N.exe out/sfinst$N.obj \
  /libpath:$L/um/x64 kernel32.lib user32.lib shell32.lib
ls -l out/sfinst$N.exe
