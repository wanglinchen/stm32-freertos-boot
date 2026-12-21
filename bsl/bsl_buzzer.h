/**
 * @file    bsl_buzzer.h
 * @brief   蜂鸣器驱动（boot 阶段异常提示，REQ-LED-001 v1.4 / R-LED-15、R-LED-16）。
 */
#ifndef BSL_BUZZER_H
#define BSL_BUZZER_H

#include <stdint.h>

/** 每声鸣响时长（ms）与节拍周期（ms）：1 Hz、100 ms/声。 */
#define BSL_BUZZER_ON_MS      100U
#define BSL_BUZZER_PERIOD_MS  1000U

/**
 * 故障报警的**最长**鸣叫时间（ms）。
 *
 * v1.9 明确约束：蜂鸣器任何情况下都不得长鸣。故障态只能"滴滴滴"一段时间，
 * 之后必须静音（红灯常亮 + 串口横幅继续指示），避免把人吵到拔电源。
 */
#ifndef BSL_BUZZER_ALARM_MAX_MS
#define BSL_BUZZER_ALARM_MAX_MS  30000U
#endif

/** 把蜂鸣器引脚配成输出并静音，同时初始化载波时基。由 bsl_board_init() 调用。 */
void bsl_buzzer_init(void);

/** 静态开关（不生成载波）。正常流程只用来确认静音。 */
void bsl_buzzer_set(int on);

/**
 * @brief 异常驻留环专用：维持"每秒 1 声、每声 100 ms"的鸣叫节拍。
 *
 * 非阻塞，在循环里反复调用即可；其它流程一律不得调用本函数（R-LED-16）。
 */
void bsl_buzzer_alert_poll(void);

#endif /* BSL_BUZZER_H */
