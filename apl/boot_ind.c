/**
 * @file    boot_ind.c
 * @brief   灯语实现：只依赖 bsl_led / bsl_time，不碰任何业务状态。
 */
#include "boot_ind.h"

#include "bsl_led.h"
#include "bsl_time.h"

#define IND_BLINK_HALF_MS   500U   /* 半周期 500 ms -> 1 Hz */
#define IND_GREEN_SHOW_MS   300U   /* 跳转前让绿灯亮一下，肉眼可见 */

static uint32_t s_last_toggle;

/* 到点翻转一次蓝灯；由 boot_ind_blink 反复调用维持节奏 */
static void ind_poll(void)
{
    const uint32_t now = bsl_time_ms();
    if ((uint32_t)(now - s_last_toggle) >= IND_BLINK_HALF_MS) {
        s_last_toggle = now;
        bsl_led_toggle(BSL_LED_BLUE);
    }
}

void boot_ind_blink(uint32_t ms)
{
    const uint32_t start = bsl_time_ms();
    s_last_toggle = start;
    while ((uint32_t)(bsl_time_ms() - start) < ms) {
        ind_poll();
    }
}

void boot_ind_off(void)
{
    bsl_led_all_off();
}

void boot_ind_transfer(void)
{
    bsl_led_all_off();            /* 传输期间蓝灯常亮，与串口/USB/SD 三通道同一灯语 */
    bsl_led_set(BSL_LED_BLUE, 1);
}

void boot_ind_green(uint32_t ms)
{
    bsl_led_all_off();            /* 先全灭：上一步可能留着红灯，只灭蓝灯会红绿同亮 */
    bsl_led_set(BSL_LED_GREEN, 1);
    if (ms != 0U) {
        bsl_time_delay_ms(ms);
    }
}

void boot_ind_red(void)
{
    bsl_led_all_off();
    bsl_led_set(BSL_LED_RED, 1);
}
