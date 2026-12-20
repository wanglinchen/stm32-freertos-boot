/**
 * @file    bsl_reset.h
 * @brief   复位源识别（RCC_CSR），供 boot 判断"这次为什么起来"。
 *
 * 为什么要它：A/B 双槽的 btry 回滚把"启动失败"折算成计数，如果分不清
 * "看门狗复位"和"用户手按复位"，手按三次就会被误判成坏镜像而回滚。
 * boot 启动时读一次、打印一次、清一次，app 之后读到的就是干净状态。
 */
#ifndef BSL_RESET_H
#define BSL_RESET_H

#include <stdint.h>

/** RCC_CSR 复位标志位（与寄存器定义同值，供调用方拼掩码）。 */
#define BSL_RSTF_LPWR   (1UL << 31) /* 低功耗域退出复位 */
#define BSL_RSTF_WWDG   (1UL << 30) /* 窗口看门狗 */
#define BSL_RSTF_IWDG   (1UL << 29) /* 独立看门狗 */
#define BSL_RSTF_SFT    (1UL << 28) /* 软件复位（NVIC_SystemReset） */
#define BSL_RSTF_POR    (1UL << 27) /* 上电/掉电复位 */
#define BSL_RSTF_PIN    (1UL << 26) /* NRST 引脚复位 */
#define BSL_RSTF_BOR    (1UL << 25) /* 欠压复位 */

#define BSL_RSTF_ALL (BSL_RSTF_LPWR | BSL_RSTF_WWDG | BSL_RSTF_IWDG | \
                      BSL_RSTF_SFT | BSL_RSTF_POR | BSL_RSTF_PIN | BSL_RSTF_BOR)

/** 读当前复位标志（不清除）。多个标志可能同时置位（如 POR 之后又 PIN）。 */
uint32_t bsl_reset_flags(void);

/**
 * @brief 把标志翻译成短串，如 "por|pin"、"iwdg"、"none"。
 * @note  返回指向内部静态缓冲的指针，不可重入，下次调用即失效。
 */
const char *bsl_reset_flags_str(uint32_t flags);

/** 是否属于看门狗复位（IWDG 或 WWDG）。 */
int bsl_reset_is_watchdog(uint32_t flags);

/** 是否属于"上电类"复位（POR / BOR），用来区分真实冷启动。 */
int bsl_reset_is_power_on(uint32_t flags);

/** 清全部复位标志（写 RMVF），避免 app 把 boot 时期的旧标志当成自己的。 */
void bsl_reset_flags_clear(void);

/**
 * @brief 软件复位整片（写完升级后让新镜像自己起来）。
 *
 * 用 AIRCR 的 SYSRESETREQ，而不是跳转：复位会把外设、时钟、RAM 全清干净，
 * 也就不存在"boot 的 Flash 解锁状态/栈残值污染新镜像"的问题。
 */
void bsl_reset_system(void) __attribute__((noreturn));

#endif /* BSL_RESET_H */
