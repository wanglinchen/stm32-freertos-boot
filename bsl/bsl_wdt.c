/**
 * @file    bsl_wdt.c
 * @brief   IWDG 故障态启动（寄存器级，不用 HAL）。
 *
 * 时间基准（2026-12-21 实测修正）：LSI ≈ 32 kHz。
 *   PR=4 → /64 分频 → 500 Hz，1 tick = 2 ms。
 *   6 s 超时 = 3000 tick，RLR 写 2999。
 *
 * 两个坑，旧代码写 PR=4 却按 1 kHz 算 RLR=5999，实测只有 3.7 s：
 *   1) IWDG_PR 写的是**分频编码**不是分频值：0=/4、1=/8、2=/16、3=/32、4=/64。
 *      所以"写 4"得到 500 Hz，不是注释里以为的 1 kHz。
 *   2) IWDG_RLR 只有 12 位，上限 4095。5999 会被硬件截断成 1903，
 *      1903 tick × 2 ms ≈ 3.8 s —— 与板上实测的 3.7 s 完全对得上。
 *   选 /64 而不是 /32 的原因：1 ms/tick 下 6 s 需要 6000，超出 12 位上限；
 *   2 ms/tick 下 3000 装得下。下面两条静态断言把这两个约束钉死。
 */
#include "bsl_wdt.h"
#include "stm32f4_regs.h"

#define WDT_PRESC_CODE   4U     /* /64：32 kHz / 64 = 500 Hz */
#define WDT_TICK_MS      2U     /* 1 tick = 2 ms */

_Static_assert((BSL_WDT_FAULT_MS % WDT_TICK_MS) == 0U,
               "BSL_WDT_FAULT_MS must be a multiple of the IWDG tick (2 ms)");
_Static_assert((BSL_WDT_FAULT_MS / WDT_TICK_MS) <= 4096U,
               "IWDG_RLR is 12-bit: timeout/2ms must fit in 4095");

void bsl_wdt_start_fault(void)
{
    /* 0xCCCC：启动（非窗口模式） */
    IWDG_KR = IWDG_KR_START_KEY;

    /* 解锁 PR/RLR */
    IWDG_KR = IWDG_KR_ACCESS_KEY;

    /* /64 分频 → 500 Hz（1 tick = 2 ms） */
    IWDG_PR = WDT_PRESC_CODE;
    while ((IWDG_SR & IWDG_SR_PVU) != 0U) {
        /* 等预分频写进去 */
    }

    IWDG_RLR = (BSL_WDT_FAULT_MS / WDT_TICK_MS) - 1U;
    while ((IWDG_SR & IWDG_SR_RVU) != 0U) {
        /* 等重装值写进去 */
    }

    /* 立即装载并重新上锁；之后**不再喂**，让它自己溢出 */
    IWDG_KR = IWDG_KR_RELOAD_KEY;
}
