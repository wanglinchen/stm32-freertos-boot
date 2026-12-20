/**
 * @file    bsl_pvd.h
 * @brief   可编程电压检测（PVD）：擦写 Flash 前的掉电闸门。
 *
 * 为什么需要：
 *   A/B 双槽 + btry 能兜住"镜像跑不起来"，但兜不住"擦写中途掉电"——
 *   一次掉电就会在目标槽留下半个镜像。PVD 在擦除/编程之前先看 VDD 是否
 *   高于阈值，低了就整段放弃，比写完再校验要早得多（校验只能发现坏，不能避免坏）。
 *
 * 阈值选择（RM0090 PLS 编码，PLS = 0…7 对应 2.2 V…2.9 V）：
 *   取 2.7 V。F429 内部 Flash 编程要求 VDD ≥ 1.8 V，取 2.7 V 是给
 *   "检测到掉电 → 停止擦写"留出足够的窗口，也避开 3.3 V 系统正常波动。
 */
#ifndef BSL_PVD_H
#define BSL_PVD_H

#include <stdint.h>

/** 阈值编码：101 = 2.7 V（见 stm32f4_regs.h 的 PWR_CR_PLS_*）。 */
#define BSL_PVD_PLS_2V7 5U

/** 打开 PWR 时钟并启用 PVD（幂等，可重复调用）。 */
void bsl_pvd_init(void);

/** PVD 是否已启用（未启用时 bsl_pvd_ok() 一律返回 1，不阻塞擦写）。 */
int bsl_pvd_enabled(void);

/**
 * @brief 电压是否足够继续擦写。
 * @return 1 = 可以继续（VDD 高于阈值或 PVD 未启用）；0 = 已掉到阈值以下
 */
int bsl_pvd_ok(void);

/** 当前阈值（毫伏），用于日志。 */
uint32_t bsl_pvd_mv(void);

#endif /* BSL_PVD_H */
