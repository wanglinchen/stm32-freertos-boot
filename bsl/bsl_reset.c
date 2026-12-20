/**
 * @file    bsl_reset.c
 * @brief   复位源识别（RCC_CSR）实现。
 */
#include "bsl_reset.h"
#include "stm32f4_regs.h"

uint32_t bsl_reset_flags(void)
{
    return RCC_CSR & BSL_RSTF_ALL;
}

const char *bsl_reset_flags_str(uint32_t flags)
{
    static const struct {
        uint32_t    bit;
        const char *name;
    } tab[] = {
        { BSL_RSTF_POR,  "por"  },
        { BSL_RSTF_BOR,  "bor"  },
        { BSL_RSTF_PIN,  "pin"  },
        { BSL_RSTF_IWDG, "iwdg" },
        { BSL_RSTF_WWDG, "wwdg" },
        { BSL_RSTF_SFT,  "sft"  },
        { BSL_RSTF_LPWR, "lpwr" },
    };
    static char buf[40];
    uint32_t n = 0;
    uint32_t i;

    for (i = 0U; i < sizeof(tab) / sizeof(tab[0]); ++i) {
        if ((flags & tab[i].bit) == 0U) {
            continue;
        }
        const char *s = tab[i].name;
        while (*s != '\0' && n < (sizeof(buf) - 2U)) {
            buf[n++] = *s++;
        }
        if (n < (sizeof(buf) - 1U)) {
            buf[n++] = '|';
        }
    }

    if (n == 0U) {
        return "none";
    }
    buf[n - 1U] = '\0';     /* 去掉末尾的 '|' */
    return buf;
}

int bsl_reset_is_watchdog(uint32_t flags)
{
    return ((flags & (BSL_RSTF_IWDG | BSL_RSTF_WWDG)) != 0U) ? 1 : 0;
}

int bsl_reset_is_power_on(uint32_t flags)
{
    return ((flags & (BSL_RSTF_POR | BSL_RSTF_BOR)) != 0U) ? 1 : 0;
}

void bsl_reset_flags_clear(void)
{
    RCC_CSR |= RCC_CSR_RMVF;
    RCC_CSR &= ~RCC_CSR_RMVF;
}

void bsl_reset_system(void)
{
    /* VECTKEY = 0x05FA，SYSRESETREQ = bit2 */
    SCB_AIRCR = (0x05FAUL << 16) | (1UL << 2);
    __asm volatile ("dsb 0xF" ::: "memory");
    /* 复位请求已发出；真复位前不返回，防止调用方继续跑 */
    for (;;) {
    }
}
