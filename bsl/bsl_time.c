/**
 * @file    bsl_time.c
 * @brief   毫秒时基：DWT 周期计数器，不依赖任何中断
 *
 * 为什么不用 SysTick 中断计数：本工程的延时都是"等到够 ms 就走"的循环，
 * 而 boot 里存在 cpsid i 临界区（boot 自更新写副本、Flash 擦写），也可能从 PRIMASK=1 的
 * 状态被跳进来（调试器软启动、以后的热跳转）。只要时基靠中断推进，
 * 中断一被屏蔽 s_ms 就冻结，第一个延时（blink_window 的 1 s）就永远等不完，
 * 现象是上电打印到 "[boot] run" 之后彻底静默。实机验证时踩到过这一条。
 *
 * DWT->CYCCNT 是核心自带的周期计数器，只受 DEMCR.TRCENA 与 DWT_CTRL.CYCCNTENA
 * 控制，与 PRIMASK 无关，因此临界区里照走。
 */
#include "bsl_time.h"
#include "bsl_board.h"

/** 1 ms 对应的核心周期数（boot 全程 SYSCLK = HSI 16 MHz，不切 PLL） */
#define BSL_CYC_PER_MS  (BSL_SYSCLK_HZ / 1000UL)

static void cyccnt_start(void)
{
    if ((DWT_CTRL & DWT_CTRL_CYCCNTENA) != 0U) {
        return;
    }
    DEMCR      |= DEMCR_TRCENA;         /* DWT 的使能总闸 */
    DWT_CYCCNT  = 0U;
    DWT_CTRL   |= DWT_CTRL_CYCCNTENA;
}

void bsl_time_init(void)
{
    cyccnt_start();

    /* SysTick 只当参考计数器，不开 TICKINT：时基不靠它推进，
     * 开了中断反而在 boot 里白白压 1 kHz 中断。 */
    SYST_RVR = (uint32_t)BSL_CYC_PER_MS - 1U;
    SYST_CVR = 0U;
    SYST_CSR = SYST_CSR_CLKSOURCE | SYST_CSR_ENABLE;

    /* 复位后 PRIMASK=0，但热跳转/调试器可能把它带成 1。
     * boot 是此刻唯一的主人，先把中断放开，别让状态从上一次运行继承下来。 */
    __asm volatile ("cpsie i" ::: "memory");
}

void SysTick_Handler(void)
{
    /* 时基在 CYCCNT 上推进；保留中断入口，避免向量表指向未定义符号。 */
}

uint32_t bsl_time_ms(void)
{
    cyccnt_start();                     /* 兜底：没走 init 也能算，不至于死等 */
    return DWT_CYCCNT / (uint32_t)BSL_CYC_PER_MS;
}

void bsl_time_delay_ms(uint32_t ms)
{
    const uint32_t start = bsl_time_ms();

    /* 无符号差值天然处理 CYCCNT 回绕（16 MHz 下约 268 s 一圈，
     * 本工程最长等待是 YMODEM 的 60 s 起始超时）。 */
    while ((bsl_time_ms() - start) < ms) {
        /* 空转等待 */
    }
}
