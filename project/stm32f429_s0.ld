/*
 * 跳板（S0）链接脚本：0x08000000 + 16 KB。
 *
 * 由 scripts\build.ps1 -Slot s0 产出 build\boot-s0.bin（首 8 字节 = MSP + Reset），
 * 向量表来自 main.c 的 g_isr_vector（`.isr_vector` 段固定在最前）。
 * 烧写走 scripts/flash.ps1（-Mode jumper 或 -Mode migrate），不要手点 hex。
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
    /* 向量表必须在 0x08000000 最前面：复位时 CPU 从这里取 MSP 与 Reset。 */
    .isr_vector :
    {
        KEEP(*(.isr_vector))
    } > FLASH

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
