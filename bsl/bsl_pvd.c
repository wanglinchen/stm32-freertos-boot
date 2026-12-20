/**
 * @file    bsl_pvd.c
 */
#include "bsl_pvd.h"
#include "stm32f4_regs.h"

/* PLS 编码到阈值电压的换算：2.2 V + 100 mV * pls（RM0090 表 24）。 */
#define PVD_MV_BASE 2200U
#define PVD_MV_STEP 100U

void bsl_pvd_init(void)
{
    RCC_APB1ENR |= RCC_APB1ENR_PWREN;
    (void)REG32(PWR_BASE);               /* 读一次，吃掉时钟开启后的首次空访问 */

    uint32_t cr = PWR_CR;
    cr &= ~PWR_CR_PLS_MASK;
    cr |= ((uint32_t)BSL_PVD_PLS_2V7 << PWR_CR_PLS_POS);
    cr |= PWR_CR_PVDE;
    PWR_CR = cr;

    /* 数据手册给 PVD 启动时间 1 us 级；16 MHz 下这点空转足够。 */
    for (volatile uint32_t i = 0U; i < 64U; i++) {
        /* 等 PVD 输出稳定 */
    }
}

int bsl_pvd_enabled(void)
{
    return ((PWR_CR & PWR_CR_PVDE) != 0U) ? 1 : 0;
}

int bsl_pvd_ok(void)
{
    if (bsl_pvd_enabled() == 0) {
        return 1;                        /* 没开就当成"不设闸门"，宁可擦写也别卡死启动 */
    }
    return ((PWR_CSR & PWR_CSR_PVDO) == 0U) ? 1 : 0;
}

uint32_t bsl_pvd_mv(void)
{
    const uint32_t pls = (PWR_CR & PWR_CR_PLS_MASK) >> PWR_CR_PLS_POS;
    return PVD_MV_BASE + (PVD_MV_STEP * pls);
}
