// SPDX-License-Identifier: GPL-3.0-only
# A 64 KiB ROM for QEMU that puts the processor where superfast's loader puts it: long mode, the first GiB identity-
# mapped, at the entry point that QEMU's loader stores at 0x500.
        .code16
        .text
start:  cli
        .byte 0xea                      # to the copy below 1 MiB
        .word low - start, 0xf000
low:
        xorw %ax, %ax
        movw %ax, %ds
        movw %ax, %es
        movw %ax, %ss
        movw $0x1000, %di
        xorl %eax, %eax
        movl $0xc00, %ecx
        cld
        rep stosl
        movl $0x2003, 0x1000
        movl $0x3003, 0x2000
        movw $0x3000, %di
        movl $0x83, %eax
1:      movl %eax, (%di)
        addw $8, %di
        addl $0x200000, %eax
        cmpw $0x4000, %di
        jb 1b
        lgdtl %cs:(gdtr - start)
        movl $0x620, %eax
        movl %eax, %cr4
        movl $0x1000, %eax
        movl %eax, %cr3
        movl $0xc0000080, %ecx
        movl $0x901, %eax
        xorl %edx, %edx
        wrmsr
        movl $0x80010033, %eax
        movl %eax, %cr0
        .byte 0x66, 0xea
        .long long64 - start + 0xf0000
        .word 8
        .code64
long64: movl $16, %eax
        movl %eax, %ds
        movl %eax, %es
        movl %eax, %ss
        movl $0x9fff8, %esp
        movq 0x500, %rax
        jmp *%rax
        .p2align 3
gdt:    .quad 0, 0x00af9b000000ffff, 0x00cf93000000ffff
gdtr:   .word 23
        .long gdt - start + 0xf0000
        .org 0xfff0
        .code16
        .byte 0xe9
        .word start - . - 2
        .org 0x10000
