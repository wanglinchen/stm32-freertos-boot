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

/* ----------------------------------------------------------- 指示灯接线
 * 本板（野火 F429 挑战者 V2）只有一颗 RGB 三色灯，三个通道各走一个引脚：
 *   R = PH10、G = PH11、B = PH12，共阳接 3V3、**低电平点亮**（DTB: active-low）。
 * 参考工程的 `project/dts/fire_board.dtsi` 里这三个脚还复用成 TIM5_CH1/2/3
 * （AF2，20 kHz PWM）做亮度调节；boot 只需要"亮/灭"，用推挽 GPIO 直驱即可，
 * 不占 TIM5，也就不会和 runtime 的 PWM 抢外设。
 */
#define BSL_LED_RED_GPIO    GPIOH
#define BSL_LED_RED_PIN     10U
#define BSL_LED_GREEN_GPIO  GPIOH
#define BSL_LED_GREEN_PIN   11U
#define BSL_LED_BLUE_GPIO   GPIOH
#define BSL_LED_BLUE_PIN    12U

/* 0 = 低电平点亮（共阳/灌电流接法），1 = 高电平点亮 */
#ifndef BSL_LED_ACTIVE_HIGH
#define BSL_LED_ACTIVE_HIGH 0
#endif

/* --------------------------------------------------------------- 蜂鸣器
 * 实际硬件（参考工程 DTB `brd,gpio-beep`：gpios = <&gpioi 11 0>）：
 * PI11 经 R25 10K 驱动 Q2(SS8050)，集电极经 PZ1 接 3V3（D5 LL4148 续流）。
 * 器件是**有源蜂鸣器**——自带走频率，只需 GPIO 开关（参考工程 bsl_beep/fml_beep
 * 也只做开关与短鸣，不产生载波）。因此"占空比 20%"在本板上没有对应手段：
 * 音量由器件本身与基极限流决定，软件只能控制时长与节奏。
 */
#define BSL_BUZZER_GPIO     GPIOI
#define BSL_BUZZER_PIN      11U
#ifndef BSL_BUZZER_ACTIVE_HIGH
#define BSL_BUZZER_ACTIVE_HIGH 1
#endif

/* REQ-LED-001：每秒 1 声、每声 100 ms（时长取短是唯一的"小声"手段） */
#define BSL_BUZZER_PERIOD_MS 1000U
#define BSL_BUZZER_ON_MS     100U

/* --------------------------------------------------------------- 串口分工
 * 两根串口各管一件事，不再用一个编译开关把两者绑在一起：
 *
 *   控制台 / 日志  USART1  PA9(TX)/PA10(RX)  AF7  115200 8N1  板上 CH340（COM6）
 *                 只输出日志、只用来敲命令（shell/echo）。**不承载升级数据**。
 *   升级数据口     USART3  PC10(TX)/PC11(RX) AF7  115200 8N1  板上 FTDI（COM5）
 *                 YMODEM 整包、SD 预置包等"升级字节流"全走这里。
 *
 * 这样做的理由：调试时人盯着日志口，升级时数据流会把日志挤爆；分成两根口，
 * 日志始终干净，升级口可以独立复位/重连而不影响观察。
 *
 * 注意：PC10/PC11 是 SDIO 的 D2/D3。本板 SD 卡走 **1 位模式**（只用 D0），
 * 所以 USART3 与 SD 卡同时可用；只有把 SD 改成 4 位模式时才会撞车。
 */
#define BSL_LOG_USART       USART1
#define BSL_LOG_GPIO        GPIOA
#define BSL_LOG_TX_PIN      9U
#define BSL_LOG_RX_PIN      10U
#define BSL_LOG_AF          7U
#ifndef BSL_LOG_BAUD
#define BSL_LOG_BAUD        115200U
#endif

#define BSL_UP_USART        USART3
#define BSL_UP_GPIO         GPIOC
#define BSL_UP_TX_PIN       10U
#define BSL_UP_RX_PIN       11U
#define BSL_UP_AF           7U
#ifndef BSL_UP_BAUD
#define BSL_UP_BAUD         115200U
#endif

/** 系统主频：HSI 16 MHz，不依赖外部晶振。 */
#define BSL_SYSCLK_HZ       16000000UL

/* ------------------------------------------------------------ OTA 元数据
 * AT24C02：I2C1，SCL = PB6、SDA = PB7，7 位地址 0x50，256 B，页 8 B。
 * 板上已有 4.7K 上拉，所以这里用开漏输出 + 读时切输入，不再开内部上拉。
 * 为什么元数据放 EEPROM 而不是片内 Flash：`btry` 每次启动都要 +1，
 * Flash 扇区擦写寿命（~10k 次）会被启动次数直接吃掉，EEPROM 是 1M 次。
 */
#define BSL_EEPROM_SCL_GPIO GPIOB
#define BSL_EEPROM_SCL_PIN  6U
#define BSL_EEPROM_SDA_GPIO GPIOB
#define BSL_EEPROM_SDA_PIN  7U
#define BSL_EEPROM_ADDR     0x50U
#define BSL_EEPROM_SIZE     256U
#define BSL_EEPROM_PAGE     8U

/** 板级初始化：时钟 -> SysTick -> GPIO/LED -> 蜂鸣 -> EEPROM -> 串口。 */
void bsl_board_init(void);

/* ------------------------------------------------------------- SD 卡槽
 * 野火挑战者 V2 的 J28 走片内 SDIO（DTB `brd,sdio`，原理图 Page 8）：
 *   CLK = PC12、CMD = PD2、D0 = PC8、D1 = PC9，全部 AF12。
 * D2/D3 = PC10/PC11 与 USART3 同脚，所以板上只接 1 位模式。
 */
#define BSL_SD_CLK_GPIO     GPIOC
#define BSL_SD_CLK_PIN      12U
#define BSL_SD_CMD_GPIO     GPIOD
#define BSL_SD_CMD_PIN      2U
#define BSL_SD_D0_GPIO      GPIOC
#define BSL_SD_D0_PIN       8U
#define BSL_SD_AF           12U

/* ---------------------------------------------------------------- 按键
 * KEY1 = PA0、KEY2 = PC13，两者都是**按下为高**（板上外部下拉，别开内部下拉）。
 * boot 只用 KEY1：上电时按住它 = 试一次 SD 卡升级（见 boot_main.c）。
 */
#define BSL_KEY1_GPIO       GPIOA
#define BSL_KEY1_PIN        0U

/**
 * @brief 只开 PLL、不改 SW：给 SDIO 提供 48 MHz 内核时钟（PLL48CK）。
 *
 * F4 的 SDIO 时钟固定取 PLL48CK，PLL 不跑就没有 48 MHz。这里 M=16/N=192/P=2/Q=4
 * （VCO 192 MHz → Q 分频 48 MHz），而 RCC_CFGR.SW 仍然指向 HSI，
 * 所以系统主频、UART 分频、SysTick 周期一律不变——这是"加 SD 卡不影响既有代码"
 * 的关键前提。幂等。
 */
void bsl_board_pll48_init(void);

/**
 * @brief 关掉 PLL48（跳转 runtime 前调用）。
 *
 * 直接跳转不经过复位，PLL 留在开着的状态会让 app 看到的不是复位默认 RCC 状态。
 * 必须与 bsl_sd_deinit() 配对使用：先停 SDIO 时钟，再关 PLL。
 */
void bsl_board_pll48_off(void);

/* ------------------------------------------------------------------ USB
 * micro-USB J83 的 D-/D+ 走 PB14/PB15（AF12 = USB_OTG_HS_DM/DP），
 * 不是 PA11/PA12（板上那两根是液晶 R4/R5）。所以用 OTG_HS 核 + 片内全速 PHY。
 * VBUS 感知脚 PB13 被 NAND 的 R/B 与 WIFI_EN 占着 → 不靠电平判插拔。
 */
#define BSL_USB_DM_GPIO     GPIOB
#define BSL_USB_DM_PIN      14U
#define BSL_USB_DP_GPIO     GPIOB
#define BSL_USB_DP_PIN      15U
#define BSL_USB_AF          12U

/**
 * @brief 给 USB 提供 48 MHz：HSE 25 MHz → M=25/N=192/Q=4 → 48 MHz。
 *
 * 与 bsl_board_pll48_init() 的区别只在时钟源：那条用 HSI（±1%，SD 卡够用），
 * 这条必须用 HSE（±20 ppm，USB 全速的硬要求）。两者共用同一个 PLL，
 * 所以进来先把已有的 PLL 关掉重配——谁后开谁占。
 *
 * @return 0 = 就绪；-1 = HSE 起不来（晶振没焊/坏了，或这不是本板）
 */
int bsl_board_usb48_init(void);

/** 关 PLL 与 HSE（跳转 runtime 前调用，别把时钟树留给 app）。 */
void bsl_board_usb48_off(void);

/** 1 = KEY1 正被按住（PA0 为高）。 */
int bsl_board_key1_pressed(void);

/**
 * @brief 跳转 runtime 前的板级收尾：闭嘴、停 USB、关 SDIO 与 PLL48。
 *
 * 直接跳转不经过复位，boot 打开过的外设会被 app 原样继承；集中在一处收，
 * 免得每条通道各写一遍、漏一个就变成"app 里 USB 挂死/串口无输出"。
 */
void bsl_board_release_all(void);

#endif /* BSL_BOARD_H */
