/**
 * @file    bsl_usb.h
 * @brief   USB 设备（OTG_HS + 片内 FS PHY）上的 CDC-ACM 虚拟串口。
 *
 * 定位：给 boot 的恢复模式加一条"只插一根 USB 线"的升级通道。
 *   CDC-ACM 而不是 DFU/GUI 工具：Windows 10/11 对标准 CDC 设备自带 usbser，
 *   插上就是一个 COM 口，现成的 scripts/transfer.py ota 一行不用改就能用。
 *
 * 板级事实（见 bsl_usb_regs.h 头注释）：
 *   PB14/PB15（AF12 USB_OTG_HS_DM/DP）+ OTG_HS 核的片内全速 PHY。
 *   VBUS 感知脚 PB13 被 NAND R/B 与 WIFI_EN 占着 → NOVBUSSENS=1，
 *   插拔靠"主机有没有来枚举"判断，而不是电平。
 *
 * 时钟：USB 全速要 48 MHz ±0.25%，HSI 的 ±1% 不够，只能用板上 25 MHz 晶振
 *   （M=25、N=192、Q=4 → 48 MHz）。这一条由 bsl_board_usb48_init() 负责，
 *   它和 SD 卡那条"HSI 推 PLL48"互斥：两者共用一个 PLL，谁先开谁占。
 *
 * 线程模型：全轮询，不开中断、不用 DMA。boot 只有几个 KB，
 *   端点状态机放在 `bsl_usb_getc()` 的等待循环里推进就够了。
 */
#ifndef BSL_USB_H
#define BSL_USB_H

#include <stdint.h>

/** 连接状态。 */
enum {
    BSL_USB_STATE_OFF = 0,     /* 没启动 */
    BSL_USB_STATE_NO_CLOCK,    /* 48 MHz 起不来（晶振坏 / 不是本板） */
    BSL_USB_STATE_WAIT_HOST,   /* 核心已软连接，主机还没配好 */
    BSL_USB_STATE_READY        /* 主机 SET_CONFIGURATION 完成，可以收发 */
};

/**
 * @brief 起 USB 设备并等主机枚举完成。
 * @param wait_ms 等待 SET_CONFIGURATION 的最长时间（0 = 只启动不等）
 * @return 0 = 已就绪；-1 = 48 MHz 时钟起不来；-2 = 超时没人枚举；-3 = 核心没响应
 *
 * 幂等：已经就绪时直接返回 0。
 */
int bsl_usb_start(uint32_t wait_ms);

/** 停 USB：软断开（D+ 上拉撤掉）、关 OTG 时钟、关 PLL48、引脚还回浮空输入。 */
void bsl_usb_stop(void);

/** 当前状态（BSL_USB_STATE_*）。 */
int bsl_usb_state(void);

/** 状态文本："off" / "no-clock" / "wait-host" / "ready"。 */
const char *bsl_usb_state_text(void);

/** 主机协商出来的速率（bps）：ample 由 SET_LINE_CODING 给，默认 115200。 */
uint32_t bsl_usb_bitrate(void);

/**
 * @brief 收一个字节，最多等 timeout_ms。
 * @return 0..255；-1 = 超时；-2 = 主机把线拔了/复位了（调用方应放弃本次传输）
 *
 * 语义与 bsl_uart_getc() 对齐，所以 fml_ota 的 YMODEM 状态机可以原样复用。
 */
int bsl_usb_getc(uint32_t timeout_ms);

/** 发一个字节（阻塞到送进 FIFO）。未就绪时直接丢弃。 */
void bsl_usb_putc(char c);

/** 丢弃接收缓冲（进 YMODEM 前清一遍，与 bsl_uart_rx_flush 对应）。 */
void bsl_usb_rx_flush(void);

/** 累计收/发字节数，给 CLI 出诊断用。 */
uint32_t bsl_usb_rx_bytes(void);
uint32_t bsl_usb_tx_bytes(void);

#endif /* BSL_USB_H */
