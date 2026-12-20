/* STM32F429IGT6 bootloader 链接脚本 —— **副本 A**
 * 副本 B 见 stm32f429_boot_b.ld，两份只差 MEMORY 的 ORIGIN/LENGTH，
 * 其余段落必须逐字一致。
 * FLASH: 0x08004080 起 48 KB - 128 B（扇区 1-3 = boot 副本 A 的 payload）
 *        副本 A 基址 0x08004000，前 128 B 是镜像头，payload 从 +0x80 起，
 *        所以 ORIGIN 必须是 0x08004080 而不是 0x08004000。
 *        S0（0x08000000，16 KB）是跳板、S4（0x08010000，64 KB）是副本 B，
 *        两者都不参与本链接：boot 只在自己这一份副本里执行，另一份由收包逻辑写。
 *
 * 为什么是 48 KB 而不是 64 KB：S0 必须整段留给跳板（跳板永远不擦，
 * 才能在两个 boot 副本都坏掉时还能出手），S1-S3 正好 3 × 16 KB。
 * 这是硬上限，改分区必须同时改 fml_image.h 和 check_parity.py。
 *
 * v1.12 起不再有 .ramfunc 搬运器：boot 升级只写非活动副本，
 * 当前执行的代码不会在脚下被擦掉，所以没有任何代码需要搬进 RAM。
 * .ramfunc 段仍保留（空段不影响链接与产物），供将来需要时使用。
 */
ENTRY(Reset_Handler)

MEMORY
{
  FLASH (rx)  : ORIGIN = 0x08004080, LENGTH = 48K - 128
  RAM   (rwx) : ORIGIN = 0x20000000, LENGTH = 128K
}

_estack = ORIGIN(RAM) + LENGTH(RAM);
_Min_Heap_Size  = 0x200;
_Min_Stack_Size = 0x800;

SECTIONS
{
  .isr_vector :
  {
    . = ALIGN(4);
    KEEP(*(.isr_vector))
    . = ALIGN(4);
  } >FLASH

  .text :
  {
    . = ALIGN(4);
    *(.text)
    *(.text*)
    *(.glue_7)
    *(.glue_7t)
    *(.eh_frame)
    KEEP(*(.init))
    KEEP(*(.fini))
    . = ALIGN(4);
    _etext = .;
  } >FLASH

  .rodata :
  {
    . = ALIGN(4);
    *(.rodata)
    *(.rodata*)
    . = ALIGN(4);
  } >FLASH

  _sidata = LOADADDR(.data);

  .data :
  {
    . = ALIGN(4);
    _sdata = .;
    *(.data)
    *(.data*)
    . = ALIGN(4);
    _edata = .;
  } >RAM AT> FLASH

  .bss :
  {
    . = ALIGN(4);
    _sbss = .;
    __bss_start__ = _sbss;
    *(.bss)
    *(.bss*)
    *(COMMON)
    . = ALIGN(4);
    _ebss = .;
    __bss_end__ = _ebss;
  } >RAM

  /* RAM 常驻代码段：LMA 在 Flash（随固件烧进去），VMA 在 RAM。
   * 启动文件在 .bss 清零前把它拷进 RAM；boot 自更新的搬运函数放在这里，
   * 才能在自己擦掉 S0-S1 之后继续执行完。 */
  .ramfunc :
  {
    . = ALIGN(4);
    _sramfunc = .;
    *(.ramfunc)
    *(.ramfunc*)
    . = ALIGN(4);
    _eramfunc = .;
  } >RAM AT> FLASH
  _siramfunc = LOADADDR(.ramfunc);

  ._user_heap_stack :
  {
    . = ALIGN(8);
    PROVIDE(end = .);
    PROVIDE(_end = .);
    . = . + _Min_Heap_Size;
    . = . + _Min_Stack_Size;
    . = ALIGN(8);
  } >RAM

  .ARM.attributes 0 : { *(.ARM.attributes) }
}
