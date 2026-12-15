/**
 * @file    bsl_time.c
 */
#include "bsl_time.h"
#include "bsl_board.h"

static volatile uint32_t s_ms;

void SysTick_Handler(void)
{
    s_ms++;
}

void bsl_time_init(void)
{
    SYST_RVR = (BSL_SYSCLK_HZ / 1000U) - 1U;
    SYST_CVR = 0U;
    SYST_CSR = SYST_CSR_CLKSOURCE | SYST_CSR_TICKINT | SYST_CSR_ENABLE;
}

uint32_t bsl_time_ms(void)
{
    return s_ms;
}

void bsl_time_delay_ms(uint32_t ms)
{
    const uint32_t start = bsl_time_ms();
    while ((bsl_time_ms() - start) < ms) {
        /* 空转等待 */
    }
}
