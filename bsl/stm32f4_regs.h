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

/* ----------------------------------------------------------------- IWDG */
#define IWDG_BASE       0x40003000UL
#define IWDG_KR         REG32(IWDG_BASE + 0x00U)
#define IWDG_PR         REG32(IWDG_BASE + 0x04U)
#define IWDG_RLR        REG32(IWDG_BASE + 0x08U)
#define IWDG_SR         REG32(IWDG_BASE + 0x0CU)
#define IWDG_KR_START_KEY   0xCCCCU
#define IWDG_KR_ACCESS_KEY  0x5555U
#define IWDG_KR_RELOAD_KEY  0xAAAAU
#define IWDG_SR_PVU     (1UL << 0)
#define IWDG_SR_RVU     (1UL << 1)

/* ------------------------------------------------------------------ RCC */
#define RCC_BASE        0x40023800UL
#define RCC_CR          REG32(RCC_BASE + 0x00U)
#define RCC_PLLCFGR     REG32(RCC_BASE + 0x04U)
#define RCC_CFGR        REG32(RCC_BASE + 0x08U)
#define RCC_CIR         REG32(RCC_BASE + 0x0CU)
#define RCC_AHB1RSTR    REG32(RCC_BASE + 0x10U)
#define RCC_APB2RSTR    REG32(RCC_BASE + 0x24U)
#define RCC_AHB1ENR     REG32(RCC_BASE + 0x30U)
#define RCC_AHB2ENR     REG32(RCC_BASE + 0x34U)   /* 里的是 OTG_FS；OTG_HS 的时钟门在 AHB1 */
#define RCC_APB1ENR     REG32(RCC_BASE + 0x40U)
#define RCC_APB2ENR     REG32(RCC_BASE + 0x44U)
#define RCC_CSR         REG32(RCC_BASE + 0x74U)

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
#define RCC_AHB1ENR_GPIOIEN (1UL << 8)

#define RCC_APB2ENR_USART1EN (1UL << 4)
#define RCC_APB2ENR_SYSCFGEN (1UL << 14)

/* 复位标志（RCC_CSR）：上电后先读再清，供 boot 判断"是上电、外部复位、
 * 看门狗复位还是软件复位"。RMVF 写 1 清全部标志。 */
#define RCC_CSR_LPWRRSTF    (1UL << 31)
#define RCC_CSR_WWDGRSTF    (1UL << 30)
#define RCC_CSR_IWDGRSTF    (1UL << 29)
#define RCC_CSR_SFTRSTF     (1UL << 28)
#define RCC_CSR_PORRSTF     (1UL << 27)
#define RCC_CSR_PINRSTF     (1UL << 26)
#define RCC_CSR_BORRSTF     (1UL << 25)
#define RCC_CSR_RMVF        (1UL << 24)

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

/* 选项字节控制（只读用：判断 boot 区是否被写保护）。
 * nWRP[n] = bit(16+n) 对应扇区 n，某位为 0 表示该扇区受写保护。
 * v1.9 起 boot 区占 S0-S4：S0-S3 = 运行区 64 KB，S4 = 暂存区 64 KB。
 * 写选项字节要解锁 OPTKEYR 并置 OPTSTRT，boot 自己不做（会把自己锁死），
 * 由 scripts/protect.ps1 通过调试口执行。 */
#define FLASH_OPTCR         REG32(FLASH_R_BASE + 0x14U)
#define FLASH_OPTCR_NWRP_S0_S3_POS  16U
#define FLASH_OPTCR_NWRP_S0_S3_MASK (0xFUL << FLASH_OPTCR_NWRP_S0_S3_POS)
#define FLASH_OPTCR_NWRP_S0_S4_MASK (0x1FUL << FLASH_OPTCR_NWRP_S0_S3_POS)
#define FLASH_OPTCR_OPTSTRT (1UL << 1)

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
#define GPIOI ((gpio_regs_t *)0x40022000UL)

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

/* ------------------------------------------------------------------ PWR */
/* 只用到 PVD（可编程电压检测）：擦写 Flash 前用它判断 VDD 是否还够高。
 * 擦写中途掉电是 A/B 机制唯一防不住的场景——会把目标槽写成半个镜像。 */
#define PWR_BASE        0x40007000UL
#define PWR_CR          REG32(PWR_BASE + 0x00U)
#define PWR_CSR         REG32(PWR_BASE + 0x04U)

#define PWR_CR_VOS_POS  14U
#define PWR_CR_PLS_POS  9U
#define PWR_CR_PLS_MASK (0x7UL << PWR_CR_PLS_POS)
#define PWR_CR_PVDE     (1UL << 8)
#define PWR_CR_DBP      (1UL << 16)

#define PWR_CSR_PVDO    (1UL << 1)   /* 1 = VDD 低于阈值 */

#define RCC_APB1ENR_PWREN (1UL << 28)
#define RCC_APB1ENR_USART3EN (1UL << 18)   /* USART3：升级口备选（PC10/PC11） */

/* ------------------------------------------------------------------ PLL
 * boot 的系统时钟仍然是 HSI 16 MHz（见 bsl_board.c 的 clock_init），
 * SDIO 只有这一处需要 PLL：F4 的 SDIO 内核时钟固定取 PLL48CK，
 * 不把 PLL 跑起来就没有 48 MHz，SDIO 寄存器写了也不出 CLK。
 * 只开 PLL、**不改 SW 位**，所以 UART 分频、SysTick、各处超时全部不受影响。
 */
#define RCC_CR_PLLON        (1UL << 24)
#define RCC_CR_PLLRDY       (1UL << 25)

/* HSE：USB 全速要 48 MHz ±0.25%，HSI 的 ±1% 不够，只能借板上 25 MHz 晶振。
 * SD 那条路用 HSI 推 PLL 就够（SD 对时钟容差宽得多），USB 不行。 */
#define RCC_CR_HSEON        (1UL << 16)
#define RCC_CR_HSERDY       (1UL << 17)
#define RCC_CR_HSEBYP       (1UL << 18)

/* OTG_HS 的时钟门在 AHB1ENR bit29（RM0090 表：RCC_AHB1ENR）；
 * AHB2ENR 里只有 OTG_FS（bit7），写错位置会读回全 0 的 OTG 寄存器。 */
#define RCC_AHB1ENR_OTGHSEN (1UL << 29)

#define RCC_PLLCFGR_PLLM_POS   0U
#define RCC_PLLCFGR_PLLM_MASK  (0x3FUL << 0)
#define RCC_PLLCFGR_PLLN_POS   6U
#define RCC_PLLCFGR_PLLN_MASK  (0x1FFUL << 6)
#define RCC_PLLCFGR_PLLP_POS   16U
#define RCC_PLLCFGR_PLLP_MASK  (0x3UL << 16)
#define RCC_PLLCFGR_PLLSRC     (1UL << 22)   /* 0 = HSI，1 = HSE */
#define RCC_PLLCFGR_PLLQ_POS   24U
#define RCC_PLLCFGR_PLLQ_MASK  (0xFUL << 24)

/* ------------------------------------------------------------------ SDIO
 * 只到"认卡 + 读块"所需的那几个寄存器。基址 0x40012C00（APB2）。
 */
typedef struct {
    volatile uint32_t POWER;      /* 0x00 */
    volatile uint32_t CLKCR;      /* 0x04 */
    volatile uint32_t ARG;        /* 0x08 */
    volatile uint32_t CMD;        /* 0x0C */
    volatile uint32_t RESPCMD;    /* 0x10 */
    volatile uint32_t RESP1;      /* 0x14 */
    volatile uint32_t RESP2;      /* 0x18 */
    volatile uint32_t RESP3;      /* 0x1C */
    volatile uint32_t RESP4;      /* 0x20 */
    volatile uint32_t DTIMER;     /* 0x24 */
    volatile uint32_t DLEN;       /* 0x28 */
    volatile uint32_t DCTRL;      /* 0x2C */
    volatile const uint32_t DCOUNT; /* 0x30 */
    volatile const uint32_t STA;  /* 0x34 */
    volatile uint32_t ICR;        /* 0x38 */
    volatile uint32_t MASK;       /* 0x3C */
    uint32_t RESERVED0[2];        /* 0x40 */
    volatile const uint32_t FIFOCNT; /* 0x48 */
    uint32_t RESERVED1[13];       /* 0x4C */
    volatile uint32_t FIFO;       /* 0x80 */
} sdio_regs_t;

#define SDIO            ((sdio_regs_t *)0x40012C00UL)

#define SDIO_POWER_PWRCTRL     0x3UL

#define SDIO_CLKCR_CLKDIV_MASK 0xFFUL
#define SDIO_CLKCR_CLKEN       (1UL << 8)
#define SDIO_CLKCR_PWRSAV      (1UL << 9)
#define SDIO_CLKCR_BYPASS      (1UL << 10)
#define SDIO_CLKCR_WIDBUS_1    (0UL << 11)   /* 1 位：只用 D0 */
#define SDIO_CLKCR_WIDBUS_4    (1UL << 11)   /* 4 位：D0..D3 */
#define SDIO_CLKCR_WIDBUS_POS  11U
#define SDIO_CLKCR_NEGEDGE     (1UL << 13)
#define SDIO_CLKCR_HWFC_EN     (1UL << 14)

#define SDIO_CMD_WAITRESP_0    (1UL << 6)
#define SDIO_CMD_WAITRESP_1    (1UL << 7)
#define SDIO_CMD_CPSMEN        (1UL << 10)

#define SDIO_DCTRL_DTEN        (1UL << 0)
#define SDIO_DCTRL_DTDIR       (1UL << 1)    /* 1 = 卡 -> 控制器 */
#define SDIO_DCTRL_DTMODE      (1UL << 2)    /* 1 = 多块 */
#define SDIO_DCTRL_DBLOCKSIZE_POS 4U

#define SDIO_STA_CCRCFAIL      (1UL << 0)
#define SDIO_STA_DCRCFAIL      (1UL << 1)
#define SDIO_STA_CTIMEOUT      (1UL << 2)
#define SDIO_STA_DTIMEOUT      (1UL << 3)
#define SDIO_STA_TXUNDERR      (1UL << 4)
#define SDIO_STA_RXOVERR       (1UL << 5)
#define SDIO_STA_CMDREND       (1UL << 6)
#define SDIO_STA_CMDSENT       (1UL << 7)
#define SDIO_STA_DATAEND       (1UL << 8)
#define SDIO_STA_STBITERR      (1UL << 9)
#define SDIO_STA_DBCKEND       (1UL << 10)   /* 写：数据块 + CRC 状态收完 */
#define SDIO_STA_TXACT         (1UL << 12)   /* 写：数据通路还在跑 */
#define SDIO_STA_TXFIFOHE      (1UL << 14)   /* 写：FIFO 空出一半，可以继续塞 */
#define SDIO_STA_TXDAVL        (1UL << 20)
#define SDIO_STA_RXDAVL        (1UL << 21)

#define SDIO_ICR_CLEAR_ALL     0x00C007FFUL

#define RCC_APB2ENR_SDIOEN     (1UL << 11)

/* -------------------------------------------------------------------- DWT
 * 只为了 µs 级延时（SD 认卡时钟 400 kHz，命令超时按 µs 计）。
 * CYCCNT 在 16 MHz 下 1 µs = 16 个计数，精度够用且不占定时器。
 */
#define DEMCR           REG32(0xE000EDFCUL)
#define DEMCR_TRCENA    (1UL << 24)
#define DWT_CTRL        REG32(0xE0001000UL)
#define DWT_CTRL_CYCCNTENA (1UL << 0)
#define DWT_CYCCNT      REG32(0xE0001004UL)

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
