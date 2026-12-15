/**
 * @file    bsl_time.h
 * @brief   SysTick 1 ms 时基。
 */
#ifndef BSL_TIME_H
#define BSL_TIME_H

#include <stdint.h>

/** 初始化 SysTick 为 1 ms 中断；调用前需保证系统时钟已配好。 */
void bsl_time_init(void);

/** 上电以来的毫秒数（32 位，约 49.7 天回绕，做差值比较不受影响）。 */
uint32_t bsl_time_ms(void);

/** 忙等延时。 */
void bsl_time_delay_ms(uint32_t ms);

#endif /* BSL_TIME_H */
