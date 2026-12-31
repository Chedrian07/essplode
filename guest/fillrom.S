// SPDX-License-Identifier: GPL-3.0-only
# 64 KiB ROM for tests/check_restore.py: in real mode with 32-bit addressing (no A20 wrap here),
# fills the low 2 GiB: every fourth page left zero, the rest with (page ^ 0x5a5a...) in every dword,
# then FILLED on COM1 and a spin. Pages below 16 are left alone.
        .code16
        .text
start:  cli
        xorw %ax, %ax
        movw %ax, %ds
        movw %ax, %es
        movw %ax, %ss
        xorl %ebx, %ebx
fill:   cmpl $524288, %ebx
        jae filled
        cmpl $16, %ebx
        jb next
        testl $3, %ebx
        jz next
        movl %ebx, %edi
        shll $12, %edi
        movl %ebx, %eax
        xorl $0x5a5a5a5a, %eax
        movl $1024, %ecx
        .byte 0x67
        rep stosl
next:   incl %ebx
        jmp fill
filled: movw $(msg - start), %si
4:      movb %cs:(%si), %al
        testb %al, %al
        jz spin
        movw $0x3f8, %dx
        outb %al, %dx
        incw %si
        jmp 4b
spin:   cli
        jmp spin
msg:    .ascii "FILLED\n\0"
        .org 0xfff0
        .code16
        .byte 0xe9
        .word start - . - 2
        .org 0x10000
