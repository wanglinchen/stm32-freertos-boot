/**
 * @file    bsl_uart.h
 * @brief   调试串口（USART1 @115200 8N1），阻塞发送。
 */
#ifndef BSL_UART_H
#define BSL_UART_H

#include <stdint.h>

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
 * @brief 收一个字节，最多等 timeout_ms。
 * @return 0..255；-1 = 超时
 *
 * 顺带清掉 ORE/FE/NE/PE：YMODEM 传输中只要有一次溢出没清，后面所有块都会错位。
 */
int bsl_uart_getc(uint32_t timeout_ms);

/** 丢弃接收缓冲里的残留字节（进入 YMODEM 前清一遍）。 */
void bsl_uart_rx_flush(void);

#endif /* BSL_UART_H */
