/*
 * STM32F429IGT6 bootloader / 跳板 共用链接脚本（唯一一份）
 *
 * 三个镜像（boot 副本 A、boot 副本 B、S0 跳板）共用本脚本，差别只在
 * 链接命令行传进来的两个符号，脚本本身不再复制粘贴：
 *
 *   build.ps1 -Slot a   -> --defsym __FLASH_ORIGIN=0x08004080 --defsym __FLASH_LEN=49024
 *   build.ps1 -Slot b   -> --defsym __FLASH_ORIGIN=0x08010080 --defsym __FLASH_LEN=65408
 *   build.ps1 -Slot s0  -> --defsym __FLASH_ORIGIN=0x08000000 --defsym __FLASH_LEN=16384
 *                          （另加 -Wl,-e=reset_handler，S0 的入口叫 reset_handler）
 * 两个符号没有默认值：漏传就报 "undefined symbol __FLASH_ORIGIN" 直接失败，
 * 不会静默链出一份放错地址的镜像。
 *
 * 分区（改这里必须同时改 fml_image.h 和 check_parity.py）：
 *   S0   0x08000000 + 16 KB  跳板，永远不擦，两份 boot 都坏时由它出手
 *   副本 A 0x08004000 + 48 KB  扇区 1-3（S1-S3）
 *   副本 B 0x08010000 + 64 KB  扇区 4（S4）
 * 副本基址前 128 B 是镜像头，payload 从 +0x80 起，所以 ORIGIN 是基址 + 0x80，
 * LENGTH 是副本大小 - 128 B。
 *
 * 为什么 A 是 48 KB 而不是 64 KB：S0 必须整段留给跳板，S1-S3 正好 3 × 16 KB。
 *
 * v1.12 起不再有 .ramfunc 搬运器：boot 升级只写非活动副本，
 * 当前执行的代码不会在脚下被擦掉，所以没有任何代码需要搬进 RAM。
 * .ramfunc 段仍保留（空段不影响链接与产物），供将来需要时使用。
 */
ENTRY(Reset_Handler)

MEMORY
{
  FLASH (rx)  : ORIGIN = __FLASH_ORIGIN, LENGTH = __FLASH_LEN
  RAM   (rwx) : ORIGIN = 0x20000000, LENGTH = 128K
}

_estack = ORIGIN(RAM) + LENGTH(RAM);
_Min_Heap_Size  = 0x200;
_Min_Stack_Size = 0x800;

SECTIONS
{
  /* 向量表必须在镜像最前面：boot 是 +0x80 的 payload，S0 是 0x08000000 本体，
   * 复位时 CPU 都从这里取 MSP 与 Reset。 */
  .isr_vector :
  {
    . = ALIGN(4);
    KEEP(*(.isr_vector))
    . = ALIGN(4);
  } >FLASH

  .text :
  {
    . = ALIGN(4);
    KEEP(*(.text.reset))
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
   * 才能在自己擦掉 S0-S1 之后继续执行完。S0 不用这段，空段不产生输出。 */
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

  /* S0 用 -nostdlib 链，没有 unwind 表也没有编译器注释段，留着只会占 Flash */
  /DISCARD/ :
  {
    *(.ARM.exidx*)
    *(.comment)
  }
}
