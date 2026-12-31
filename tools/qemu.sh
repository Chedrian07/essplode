#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Runs a bare-metal image (build/x.flat) in QEMU's translator, output on stdout. SMP and the rest as superfast has them.
cd "$(dirname "$0")/.."
exec qemu-system-x86_64 -M q35 -accel tcg,thread=single,tb-size=512 -cpu ${QCPU:-qemu64} -m 768 -display none -bios build/rom.bin -debugcon stdio \
  -device isa-debug-exit,iobase=0x501,iosize=4 -device loader,file=$1,addr=0x100000,force-raw=on \
  -device loader,addr=0x500,data=$(cat $1.entry),data-len=8 -no-reboot -monitor none -serial none
