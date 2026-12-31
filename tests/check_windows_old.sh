#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# What older Windows versions rely on in the Q35 machine, the firmware and the drivers.
set -eu
cd "$(dirname "$0")/.."

fail=0
has() { grep -qF -- "$1" "$2" || { echo "check_windows_old: $2 no longer has $1"; fail=1; }; }

# Q35 PCI IDs and classes from src/q35.c (host, VGA, LPC, AHCI, HDA, NIC).
has '0x29c08086' src/q35.c
has '0x11111234' src/q35.c
has '0x29188086' src/q35.c
has '0x29228086, 0x010601' src/q35.c
has '0x293e8086, 0x040300' src/q35.c
has '0x10d38086, 0x020000' src/q35.c
has '0x10d3' src/net.c

# Timers: PM timer at 0x608 always; the HPET table at 0xfed00000 and its decode only with HPET=1.
has 'PUT(76, u32, 0x608)' src/acpi.c
has 'case 0x608: if (!wr) *v = pm_timer(c); return 1;' src/pc.c
has 'getenv("HPET")' src/pc.c
has '"HPET"' src/acpi.c
has '0xfed00000' src/acpi.c
has '0xfed00000' src/pc.c
has 'known("hpet-missing"' tests/check_dev.c
has 'hpet-table-found' tests/check_dev.c
has 'hpet-oneshot-vector' tests/check_dev.c
has 'hpet-periodic-vector' tests/check_dev.c
has 'hpet-snap-vector' tests/check_dev.c
has 'hpet-level-vector' tests/check_dev.c
has 'fadt-pm-timer' tests/check_dev.c
has 'fadt-pm-timer-24bit' tests/check_dev.c
has 'old-pci-hda-id' tests/check_dev.c
has 'old-pci-nic-id' tests/check_dev.c

# Firmware named by windows.sh (OVMF x64, no CSM/BIOS); the vars template is copied by
# tools/make-vars.sh when there is one, else it makes a blank 540672-byte store.
has 'edk2-x86_64-code.fd' windows.sh
has 'make-vars.sh' windows.sh
has 'edk2-i386-vars.fd' tools/make-vars.sh
has '540672' tools/make-vars.sh

# Windows 7 SMP: VbeShim must reserve physical page 0 as EfiReservedMemoryType (not EfiBootServicesCode),
# or ntoskrnl reclaims it and unmaps HalpPageZero before HalpStartProcessor reads/writes 0x467 (STOP 0x50).
has 'EfiReservedMemoryType' tools/fw/ovmf.patch
if grep -qF -- 'EfiBootServicesCode' tools/fw/ovmf.patch; then
    echo "check_windows_old: tools/fw/ovmf.patch still allocates page 0 as EfiBootServicesCode"
    fail=1
fi
# Windows 7 winload.efi calls UEFI services on a small low-memory stack; CpuDxe must keep MtrrLib's
# 16 KiB scratch buffer off the stack or CpuSetMemoryAttributes overwrites winload.efi's page tables.
has 'mMtrrScratch' tools/fw/ovmf.patch
has 'UefiCpuPkg' tools/fw/build-ovmf.sh

# Driver package currently targets Windows 10 / WDDM 1.2 DDI 0x300E, UMD 0x3004.
for inf in drv/sfkm.inf drv/sfdisp.inf; do
    has 'NTamd64.10.0...16299' "$inf"
    has 'PCI\VEN_1234&DEV_1111' "$inf"
done
for c in drv/sfkm.c drv/sfdisp.c; do
    has 'DXGKDDI_WDDMv1_2' "$c"
    has 'NonPagedPoolNx' "$c"
done
has 'DDXGKDDI_INTERFACE_VERSION=0x300E' drv/build.sh
has 'NTDDI_VERSION=0x0A000000' drv/build.sh
has '/subsystem:native,10.0' drv/build.sh
has 'D3D_UMD_INTERFACE_VERSION=0x3004' drv/buildum.sh
has 'D3D11_0_vista_DDI_INTERFACE_VERSION' drv/sfum.c
has 'D3D11_0_7_DDI_INTERFACE_VERSION' drv/sfum.c

exit $fail
