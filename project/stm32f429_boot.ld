/* STM32F429IGT6 bootloader 链接脚本
 * FLASH: 0x08000000 起 64 KB（扇区 0-3 = 运行区）
 *        扇区 4（0x08010000，64 KB）留给 boot 自更新的暂存区，不参与链接
 * RAM  : 0x20000000 起 128 KB（SRAM1+SRAM2，不含 CCM）
 *
 * boot 自身 OTA 的 RAM 常驻拷贝器用 section(".data") 放在 .data 里：
 * 它靠启动时的 .data 拷贝进 RAM 才能在"擦掉自己所在扇区"时继续执行，
 * 所以 .data 段不能被优化成只读或丢弃（见 fml_bootota.c 的说明）。
 */
ENTRY(Reset_Handler)

MEMORY
{
  FLASH (rx)  : ORIGIN = 0x08000000, LENGTH = 64K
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
