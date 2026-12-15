/**
 * @file    bsl_board.c
 */
#include "bsl_board.h"
#include "bsl_led.h"
#include "bsl_time.h"
#include "bsl_uart.h"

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
    bsl_led_init();
    bsl_uart_init();
}
