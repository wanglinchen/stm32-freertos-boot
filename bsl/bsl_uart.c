/**
 * @file    bsl_uart.c
 */
#include "bsl_uart.h"
#include "bsl_board.h"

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

void bsl_uart_init(void)
{
    RCC_APB2ENR |= RCC_APB2ENR_USART1EN;

    gpio_config_af(BSL_LOG_GPIO, BSL_LOG_TX_PIN, BSL_LOG_AF);
    gpio_config_af(BSL_LOG_GPIO, BSL_LOG_RX_PIN, BSL_LOG_AF);

    BSL_LOG_USART->CR1 = 0U;
    BSL_LOG_USART->BRR = (BSL_SYSCLK_HZ + (BSL_LOG_BAUD / 2U)) / BSL_LOG_BAUD;
    BSL_LOG_USART->CR2 = 0U;
    BSL_LOG_USART->CR3 = 0U;
    BSL_LOG_USART->CR1 = USART_CR1_TE | USART_CR1_RE | USART_CR1_UE;
}

void bsl_uart_putc(char c)
{
    while ((BSL_LOG_USART->SR & USART_SR_TXE) == 0U) {
        /* 等发送缓冲空 */
    }
    BSL_LOG_USART->DR = (uint32_t)(uint8_t)c;
}

void bsl_uart_puts(const char *s)
{
    while (*s != '\0') {
        bsl_uart_putc(*s++);
    }
}

void bsl_uart_putu(uint32_t v)
{
    char buf[11];
    uint32_t i = 0U;
    if (v == 0U) {
        bsl_uart_putc('0');
        return;
    }
    while (v > 0U && i < sizeof(buf)) {
        buf[i++] = (char)('0' + (v % 10U));
        v /= 10U;
    }
    while (i > 0U) {
        bsl_uart_putc(buf[--i]);
    }
}

void bsl_uart_puthex(uint32_t v)
{
    static const char k_hex[] = "0123456789ABCDEF";
    bsl_uart_puts("0x");
    for (int shift = 28; shift >= 0; shift -= 4) {
        bsl_uart_putc(k_hex[(v >> (uint32_t)shift) & 0xFU]);
    }
}
