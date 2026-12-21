/**
 * @file    startup_stm32f429xx.s
 * @brief   最小启动文件：向量表 + Reset_Handler + 默认中断处理。
 */
  .syntax unified
  .cpu cortex-m4
  .fpu softvfp
  .thumb

  .global g_pfnVectors
  .global Reset_Handler
  .global Default_Handler

  .word _sidata
  .word _sdata
  .word _edata
  .word _sbss
  .word _ebss
  .word _siramfunc
  .word _sramfunc
  .word _eramfunc

  .section .text.Reset_Handler
  .weak Reset_Handler
  .type Reset_Handler, %function
Reset_Handler:
  ldr sp, =_estack
  /* 拷贝 .data */
  ldr r0, =_sdata
  ldr r1, =_edata
  ldr r2, =_sidata
  b   LoopCopyDataInit
CopyDataInit:
  ldr r3, [r2], #4
  str r3, [r0], #4
LoopCopyDataInit:
  cmp r0, r1
  bcc CopyDataInit
  /* 清零 .bss */
  ldr r2, =_sbss
  ldr r4, =_ebss
  movs r3, #0
  b   LoopFillZerobss
FillZerobss:
  str r3, [r2], #4
LoopFillZerobss:
  cmp r2, r4
  bcc FillZerobss

  /* 拷贝 .ramfunc（boot 自更新用的 RAM 常驻代码：
   * 擦 S0 时必须从 RAM 取指，所以这段代码 LMA 在 Flash、VMA 在 RAM） */
  ldr r0, =_sramfunc
  ldr r1, =_eramfunc
  ldr r2, =_siramfunc
  b   LoopCopyRamFunc
CopyRamFunc:
  ldr r3, [r2], #4
  str r3, [r0], #4
LoopCopyRamFunc:
  cmp r0, r1
  bcc CopyRamFunc

  bl  main
LoopForever:
  b   LoopForever

  .size Reset_Handler, .-Reset_Handler

  .section .text.Default_Handler, "ax", %progbits
  .type Default_Handler, %function
Default_Handler:
  b Default_Handler
  .size Default_Handler, .-Default_Handler

  .section .isr_vector, "a", %progbits
  .type g_pfnVectors, %object
g_pfnVectors:
  .word _estack
  .word Reset_Handler
  .word NMI_Handler
  .word HardFault_Handler
  .word MemManage_Handler
  .word BusFault_Handler
  .word UsageFault_Handler
  .word 0
  .word 0
  .word 0
  .word 0
  .word SVC_Handler
  .word DebugMon_Handler
  .word 0
  .word PendSV_Handler
  .word SysTick_Handler
  /* 外部中断：全部走默认处理 */
  .rept 82
  .word Default_Handler
  .endr

  .size g_pfnVectors, .-g_pfnVectors

  .weak NMI_Handler
  .thumb_set NMI_Handler, Default_Handler
  .weak HardFault_Handler
  .thumb_set HardFault_Handler, Default_Handler
  .weak MemManage_Handler
  .thumb_set MemManage_Handler, Default_Handler
  .weak BusFault_Handler
  .thumb_set BusFault_Handler, Default_Handler
  .weak UsageFault_Handler
  .thumb_set UsageFault_Handler, Default_Handler
  .weak SVC_Handler
  .thumb_set SVC_Handler, Default_Handler
  .weak DebugMon_Handler
  .thumb_set DebugMon_Handler, Default_Handler
  .weak PendSV_Handler
  .thumb_set PendSV_Handler, Default_Handler
  .weak SysTick_Handler
  .thumb_set SysTick_Handler, Default_Handler
