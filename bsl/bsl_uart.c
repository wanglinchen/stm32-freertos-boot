/**
 * @file    bsl_uart.c
 * @brief   两根串口：USART1 = 控制台/日志，USART3 = 升级数据口。
 *
 * 两口的收发逻辑完全一致，所以内部只写一套以 uart_port_t 为参数的实现，
 * 对外给出 bsl_uart_*（控制台）与 bsl_uart_up_*（升级口）两组薄封装。
 * 为什么分开：调试时人盯着日志口，升级时的数据流会把日志挤爆；拆成两根口，
 * 日志始终干净，升级口可以独立复位/重连而不影响观察。
 */
#include "bsl_uart.h"
#include "bsl_board.h"
#include "bsl_time.h"

typedef struct {
    usart_regs_t *usart;
    gpio_regs_t  *gpio;
    uint8_t       tx_pin;
    uint8_t       rx_pin;
    uint8_t       af;
} uart_port_t;

static const uart_port_t s_con = {
    BSL_LOG_USART, BSL_LOG_GPIO, BSL_LOG_TX_PIN, BSL_LOG_RX_PIN, BSL_LOG_AF
};

static const uart_port_t s_up = {
    BSL_UP_USART, BSL_UP_GPIO, BSL_UP_TX_PIN, BSL_UP_RX_PIN, BSL_UP_AF
};

static inline void gpio_config_af(gpio_regs_t *port, uint8_t pin, uint8_t af)
{
    port->MODER = (port->MODER & ~(0x3UL << (pin * 2U))) | (GPIO_MODE_AF << (pin * 2U));
    port->OTYPER &= ~(1UL << pin);
    port->OSPEEDR = (port->OSPEEDR & ~(0x3UL << (pin * 2U))) | (GPIO_SPEED_HIGH << (pin * 2U));
    port->PUPDR = (port->PUPDR & ~(0x3UL << (pin * 2U))) | (GPIO_PULL_UP << (pin * 2U));
    const uint32_t idx = (pin < 8U) ? 0U : 1U;
    const uint32_t shift = (pin % 8U) * 4U;
    port->AFR[idx] = (port->AFR[idx] & ~(0xFUL << shift)) | ((uint32_t)af << shift);
}

static void port_init(const uart_port_t *p)
{
    gpio_config_af(p->gpio, p->tx_pin, p->af);
    gpio_config_af(p->gpio, p->rx_pin, p->af);

    p->usart->CR1 = 0U;
    p->usart->BRR = (BSL_SYSCLK_HZ + (BSL_LOG_BAUD / 2U)) / BSL_LOG_BAUD;
    p->usart->CR2 = 0U;
    p->usart->CR3 = 0U;
    p->usart->CR1 = USART_CR1_TE | USART_CR1_RE | USART_CR1_UE;
}

static void port_putc(const uart_port_t *p, char c)
{
    while ((p->usart->SR & USART_SR_TXE) == 0U) {
        /* 等发送缓冲空 */
    }
    p->usart->DR = (uint32_t)(uint8_t)c;
}

static int port_getc(const uart_port_t *p, uint32_t timeout_ms)
{
    const uint32_t start = bsl_time_ms();

    for (;;) {
        const uint32_t sr = p->usart->SR;

        if ((sr & USART_SR_RXNE) != 0U) {
            return (int)(p->usart->DR & 0xFFU);
        }
        /* 错误标志必须读 SR 再读 DR 才会清；不清的话下一块一定错位 */
        if ((sr & (USART_SR_ORE | USART_SR_FE | USART_SR_NF | USART_SR_PE)) != 0U) {
            (void)p->usart->DR;
            continue;
        }
        if ((uint32_t)(bsl_time_ms() - start) >= timeout_ms) {
            return -1;
        }
    }
}

static void port_flush(const uart_port_t *p)
{
    while ((p->usart->SR & USART_SR_RXNE) != 0U) {
        (void)p->usart->DR;
    }
}

/* -------------------------------------------------------------- 控制台口 */

void bsl_uart_init(void)
{
    RCC_APB2ENR |= RCC_APB2ENR_USART1EN;
    port_init(&s_con);
}

void bsl_uart_putc(char c)
{
    port_putc(&s_con, c);
}

void bsl_uart_puts(const char *s)
{
    while (*s != '\0') {
        port_putc(&s_con, *s++);
    }
}

void bsl_uart_putu(uint32_t v)
{
    char buf[11];
    uint32_t i = 0U;
    if (v == 0U) {
        port_putc(&s_con, '0');
        return;
    }
    while (v > 0U && i < sizeof(buf)) {
        buf[i++] = (char)('0' + (v % 10U));
        v /= 10U;
    }
    while (i > 0U) {
        port_putc(&s_con, buf[--i]);
    }
}

void bsl_uart_puthex(uint32_t v)
{
    static const char k_hex[] = "0123456789ABCDEF";
    bsl_uart_puts("0x");
    for (int shift = 28; shift >= 0; shift -= 4) {
        port_putc(&s_con, k_hex[(v >> (uint32_t)shift) & 0xFU]);
    }
}

int bsl_uart_getc(uint32_t timeout_ms)
{
    return port_getc(&s_con, timeout_ms);
}

void bsl_uart_rx_flush(void)
{
    port_flush(&s_con);
}

/* ------------------------------------------------------------ 升级数据口 */

void bsl_uart_up_init(void)
{
    /* USART3 挂在 APB1；GPIOC 在 bsl_board 的时钟初始化里已经开过，
     * 这里再补一次，防止有人裁剪 clock_init 时把 C 口删掉 */
    RCC_APB1ENR |= RCC_APB1ENR_USART3EN;
    RCC_AHB1ENR |= RCC_AHB1ENR_GPIOCEN;
    port_init(&s_up);
}

void bsl_uart_up_putc(char c)
{
    port_putc(&s_up, c);
}

int bsl_uart_up_getc(uint32_t timeout_ms)
{
    return port_getc(&s_up, timeout_ms);
}

void bsl_uart_up_rx_flush(void)
{
    port_flush(&s_up);
}
