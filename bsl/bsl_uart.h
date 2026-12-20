/**
 * @file    bsl_uart.h
 * @brief   两根串口：USART1 = 控制台/日志（只出日志、只收命令），
 *          USART3 = 升级数据口（YMODEM / SD 预置包）。
 *
 * 两组函数一一对应，区别只在挂哪个外设。日志永远走 bsl_uart_*，
 * 升级字节流永远走 bsl_uart_up_*——不要把升级数据塞进日志口。
 */
#ifndef BSL_UART_H
#define BSL_UART_H

#include <stdint.h>

/* -------------------------------------------------------------- 控制台口 */

/** 控制台（USART1 @115200 8N1）初始化。 */
void bsl_uart_init(void);

/** 发送一个字节。 */
void bsl_uart_putc(char c);

/** 发送以 '\0' 结尾的字符串。 */
void bsl_uart_puts(const char *s);

/** 打印 32 位无符号数（十进制）。 */
void bsl_uart_putu(uint32_t v);

/** 打印十六进制（固定 8 位，带 0x 前缀）。 */
void bsl_uart_puthex(uint32_t v);

/**
 * @brief 从控制台收一个字节，最多等 timeout_ms。
 * @return 0..255；-1 = 超时
 *
 * 顺带清掉 ORE/FE/NE/PE：只要有一次溢出没清，后面所有字节都会错位。
 */
int bsl_uart_getc(uint32_t timeout_ms);

/** 丢弃控制台接收缓冲里的残留字节。 */
void bsl_uart_rx_flush(void);

/* ------------------------------------------------------------ 升级数据口 */

/** 升级口（USART3 @115200 8N1）初始化。控制台初始化之后调用。 */
void bsl_uart_up_init(void);

/** 往升级口发一个字节（YMODEM 的 'C'/ACK/NAK 走这里）。 */
void bsl_uart_up_putc(char c);

/** 从升级口收一个字节，最多等 timeout_ms；-1 = 超时。 */
int bsl_uart_up_getc(uint32_t timeout_ms);

/** 丢弃升级口接收缓冲里的残留字节（进 YMODEM / 收包前清一遍）。 */
void bsl_uart_up_rx_flush(void);

#endif /* BSL_UART_H */
