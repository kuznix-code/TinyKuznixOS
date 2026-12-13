/* TinyKuznixOS i686 - multiboot entry and interrupt stubs (AT&T syntax) */
.section .multiboot, "a"
.align 4
.long 0x1BADB002, 0x00000003, -(0x1BADB002 + 0x00000003)   /* magic, flags (page-align modules + memory info), checksum */

.text
.global _start
_start:
    cli
    movl $stack_top, %esp
    xorl %ebp, %ebp
    pushl %ebx                 /* multiboot info */
    pushl %eax                 /* multiboot magic */
    call kmain
1:  hlt
    jmp 1b

.macro ISR n
isr\n:
    pushl $0
    pushl $\n
    jmp isr_common
.endm
.macro ISRE n
isr\n:
    pushl $\n
    jmp isr_common
.endm
ISR 0
ISR 1
ISR 2
ISR 3
ISR 4
ISR 5
ISR 6
ISR 7
ISRE 8
ISR 9
ISRE 10
ISRE 11
ISRE 12
ISRE 13
ISRE 14
ISR 15
ISR 16
ISRE 17
ISR 18
ISR 19
ISR 20
ISRE 21
ISR 22
ISR 23
ISR 24
ISR 25
ISR 26
ISR 27
ISR 28
ISR 29
ISRE 30
ISR 31
ISR 32
ISR 33
ISR 34
ISR 35
ISR 36
ISR 37
ISR 38
ISR 39
ISR 40
ISR 41
ISR 42
ISR 43
ISR 44
ISR 45
ISR 46
ISR 47
ISR 128

isr_common:
    pusha
    pushl %esp
    call isr_c
    addl $4, %esp
    popa
    addl $8, %esp
    iret

.section .rodata
.global isr_table
isr_table:
    .long isr0, isr1, isr2, isr3, isr4, isr5, isr6, isr7, isr8, isr9, isr10, isr11, isr12, isr13, isr14, isr15
    .long isr16, isr17, isr18, isr19, isr20, isr21, isr22, isr23, isr24, isr25, isr26, isr27, isr28, isr29, isr30, isr31
    .long isr32, isr33, isr34, isr35, isr36, isr37, isr38, isr39, isr40, isr41, isr42, isr43, isr44, isr45, isr46, isr47
    .long isr128

.section .bss
.align 16
stack_bottom: .skip 16384
.global stack_top
stack_top:
