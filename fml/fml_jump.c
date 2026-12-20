/**
 * @file    fml_jump.c
 */
#include "fml_jump.h"
#include "fml_image.h"
#include "stm32f4_regs.h"

#define NVIC_ICER_BASE 0xE000E180UL
#define NVIC_ICPR_BASE 0xE000E280UL

void fml_jump_to_image(uint32_t hdr_base)
{
    const uint32_t payload = fml_image_payload(hdr_base);
    const uint32_t msp = *(const volatile uint32_t *)payload;
    const uint32_t reset = *(const volatile uint32_t *)(payload + 4U);

    cpu_disable_irq();

    /* 关掉 SysTick，避免跳转后旧中断打到新镜像 */
    SYST_CSR = 0U;
    SYST_RVR = 0U;
    SYST_CVR = 0U;

    /* 注意：这里**故意不碰 IWDG**。
     * IWDG 一旦由软件启动就无法关闭（只能靠复位），如果 boot 打开它，跳转后
     * app 必须在几百毫秒内接手喂狗，否则复位循环、看起来像"新镜像坏了"。
     * 约定见 REQ-SAFE-001：IWDG 归 app 所有，由 app 初始化完成后自行启动。 */

    /* 清掉所有外设中断的使能与挂起位 */
    for (uint32_t i = 0U; i < 8U; i++) {
        REG32(NVIC_ICER_BASE + i * 4U) = 0xFFFFFFFFUL;
        REG32(NVIC_ICPR_BASE + i * 4U) = 0xFFFFFFFFUL;
    }

    SCB_VTOR = payload;
    cpu_dsb();
    cpu_isb();

    __asm volatile (
        "msr msp, %0\n\t"
        "bx  %1\n\t"
        :
        : "r" (msp), "r" (reset)
        : "memory");

    __builtin_unreachable();
}
