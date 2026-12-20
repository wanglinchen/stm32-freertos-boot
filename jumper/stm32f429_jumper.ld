/*
 * 跳板正式版链接脚本（进 S0：0x08000000 + 16 KB）。
 *
 * 注意：现在还没有接线。本文件只用于 `build.ps1 -Real` 的编译验证，
 * 不要烧进 0x08000000——那会顶掉当前正在跑的 boot（S0-S3 运行区）。
 * 真正落地前必须先完成迁移 9 步（见 docs/design/boot-recovery.md §8）。
 *
 * 代码预算 4 KB，剩下的 12 KB 是留给将来可能的签名校验的余量。
 */
ENTRY(reset_handler)

MEMORY
{
    FLASH (rx)  : ORIGIN = 0x08000000, LENGTH = 16K
    RAM   (rwx) : ORIGIN = 0x20000000, LENGTH = 128K
}

SECTIONS
{
    .text :
    {
        KEEP(*(.text.reset))
        *(.text*)
        *(.rodata*)
    } > FLASH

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
