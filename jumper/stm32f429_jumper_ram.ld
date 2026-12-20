/*
 * 跳板原型（RAM 版）链接脚本。
 *
 * 为什么 ORIGIN 是 0x20000000：原型由 OpenOCD 直接 load 到 SRAM 后 resume，
 * 不占任何 Flash 扇区，也就不可能把现有 boot 顶掉。栈顶由 reset_handler
 * 自己设成 0x20020000（boot 的栈顶），与本段 16 KB 的代码区不重叠。
 *
 * 正式版（进 S0）的链接脚本是 stm32f429_jumper.ld，ORIGIN = 0x08000000、
 * LENGTH = 16K，代码预算仍是 4 KB。
 */
ENTRY(reset_handler)

MEMORY
{
    RAM (rwx) : ORIGIN = 0x20000000, LENGTH = 16K
}

SECTIONS
{
    .text :
    {
        KEEP(*(.text.reset))
        *(.text*)
        *(.rodata*)
    } > RAM

    .data :
    {
        *(.data*)
    } > RAM

    .bss :
    {
        _sbss = .;
        *(.bss*)
        *(COMMON)
        _ebss = .;
    } > RAM

    /DISCARD/ :
    {
        *(.ARM.exidx*)
        *(.comment)
    }
}
