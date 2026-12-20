/**
 * @file    bsl_led.c
 */
#include "bsl_led.h"
#include "bsl_board.h"

typedef struct {
    gpio_regs_t *port;
    uint8_t      pin;
} led_map_t;

static const led_map_t k_led_map[BSL_LED_COUNT] = {
    { BSL_LED_BLUE_GPIO,  BSL_LED_BLUE_PIN  },
    { BSL_LED_GREEN_GPIO, BSL_LED_GREEN_PIN },
    { BSL_LED_RED_GPIO,   BSL_LED_RED_PIN   },
};

static inline void gpio_config_output(gpio_regs_t *port, uint8_t pin)
{
    port->MODER = (port->MODER & ~(0x3UL << (pin * 2U))) | (GPIO_MODE_OUTPUT << (pin * 2U));
    port->OTYPER &= ~(1UL << pin);
    port->OSPEEDR = (port->OSPEEDR & ~(0x3UL << (pin * 2U))) | (GPIO_SPEED_LOW << (pin * 2U));
    port->PUPDR &= ~(0x3UL << (pin * 2U));
}

void bsl_led_init(void)
{
    for (uint32_t i = 0U; i < (uint32_t)BSL_LED_COUNT; i++) {
        gpio_config_output(k_led_map[i].port, k_led_map[i].pin);
    }
    bsl_led_all_off();
}

void bsl_led_set(bsl_led_t led, int on)
{
    if ((uint32_t)led >= (uint32_t)BSL_LED_COUNT) {
        return;
    }
    const led_map_t *m = &k_led_map[led];
#if BSL_LED_ACTIVE_HIGH
    const int level = on ? 1 : 0;
#else
    const int level = on ? 0 : 1;
#endif
    if (level) {
        m->port->BSRR = (1UL << m->pin);
    } else {
        m->port->BSRR = (1UL << (m->pin + 16U));
    }
}

void bsl_led_toggle(bsl_led_t led)
{
    if ((uint32_t)led >= (uint32_t)BSL_LED_COUNT) {
        return;
    }
    const led_map_t *m = &k_led_map[led];
    if ((m->port->ODR & (1UL << m->pin)) != 0U) {
        m->port->BSRR = (1UL << (m->pin + 16U));
    } else {
        m->port->BSRR = (1UL << m->pin);
    }
}

void bsl_led_all_off(void)
{
    for (uint32_t i = 0U; i < (uint32_t)BSL_LED_COUNT; i++) {
        bsl_led_set((bsl_led_t)i, 0);
    }
}
