/**
 * @file    bsl_led.h
 * @brief   指示灯驱动（蓝 / 绿 / 红）。
 *
 * REQ-LED-001 v1.3：红灯只用于异常，正常流程任何阶段都不得点亮。
 */
#ifndef BSL_LED_H
#define BSL_LED_H

#include <stdint.h>

typedef enum {
    BSL_LED_BLUE = 0,
    BSL_LED_GREEN,
    BSL_LED_RED,
    BSL_LED_COUNT
} bsl_led_t;

/** 把 LED 引脚配成推挽输出并全部熄灭。 */
void bsl_led_init(void);

/** 点亮 / 熄灭单颗灯，内部已处理有效电平。 */
void bsl_led_set(bsl_led_t led, int on);

/** 翻转单颗灯。 */
void bsl_led_toggle(bsl_led_t led);

/** 全部熄灭。 */
void bsl_led_all_off(void);

#endif /* BSL_LED_H */
