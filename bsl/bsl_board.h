/**
 * @file    bsl_board.h
 * @brief   板级配置与初始化。
 *
 * 换板子时只需要改这里的引脚映射与有效电平，其余代码不用动。
 */
#ifndef BSL_BOARD_H
#define BSL_BOARD_H

#include <stdint.h>
#include "stm32f4_regs.h"

/* ----------------------------------------------------------- LED 引脚映射
 * 默认值：PB0 = 蓝灯，PB1 = 绿灯，高电平点亮。
 * 注意：这两个默认值是给"引脚可自由分配"的板子用的占位配置，
 *       必须按你手上的原理图改成实际引脚。
 */
#define BSL_LED_BLUE_GPIO   GPIOB
#define BSL_LED_BLUE_PIN    0U
#define BSL_LED_GREEN_GPIO  GPIOB
#define BSL_LED_GREEN_PIN   1U

/* 1 = 高电平点亮，0 = 低电平点亮（共阳/灌电流接法） */
#define BSL_LED_ACTIVE_HIGH 1

/* --------------------------------------------------------------- 日志串口
 * USART1：TX = PA9，RX = PA10，115200 8N1
 */
#define BSL_LOG_USART       USART1
#define BSL_LOG_GPIO        GPIOA
#define BSL_LOG_TX_PIN      9U
#define BSL_LOG_RX_PIN      10U
#define BSL_LOG_AF          7U
#define BSL_LOG_BAUD        115200U

/** 系统主频：HSI 16 MHz，不依赖外部晶振。 */
#define BSL_SYSCLK_HZ       16000000UL

/** 板级初始化：时钟 -> SysTick -> GPIO/LED -> 串口。 */
void bsl_board_init(void);

#endif /* BSL_BOARD_H */
