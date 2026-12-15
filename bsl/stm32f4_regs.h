/**
 * @file    stm32f4_regs.h
 * @brief   STM32F4 最小寄存器定义（只覆盖 bootloader 用到的外设）。
 *
 * 不依赖 CMSIS / HAL，避免额外下载与版本耦合；需要新的外设时在此追加。
 */
#ifndef STM32F4_REGS_H
#define STM32F4_REGS_H

#include <stdint.h>

#define REG32(addr) (*(volatile uint32_t *)(addr))

/* ------------------------------------------------------------------ RCC */
#define RCC_BASE        0x40023800UL
#define RCC_CR          REG32(RCC_BASE + 0x00U)
#define RCC_PLLCFGR     REG32(RCC_BASE + 0x04U)
#define RCC_CFGR        REG32(RCC_BASE + 0x08U)
#define RCC_CIR         REG32(RCC_BASE + 0x0CU)
#define RCC_AHB1RSTR    REG32(RCC_BASE + 0x10U)
#define RCC_APB2RSTR    REG32(RCC_BASE + 0x24U)
#define RCC_AHB1ENR     REG32(RCC_BASE + 0x30U)
#define RCC_APB1ENR     REG32(RCC_BASE + 0x40U)
#define RCC_APB2ENR     REG32(RCC_BASE + 0x44U)

#define RCC_CR_HSION        (1UL << 0)
#define RCC_CR_HSIRDY       (1UL << 1)
#define RCC_CFGR_SW_HSI     0x0UL
#define RCC_CFGR_SWS_MASK   (0x3UL << 2)
#define RCC_CFGR_SWS_HSI    (0x0UL << 2)
#define RCC_CFGR_PPRE1_DIV1 (0x0UL << 10)
#define RCC_CFGR_PPRE2_DIV1 (0x0UL << 13)

#define RCC_AHB1ENR_GPIOAEN (1UL << 0)
#define RCC_AHB1ENR_GPIOBEN (1UL << 1)
#define RCC_AHB1ENR_GPIOCEN (1UL << 2)
#define RCC_AHB1ENR_GPIODEN (1UL << 3)
#define RCC_AHB1ENR_GPIOEEN (1UL << 4)
#define RCC_AHB1ENR_GPIOFEN (1UL << 5)
#define RCC_AHB1ENR_GPIOGEN (1UL << 6)
#define RCC_AHB1ENR_GPIOHEN (1UL << 7)

#define RCC_APB2ENR_USART1EN (1UL << 4)
#define RCC_APB2ENR_SYSCFGEN (1UL << 14)

/* ---------------------------------------------------------------- FLASH */
#define FLASH_R_BASE    0x40023C00UL
#define FLASH_ACR       REG32(FLASH_R_BASE + 0x00U)
#define FLASH_KEYR      REG32(FLASH_R_BASE + 0x04U)
#define FLASH_OPTKEYR   REG32(FLASH_R_BASE + 0x08U)
#define FLASH_SR        REG32(FLASH_R_BASE + 0x0CU)
#define FLASH_CR        REG32(FLASH_R_BASE + 0x10U)

#define FLASH_KEY1      0x45670123UL
#define FLASH_KEY2      0xCDEF89ABUL

#define FLASH_SR_EOP        (1UL << 0)
#define FLASH_SR_OPERR      (1UL << 1)
#define FLASH_SR_WRPERR     (1UL << 4)
#define FLASH_SR_PGAERR     (1UL << 5)
#define FLASH_SR_PGPERR     (1UL << 6)
#define FLASH_SR_PGSERR     (1UL << 7)
#define FLASH_SR_BSY        (1UL << 16)
#define FLASH_SR_ERRORS     (FLASH_SR_OPERR | FLASH_SR_WRPERR | FLASH_SR_PGAERR | \
                             FLASH_SR_PGPERR | FLASH_SR_PGSERR)

#define FLASH_CR_PG         (1UL << 0)
#define FLASH_CR_SER        (1UL << 1)
#define FLASH_CR_SNB_POS    3U
#define FLASH_CR_SNB_MASK   (0xFUL << FLASH_CR_SNB_POS)
#define FLASH_CR_PSIZE_POS  8U
#define FLASH_CR_PSIZE_X8   (0x0UL << FLASH_CR_PSIZE_POS)
#define FLASH_CR_PSIZE_X16  (0x1UL << FLASH_CR_PSIZE_POS)
#define FLASH_CR_PSIZE_X32  (0x2UL << FLASH_CR_PSIZE_POS)
#define FLASH_CR_PSIZE_X64  (0x3UL << FLASH_CR_PSIZE_POS)
#define FLASH_CR_STRT       (1UL << 16)
#define FLASH_CR_LOCK       (1UL << 31)

/* ----------------------------------------------------------------- GPIO */
typedef struct {
    volatile uint32_t MODER;
    volatile uint32_t OTYPER;
    volatile uint32_t OSPEEDR;
    volatile uint32_t PUPDR;
    volatile uint32_t IDR;
    volatile uint32_t ODR;
    volatile uint32_t BSRR;
    volatile uint32_t LCKR;
    volatile uint32_t AFR[2];
} gpio_regs_t;

#define GPIOA ((gpio_regs_t *)0x40020000UL)
#define GPIOB ((gpio_regs_t *)0x40020400UL)
#define GPIOC ((gpio_regs_t *)0x40020800UL)
#define GPIOD ((gpio_regs_t *)0x40020C00UL)
#define GPIOE ((gpio_regs_t *)0x40021000UL)
#define GPIOF ((gpio_regs_t *)0x40021400UL)
#define GPIOG ((gpio_regs_t *)0x40021800UL)
#define GPIOH ((gpio_regs_t *)0x40021C00UL)

#define GPIO_MODE_INPUT     0x0U
#define GPIO_MODE_OUTPUT    0x1U
#define GPIO_MODE_AF        0x2U
#define GPIO_MODE_ANALOG    0x3U

#define GPIO_OTYPE_PP       0x0U
#define GPIO_OTYPE_OD       0x1U

#define GPIO_SPEED_LOW      0x0U
#define GPIO_SPEED_MEDIUM   0x1U
#define GPIO_SPEED_HIGH     0x2U
#define GPIO_SPEED_VHIGH    0x3U

#define GPIO_PULL_NONE      0x0U
#define GPIO_PULL_UP        0x1U
#define GPIO_PULL_DOWN      0x2U

/* ---------------------------------------------------------------- USART */
typedef struct {
    volatile uint32_t SR;
    volatile uint32_t DR;
    volatile uint32_t BRR;
    volatile uint32_t CR1;
    volatile uint32_t CR2;
    volatile uint32_t CR3;
    volatile uint32_t GTPR;
} usart_regs_t;

#define USART1 ((usart_regs_t *)0x40011000UL)
#define USART2 ((usart_regs_t *)0x40004400UL)
#define USART3 ((usart_regs_t *)0x40004800UL)

#define USART_SR_PE     (1UL << 0)
#define USART_SR_FE     (1UL << 1)
#define USART_SR_NF     (1UL << 2)
#define USART_SR_ORE    (1UL << 3)
#define USART_SR_RXNE   (1UL << 5)
#define USART_SR_TC     (1UL << 6)
#define USART_SR_TXE    (1UL << 7)

#define USART_CR1_RE    (1UL << 2)
#define USART_CR1_TE    (1UL << 3)
#define USART_CR1_UE    (1UL << 13)

/* ------------------------------------------------------- SYSTICK / 内核 */
#define SYSTICK_BASE    0xE000E010UL
#define SYST_CSR        REG32(SYSTICK_BASE + 0x00U)
#define SYST_RVR        REG32(SYSTICK_BASE + 0x04U)
#define SYST_CVR        REG32(SYSTICK_BASE + 0x08U)

#define SYST_CSR_ENABLE     (1UL << 0)
#define SYST_CSR_TICKINT    (1UL << 1)
#define SYST_CSR_CLKSOURCE  (1UL << 2)

#define SCB_VTOR        REG32(0xE000ED08UL)
#define SCB_AIRCR       REG32(0xE000ED0CUL)

static inline void cpu_disable_irq(void) { __asm volatile ("cpsid i" ::: "memory"); }
static inline void cpu_enable_irq(void)  { __asm volatile ("cpsie i" ::: "memory"); }
static inline void cpu_dsb(void)         { __asm volatile ("dsb 0xF" ::: "memory"); }
static inline void cpu_isb(void)         { __asm volatile ("isb 0xF" ::: "memory"); }

#endif /* STM32F4_REGS_H */
