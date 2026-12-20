/**
 * @file    bsl_wdt.c
 * @brief   IWDG 故障态启动（寄存器级，不用 HAL）。
 *
 * LSI ≈ 32 kHz：PR=32 → 1 kHz 计数（1 ms/tick），RLR=BSL_WDT_FAULT_MS-1
 * 即得到 6 s 超时。写 PR/RLR 之后必须等 SR 的 PVU/RVU 清零才算生效，
 * 否则设的是旧值、超时会跟预期不符。
 */
#include "bsl_wdt.h"
#include "stm32f4_regs.h"

void bsl_wdt_start_fault(void)
{
    /* 0xCCCC：启动（非窗口模式） */
    IWDG_KR = IWDG_KR_START_KEY;

    /* 解锁 PR/RLR */
    IWDG_KR = IWDG_KR_ACCESS_KEY;

    /* PR=32（4 分频 = 1 kHz @32 kHz LSI） */
    IWDG_PR = 4U;
    while ((IWDG_SR & IWDG_SR_PVU) != 0U) {
        /* 等预分频写进去 */
    }

    IWDG_RLR = (BSL_WDT_FAULT_MS - 1U);
    while ((IWDG_SR & IWDG_SR_RVU) != 0U) {
        /* 等重装值写进去 */
    }

    /* 立即装载并重新上锁；之后**不再喂**，让它自己溢出 */
    IWDG_KR = IWDG_KR_RELOAD_KEY;
}
