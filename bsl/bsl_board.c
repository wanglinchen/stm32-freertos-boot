/**
 * @file    bsl_board.c
 */
#include "bsl_board.h"
#include "bsl_buzzer.h"
#include "bsl_eeprom.h"
#include "bsl_led.h"
#include "bsl_pvd.h"
#include "bsl_sd.h"
#include "bsl_time.h"
#include "bsl_uart.h"
#include "bsl_usb.h"

static void clock_init(void)
{
    /* 默认就跑 HSI 16 MHz：不依赖外部晶振，任何板子都能起来 */
    RCC_CR |= RCC_CR_HSION;
    while ((RCC_CR & RCC_CR_HSIRDY) == 0U) {
        /* 等待 HSI 就绪 */
    }

    RCC_CFGR &= ~0x3UL;                 /* SW = HSI */
    RCC_CFGR &= ~(0x7UL << 10);         /* PPRE1 = /1 */
    RCC_CFGR &= ~(0x7UL << 13);         /* PPRE2 = /1 */
    while ((RCC_CFGR & RCC_CFGR_SWS_MASK) != RCC_CFGR_SWS_HSI) {
        /* 等待切换完成 */
    }

    RCC_AHB1ENR |= RCC_AHB1ENR_GPIOAEN | RCC_AHB1ENR_GPIOBEN |
                   RCC_AHB1ENR_GPIOCEN | RCC_AHB1ENR_GPIODEN |
                   RCC_AHB1ENR_GPIOEEN | RCC_AHB1ENR_GPIOFEN |
                   RCC_AHB1ENR_GPIOGEN | RCC_AHB1ENR_GPIOHEN;
}

void bsl_board_init(void)
{
    clock_init();
    bsl_time_init();
    bsl_pvd_init();      /* 掉电闸门先开：后面任何擦写都要查它 */
    bsl_led_init();
    bsl_buzzer_init();   /* R-HW-6：先把蜂鸣通道钉成静音，之后只允许 boot 异常态发音 */
    bsl_eeprom_init();   /* OTA 元数据 / panic 记录存储，器件不在也不影响启动 */
    bsl_uart_init();
    bsl_uart_up_init();  /* USART3 升级数据口；与日志口分居两根线，互不抢 */
}

/* 只开 PLL，不动 SW：SDIO 要 48 MHz，系统仍跑 HSI 16 MHz。
 * M=16 → PLL 输入 1 MHz；N=192 → VCO 192 MHz（100~432 合法）；
 * P=2 → 96 MHz（没人用）；Q=4 → 48 MHz（SDIO/USB 的硬性要求）。 */
void bsl_board_pll48_init(void)
{
    if ((RCC_CR & RCC_CR_PLLON) != 0U) {
        while ((RCC_CR & RCC_CR_PLLRDY) == 0U) {
            /* 已经在跑，只等就绪 */
        }
        return;
    }

    RCC_PLLCFGR = (16UL << RCC_PLLCFGR_PLLM_POS) |
                  (192UL << RCC_PLLCFGR_PLLN_POS) |
                  (0UL << RCC_PLLCFGR_PLLP_POS) |          /* P = 2 */
                  (4UL << RCC_PLLCFGR_PLLQ_POS) |
                  (0UL << 22);                             /* PLLSRC = HSI */

    RCC_CR |= RCC_CR_PLLON;
    while ((RCC_CR & RCC_CR_PLLRDY) == 0U) {
        /* 等 PLL 锁定 */
    }
}

/* 关掉 PLL48。
 * 为什么需要：SDIO 的内核时钟是 PLL48CK，boot 为了 SD 卡把 PLL 开起来了，
 * 但 PLL 不是"只影响 SDIO"——它把 RCC_PLLCFGR 改成了 M=16/N=192/Q=4，
 * 而直接 fml_jump_to_image() 跳进 app 时不会经过复位，app 看到的就不是
 * "复位默认的 RCC 状态"。规范做法是跳转前把自己打开的东西关上。 */
void bsl_board_pll48_off(void)
{
    if ((RCC_CR & RCC_CR_PLLON) == 0U) {
        return;
    }
    RCC_CR &= ~RCC_CR_PLLON;
    while ((RCC_CR & RCC_CR_PLLRDY) != 0U) {
        /* 等 PLL 停稳，别在切换过程中把控制权交出去 */
    }
    /* 故意不回写 RCC_PLLCFGR：PLL 已关，app 要自己的频率必须自己重配
     * （规范要求改 PLLCFGR 时 PLLON=0，app 一定会走那条路），
     * 而乱写这个寄存器容易碰掉"必须保持复位值"的保留位。 */
}

int bsl_board_key1_pressed(void)
{
    /* PA0：板上外部下拉，按下接 3V3（DTB `pressed-high` + `bias-disable`），
     * 所以这里配成纯输入、不开内部上/下拉，避免和外部下拉打架。 */
    BSL_KEY1_GPIO->MODER &= ~(0x3UL << (BSL_KEY1_PIN * 2U));      /* 输入 */
    BSL_KEY1_GPIO->PUPDR &= ~(0x3UL << (BSL_KEY1_PIN * 2U));      /* 不用内部上下拉 */

    const uint32_t level = (BSL_KEY1_GPIO->IDR >> BSL_KEY1_PIN) & 0x1UL;
    return (level != 0U) ? 1 : 0;
}

/* USB 全速要 48 MHz ±0.25%：HSI 的 ±1% 不够，必须用板上 25 MHz 晶振。
 * HSE 25 → M=25 得 1 MHz 参考 → N=192 得 VCO 192 MHz（100~432 合法）
 * → Q=4 得 48 MHz。P 位还按 2 摆着（VCO/P=96 MHz 的 SYSCLK 我们不切过去），
 * SW 位仍是 HSI，所以系统主频、UART 分频、SysTick 全都不动。 */
int bsl_board_usb48_init(void)
{
    const uint32_t t0 = bsl_time_ms();

    RCC_CR |= RCC_CR_HSEON;
    while ((RCC_CR & RCC_CR_HSERDY) == 0U) {
        if ((uint32_t)(bsl_time_ms() - t0) > 100U) {
            RCC_CR &= ~RCC_CR_HSEON;      /* 起不来就还回去，别留个空转的晶振 */
            return -1;
        }
    }

    /* 改 PLLCFGR 的前提是 PLLON = 0。SD 那条路可能已经用 HSI 把 PLL 开起来了，
     * 而 HSI 推出来的 48 MHz 对 USB 不够准——先关再按 HSE 重配。 */
    if ((RCC_CR & RCC_CR_PLLON) != 0U) {
        RCC_CR &= ~RCC_CR_PLLON;
        while ((RCC_CR & RCC_CR_PLLRDY) != 0U) {
            /* 等 PLL 停稳 */
        }
    }

    RCC_PLLCFGR = (25UL << RCC_PLLCFGR_PLLM_POS) |
                  (192UL << RCC_PLLCFGR_PLLN_POS) |
                  (0UL << RCC_PLLCFGR_PLLP_POS) |          /* P = 2 */
                  (4UL << RCC_PLLCFGR_PLLQ_POS) |
                  RCC_PLLCFGR_PLLSRC;                      /* 源 = HSE */

    RCC_CR |= RCC_CR_PLLON;
    while ((RCC_CR & RCC_CR_PLLRDY) == 0U) {
        if ((uint32_t)(bsl_time_ms() - t0) > 100U) {
            RCC_CR &= ~RCC_CR_PLLON;
            RCC_CR &= ~RCC_CR_HSEON;
            return -1;
        }
    }

    return 0;
}

void bsl_board_usb48_off(void)
{
    if ((RCC_CR & RCC_CR_PLLON) != 0U) {
        RCC_CR &= ~RCC_CR_PLLON;
        while ((RCC_CR & RCC_CR_PLLRDY) != 0U) {
            /* 等 PLL 停稳 */
        }
    }
    RCC_CR &= ~RCC_CR_HSEON;      /* 晶振也关掉：不留"开着的 HSE"给 app 猜 */
}

void bsl_board_release_all(void)
{
    bsl_buzzer_set(0);        /* 别把"正在响"的状态交给 app 继承 */
    bsl_usb_stop();           /* 停 CDC、关 OTGHS 时钟、还 PB14/15 与 PLL */
    bsl_sd_deinit();          /* 先停 SDIO 时钟，再关它依赖的 PLL */
    bsl_board_pll48_off();
}