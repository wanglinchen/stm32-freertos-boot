/**
 * @file    bsl_wdt.h
 * @brief   故障态的 IWDG「一次性」启动：喂不喂都不管，到点复位。
 *
 * 为什么故障态要开看门狗：
 *   故障驻留环（两槽全坏 / runtime fault）不能让蜂鸣器无限叫，也不能让现场
 *   一直看到一块"活着但没用"的板子。统一定义成：
 *       故障 → 1 Hz 滴滴滴 → IWDG 到点复位 → 重新启动，再判一遍。
 *   复位后如果还是故障，就再来一轮；如果这次能起来，告警自然停止。
 *
 * 为什么只给故障态用：
 *   IWDG 由软件启动后**无法关闭**（只能复位），正常运行路径绝不能碰它，
 *   否则 boot 跳转后 runtime 必须接手喂狗，会把两个镜像的生命周期绑死。
 */
#ifndef BSL_WDT_H
#define BSL_WDT_H

#include <stdint.h>

/** 故障态看门狗超时：够听到 5~6 声「滴」，又不至于让现场干等。 */
#define BSL_WDT_FAULT_MS   6000U

/** 故障态宽限：这段时间内没有任何串口输入才真正启动 IWDG。 */
#define BSL_WDT_GRACE_MS   1500U

/**
 * @brief 启动 IWDG 并**不再刷新**，约 BSL_WDT_FAULT_MS 后复位。
 * @note  调用一次即可；重复调用无副作用（寄存器重新写一遍）。返回后照常
 *        跑蜂鸣/灯语循环，直到硬件复位把控制权拿走。
 */
void bsl_wdt_start_fault(void);

#endif /* BSL_WDT_H */
