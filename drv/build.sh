# SPDX-License-Identifier: GPL-3.0-only
# Builds drv/out/$D.sys (sfdisp, or sfkm for the full driver) with the Windows driver kit in wdk/.
cd "$(dirname "$0")"; set -e
W=../wdk/microsoft.windows.wdk.x64/c; S=../wdk/microsoft.windows.sdk.cpp/c; V=10.0.26100.0
mkdir -p out; D=${D:-sfdisp}
/opt/homebrew/opt/llvm@22/bin/clang-cl --target=x86_64-pc-windows-msvc /c /O2 ${SAY:+/DSAY} ${TRACING:+/DTRACING} /W3 /GS- /Gz /kernel /Zl -Wno-everything -Werror=incompatible-function-pointer-types -Werror=implicit-function-declaration \
  /D_AMD64_ /D_WIN64 /DAMD64 /DNTDDI_VERSION=0x0A000000 /D_WIN32_WINNT=0x0A00 /DWINVER=0x0A00 /DDXGKDDI_INTERFACE_VERSION=0x300E \
  -imsvc $W/Include/$V/km -imsvc $W/Include/$V/shared -imsvc $S/Include/$V/shared -imsvc $S/Include/$V/um -imsvc $W/Include/$V/km/crt \
  ${D:=sfdisp}.c /Foout/$D.obj
/opt/homebrew/opt/lld@22/bin/lld-link /nologo /driver /tsaware:no /subsystem:native,10.0 /entry:DriverEntry /nodefaultlib /machine:x64 /release /integritycheck:no /out:out/$D.sys out/$D.obj \
  /libpath:$W/Lib/$V/km/x64 ntoskrnl.lib hal.lib displib.lib
ls -l out/$D.sys
