# SPDX-License-Identifier: GPL-3.0-only
# NAME: builds NAME.exe for Windows from NAME.c
cd "$(dirname "$0")"; set -e; mkdir -p out
W=../../wdk/microsoft.windows.wdk.x64/c; S=../../wdk/microsoft.windows.sdk.cpp/c; L=../../wdk/microsoft.windows.sdk.cpp.x64/c; V=10.0.26100.0
/opt/homebrew/opt/llvm@22/bin/clang-cl --target=x86_64-pc-windows-msvc /c /O2 /GS- /Zl -Wno-everything -Werror=incompatible-pointer-types -Werror=implicit-function-declaration /D_AMD64_ /DAMD64 /D_WIN32_WINNT=0x0A00 /DWINVER=0x0A00 \
  -imsvc $S/Include/$V/shared -imsvc $S/Include/$V/um -imsvc $W/Include/$V/km/crt $1.c /Foout/$1.obj
/opt/homebrew/opt/lld@22/bin/lld-link /nologo /nodefaultlib /machine:x64 /stack:8000000,8000000 /subsystem:windows /entry:start /out:out/$1.exe out/$1.obj /libpath:$L/um/x64 kernel32.lib user32.lib gdi32.lib
ls -l out/$1.exe
[ "$2" = 32 ] || exit 0
# The same for 32 bits: NAME32.exe, with import libraries made here from what the program asks for
T=/opt/homebrew/opt/llvm@22/bin
$T/clang-cl --target=i686-pc-windows-msvc /c /O2 /GS- /Zl -msse2 -Wno-everything -Werror=incompatible-pointer-types -Werror=implicit-function-declaration /D_X86_ /D_WIN32_WINNT=0x0A00 /DWINVER=0x0A00 \
  -imsvc $S/Include/$V/shared -imsvc $S/Include/$V/um -imsvc $W/Include/$V/km/crt $1.c /Foout/${1}32.obj
need() { $T/llvm-nm -u out/${1}32.obj | awk '{print $2}' | sed -n 's/^__imp__//p'; }
for d in kernel32 user32; do
  { echo "LIBRARY $d.dll"; echo EXPORTS; need $1 | if [ $d = user32 ]; then grep -i "sprintf\|window"; else grep -vi "sprintf\|window"; fi; } > out/$d.def
  $T/llvm-dlltool -k -m i386 -d out/$d.def -l out/${d}_32.lib
done
/opt/homebrew/opt/lld@22/bin/lld-link /nologo /nodefaultlib /machine:x86 /safeseh:no /stack:8000000,8000000 /subsystem:windows /entry:start /out:out/${1}32.exe out/${1}32.obj out/kernel32_32.lib out/user32_32.lib
ls -l out/${1}32.exe
