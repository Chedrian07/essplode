#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Build Essplode's own x86_64 OVMF (UEFI firmware) from an edk2 release, with tools/fw/ovmf.patch applied.
#
#   sh tools/fw/build-ovmf.sh [WORKDIR]      # writes build/ovmf-x86_64-code.fd, and build/ovmf-classic.fd with the app's earlier logo
#
# Why our own build: two edk2 changes stop Windows 7 (and Windows Server 2008 R2) from booting, and the stock
# firmware (QEMU's, Homebrew's) carries both:
#   - "MdeModulePkg: Don't Allocate Page 0" (edk2-stable202508, 91bb5cee36) is avoided by building the release
#     before it: edk2-stable202505.
#   - "OvmfPkg/QemuVideoDxe: purge VbeShim" (ab069d5801, 2024) is undone by ovmf.patch, which restores the small
#     real-mode Int 10h (VBE) handler Windows 7's VGA driver uses, with page 0 allocated as EfiReservedMemoryType so
#     Windows 7 keeps its own page-0 mapping (it needs it to start other cores). It also offers 800x600 beside
#     1024x768: without it Windows Vista runs on a black screen.
# The restored files are edk2's own code (BSD-2-Clause-Patent) and keep their headers. The build also puts the
# Essplode boot logo (tools/fw/logo.bmp) into the firmware. ovmf.patch also moves CpuDxe's 16 KiB MtrrLib scratch
# buffer off the stack: Windows 7's winload.efi calls the firmware on a small stack, which it would overrun.
#
# Needs: git, python3, make, nasm and iasl (Homebrew: nasm, acpica), LLVM clang (Homebrew: llvm) and ld.lld (lld).
# The edk2 checkout (about 2.5 GB with submodules) goes to WORKDIR, default $TMPDIR/edk2-cumpute; it downloads
# from github.com/tianocore/edk2 the first time.
set -e
TAG=edk2-stable202505
here=$(cd "$(dirname "$0")/../.." && pwd)
work=${1:-${TMPDIR:-/tmp}/edk2-cumpute}
work=${work%/}
llvm=${LLVM_BIN:-/opt/homebrew/opt/llvm/bin}
for t in git python3 make nasm iasl "$llvm/clang" ld.lld; do # lld: Homebrew installs it apart from llvm
    command -v "$t" >/dev/null 2>&1 || { echo "build-ovmf: $t not found" >&2; exit 1; }
done
if [ -e "$work" ] && [ "$(cat "$work/.cumpute-tag" 2>/dev/null)" != "$TAG" ]; then
    [ -n "$(ls -A "$work" 2>/dev/null)" ] && [ ! -f "$work/OvmfPkg/OvmfPkgX64.dsc" ] && { echo "build-ovmf: $work is not an edk2 checkout; pick another WORKDIR" >&2; exit 1; }
    rm -rf "$work" # another tag (or an interrupted clone): a shallow checkout cannot switch, so start over
fi
if [ ! -d "$work/.git" ]; then # clone beside it and move it in whole, so an interrupted clone is never reused
    rm -rf "$work.tmp"
    git clone -q --depth 1 --branch "$TAG" --recurse-submodules --shallow-submodules \
        https://github.com/tianocore/edk2.git "$work.tmp"
    echo "$TAG" > "$work.tmp/.cumpute-tag"
    mv "$work.tmp" "$work"
fi
cd "$work"
git checkout -q -f "$TAG" # a fresh tree each time: the patch applies to clean sources
git clean -q -fd -- MdeModulePkg OvmfPkg UefiCpuPkg
git checkout -q -- MdeModulePkg/Logo/Logo.bmp
git apply --whitespace=nowarn "$here/tools/fw/ovmf.patch"
export PYTHON_COMMAND=python3 # macOS has no `python`
make -C BaseTools/Source/C >/dev/null # serially, every time (a no-op once built): VfrCompile's generated sources race under -j
export PATH="$llvm:$PATH" CLANG_BIN="$llvm/"
unset WORKSPACE EDK_TOOLS_PATH CONF_PATH PACKAGES_PATH # the edk2 tree here, not one from the caller's shell
set -- # edksetup.sh reads $1 as its own option
set +e # edksetup.sh is not written for set -e
. ./edksetup.sh >/dev/null
rc=$?
set -e
[ "$rc" -eq 0 ] && command -v build >/dev/null || { echo "build-ovmf: edksetup.sh failed" >&2; exit 1; }
mkdir -p "$here/build"
# firmware LOGO OUTPUT: the boot logo is built in (tools/fw/logo.py patches only stock builds), as a bottom-up BMP for edk2's decoder.
firmware() {
    (cd "$here" && python3 -B -c "from tools.fw import logo; import sys; sys.stdout.buffer.write(logo.artwork(open(sys.argv[1],'rb').read())[0])" "$1") > MdeModulePkg/Logo/Logo.bmp
    build -q -a X64 -t CLANGDWARF -b RELEASE -p OvmfPkg/OvmfPkgX64.dsc -n "$(sysctl -n hw.ncpu)"
    cp Build/OvmfX64/RELEASE_CLANGDWARF/FV/OVMF_CODE.fd "$here/$2"
    echo "build-ovmf: wrote $2 ($TAG + tools/fw/ovmf.patch)"
}
firmware tools/fw/logo-classic.bmp build/ovmf-classic.fd
firmware tools/fw/logo.bmp build/ovmf-x86_64-code.fd
