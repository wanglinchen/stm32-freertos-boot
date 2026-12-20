/**
 * @file    bsl_buzzer.c
 * @brief   蜂鸣器（boot 阶段异常提示）。
 *
 * 对应需求 REQ-LED-001 的 R-LED-15 / R-LED-16：
 *   - 每秒 1 声，每声鸣响 100 ms（周期 1000 ms）；
 *   - 除 boot 异常外全程静音。
 *
 * 为什么只有 GPIO 开关、没有载波：
 *   本板蜂鸣器是**有源**器件（自带振荡），挂在 PI11 经 Q2 三极管驱动，
 *   高电平响。参考工程的 bsl_beep.c / fml_beep.c 同样只做"开关 + 短鸣"，
 *   不产生载波；PI11 在 F429 上也没有定时器复用功能。
 *   音量由器件灵敏度与基极 10K 限流决定，软件层面唯一能做的"压音量"是
 *   把鸣响时间取短（100 ms），而不是调占空比。
 */
#include "bsl_buzzer.h"
#include "bsl_board.h"
#include "bsl_time.h"

/* 参数越界在编译期就报红（断言消息保持 ASCII，便于门禁/日志检索）。 */
_Static_assert(BSL_BUZZER_ON_MS < BSL_BUZZER_PERIOD_MS,
               "beep-on must be shorter than the 1 s period");
_Static_assert(BSL_BUZZER_ON_MS >= 20U,
               "beep-on below 20 ms is inaudible");

static uint32_t s_anchor;   /* 本轮鸣叫周期的起点（ms） */
static int      s_started;

static inline void beep_pin(int on)
{
#if BSL_BUZZER_ACTIVE_HIGH
    const int level = on ? 1 : 0;
#else
    const int level = on ? 0 : 1;
#endif
    if (level) {
        BSL_BUZZER_GPIO->BSRR = (1UL << BSL_BUZZER_PIN);
    } else {
        BSL_BUZZER_GPIO->BSRR = (1UL << (BSL_BUZZER_PIN + 16U));
    }
}

void bsl_buzzer_init(void)
{
    /* 先把"不响"电平写出去再切成输出：R-HW-6 要求上电到初始化之间不得长鸣，
     * 不把"原理图上 R26 有 10K 下拉"当成固件的前提。 */
    RCC_AHB1ENR |= RCC_AHB1ENR_GPIOIEN;
    (void)RCC_AHB1ENR;
    beep_pin(0);

    BSL_BUZZER_GPIO->MODER = (BSL_BUZZER_GPIO->MODER & ~(0x3UL << (BSL_BUZZER_PIN * 2U))) |
                             (GPIO_MODE_OUTPUT << (BSL_BUZZER_PIN * 2U));
    BSL_BUZZER_GPIO->OTYPER &= ~(1UL << BSL_BUZZER_PIN);
    BSL_BUZZER_GPIO->OSPEEDR = (BSL_BUZZER_GPIO->OSPEEDR & ~(0x3UL << (BSL_BUZZER_PIN * 2U))) |
                               (GPIO_SPEED_LOW << (BSL_BUZZER_PIN * 2U));
    BSL_BUZZER_GPIO->PUPDR &= ~(0x3UL << (BSL_BUZZER_PIN * 2U));
    beep_pin(0);

    s_started = 0;
    s_anchor = 0U;
}

void bsl_buzzer_set(int on)
{
    beep_pin(on);
}

void bsl_buzzer_alert_poll(void)
{
    const uint32_t now = bsl_time_ms();

    if (!s_started) {
        s_started = 1;
        s_anchor = now;       /* 第一声立即响，与红灯同步（R-LED-15） */
    }
    if ((uint32_t)(now - s_anchor) >= BSL_BUZZER_PERIOD_MS) {
        s_anchor += BSL_BUZZER_PERIOD_MS;
        if ((uint32_t)(now - s_anchor) >= BSL_BUZZER_PERIOD_MS) {
            s_anchor = now;   /* 落后超过一个周期就重新对齐，不补响 */
        }
    }

    /* 非阻塞：每个周期前 100 ms 拉高，其余时间拉低。调用方在驻留环里反复调即可。 */
    beep_pin(((uint32_t)(now - s_anchor) < BSL_BUZZER_ON_MS) ? 1 : 0);
}
