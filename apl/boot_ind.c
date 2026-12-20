/**
 * @file    boot_ind.c
 * @brief   灯语实现：只依赖 bsl_led / bsl_buzzer / bsl_time，不碰任何业务状态。
 *
 * 故障灯语（REQ-LED-001 v1.5，2026-12-20 定稿）：
 *   boot 阶段判失败 = **红灯 1 Hz 闪**，蜂鸣器与灯**同频**"滴"——每 1 s 周期里
 *   灯亮 500 ms，蜂鸣只在灯亮的前 100 ms 响，占空比 10%。
 *   这颗板子只有一颗 RGB 灯 + 有源蜂鸣器（自带振荡、软件只能开关），没有第二条
 *   音量通道，所以"别太吵"的唯一手段就是把"响的时长 / 周期"压到这个比例。
 */
#include "boot_ind.h"

#include "bsl_buzzer.h"
#include "bsl_led.h"
#include "bsl_time.h"

#define IND_BLINK_HALF_MS   500U   /* 半周期 500 ms -> 1 Hz */
#define IND_GREEN_SHOW_MS   300U   /* 跳转前让绿灯亮一下，肉眼可见 */

/* 故障驻留：灯 1 Hz，蜂鸣只在灯亮的开头响 BSL_BUZZER_ON_MS */
#define IND_FAULT_PERIOD_MS 1000U
#define IND_FAULT_ON_MS     500U

static uint32_t s_last_toggle;
static uint32_t s_fault_anchor;
static int      s_fault_on;        /* 1 = 故障驻留中，poll 才驱动灯与蜂鸣 */
static int      s_fault_mute;      /* 1 = 只闪灯不响（自动重试已放弃，等人工） */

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

void boot_ind_fault(void)
{
    bsl_led_all_off();
    s_fault_anchor = bsl_time_ms();
    s_fault_on     = 1;
    s_fault_mute   = 0;
    bsl_led_set(BSL_LED_RED, 1);
}

void boot_ind_fault_mute(void)
{
    s_fault_mute = 1;
    bsl_buzzer_set(0);
}

void boot_ind_fault_poll(void)
{
    if (s_fault_on == 0) {
        return;
    }
    const uint32_t ph = (uint32_t)(bsl_time_ms() - s_fault_anchor) % IND_FAULT_PERIOD_MS;

    bsl_led_set(BSL_LED_RED, (ph < IND_FAULT_ON_MS) ? 1 : 0);
    /* 只有声源和灯同一相位，"滴滴"才对得上闪 —— 且每周期只响 100 ms */
    bsl_buzzer_set(((s_fault_mute == 0) && (ph < BSL_BUZZER_ON_MS)) ? 1 : 0);
}

void boot_ind_fault_stop(void)
{
    s_fault_on = 0;
    bsl_buzzer_set(0);
    bsl_led_all_off();
    bsl_led_set(BSL_LED_RED, 1);   /* 驻留提示还在，但已经不吵了 */
}
