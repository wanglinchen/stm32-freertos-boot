/**
 * @file    bsl_usb_regs.h
 * @brief   OTG_HS 核心寄存器（只用设备模式的那一小撮）。
 *
 * 为什么是 OTG_HS 而不是 OTG_FS：
 *   本板（野火 F429 挑战者 V2）micro-USB J83 的 D-/D+ 走 PB14/PB15
 *   （AF12 = USB_OTG_HS_DM/DP），PA11/PA12 在 pinmap 里是液晶 R4/R5，不接 USB。
 *   所以只能用 OTG_HS 核 + 片内全速串行 PHY（GUSBCFG.PHYSEL = 0），
 *   不是 OTG_FS 核。两者寄存器布局相同，基址不同（FS 0x50000000 / HS 0x40040000）。
 *
 * 只定义设备模式要用的：全局控制/中断、设备配置/控制/状态、
 * 端点 0..2 的控制与传输尺寸、接收 FIFO 与各 IN 端点的发送 FIFO。
 */
#ifndef BSL_USB_REGS_H
#define BSL_USB_REGS_H

#include <stdint.h>

#include "stm32f4_regs.h"

#define OTG_HS_BASE     0x40040000UL

/* ------------------------------------------------------------ 全局寄存器 */
#define OTG_GOTGCTL     REG32(OTG_HS_BASE + 0x000U)
#define OTG_GOTGINT     REG32(OTG_HS_BASE + 0x004U)
#define OTG_GAHBCFG     REG32(OTG_HS_BASE + 0x008U)
#define OTG_GUSBCFG     REG32(OTG_HS_BASE + 0x00CU)
#define OTG_GRSTCTL     REG32(OTG_HS_BASE + 0x010U)
#define OTG_GINTSTS     REG32(OTG_HS_BASE + 0x014U)
#define OTG_GINTMSK     REG32(OTG_HS_BASE + 0x018U)
#define OTG_GRXSTSR     REG32(OTG_HS_BASE + 0x01CU)
#define OTG_GRXSTSP     REG32(OTG_HS_BASE + 0x020U)
#define OTG_GRXFSIZ     REG32(OTG_HS_BASE + 0x024U)
#define OTG_HNPTXFSIZ   REG32(OTG_HS_BASE + 0x028U)     /* EP0 发送 FIFO */
#define OTG_GCCFG       REG32(OTG_HS_BASE + 0x038U)
#define OTG_DIEPTXF(n)  REG32(OTG_HS_BASE + 0x100U + ((n) * 4U))  /* n = 1..5 */

/* ------------------------------------------------------------ 设备寄存器 */
#define OTG_DCFG        REG32(OTG_HS_BASE + 0x800U)
#define OTG_DCTL        REG32(OTG_HS_BASE + 0x804U)
#define OTG_DSTS        REG32(OTG_HS_BASE + 0x808U)
#define OTG_DIEPMSK     REG32(OTG_HS_BASE + 0x810U)
#define OTG_DOEPMSK     REG32(OTG_HS_BASE + 0x814U)
#define OTG_DAINT       REG32(OTG_HS_BASE + 0x818U)
#define OTG_DAINTMSK    REG32(OTG_HS_BASE + 0x81CU)
#define OTG_DIEPEMPMSK  REG32(OTG_HS_BASE + 0x834U)

#define OTG_DIEPCTL(n)  REG32(OTG_HS_BASE + 0x900U + ((n) * 0x20U))
#define OTG_DIEPINT(n)  REG32(OTG_HS_BASE + 0x908U + ((n) * 0x20U))
#define OTG_DIEPTSIZ(n) REG32(OTG_HS_BASE + 0x910U + ((n) * 0x20U))
#define OTG_DOEPCTL(n)  REG32(OTG_HS_BASE + 0xB00U + ((n) * 0x20U))
#define OTG_DOEPINT(n)  REG32(OTG_HS_BASE + 0xB08U + ((n) * 0x20U))
#define OTG_DOEPTSIZ(n) REG32(OTG_HS_BASE + 0xB10U + ((n) * 0x20U))

/** 接收 FIFO 窗口（所有 OUT 端点共用）。 */
#define OTG_FIFO(n)     REG32(OTG_HS_BASE + 0x1000U + ((n) * 0x1000U))

/* ---------------------------------------------------------- 全局位定义 */
#define OTG_GINTSTS_CMOD        (1UL << 0)    /* 1 = 主机 */
#define OTG_GINTSTS_SOF         (1UL << 3)
#define OTG_GINTSTS_RXFLVL      (1UL << 4)
#define OTG_GINTSTS_USBSUSP     (1UL << 11)
#define OTG_GINTSTS_USBRST      (1UL << 12)
#define OTG_GINTSTS_ENUMDNE     (1UL << 13)
#define OTG_GINTSTS_IEPINT      (1UL << 18)
#define OTG_GINTSTS_OEPINT      (1UL << 19)
#define OTG_GINTSTS_WKUPINT     (1UL << 31)

#define OTG_GAHBCFG_GINT        (1UL << 0)
#define OTG_GAHBCFG_TXFELVL     (1UL << 7)
#define OTG_GAHBCFG_PTXFELVL    (1UL << 8)

#define OTG_GUSBCFG_PHYSEL      (1UL << 6)    /* 0 = 片内 FS 串行 PHY */
#define OTG_GUSBCFG_TRDT_POS    10U
#define OTG_GUSBCFG_TRDT_MASK   (0xFUL << 10)
#define OTG_GUSBCFG_FHMOD       (1UL << 29)
#define OTG_GUSBCFG_FDMOD       (1UL << 30)
#define OTG_GUSBCFG_CTXPKT      (1UL << 31)

#define OTG_GRSTCTL_CSRST       (1UL << 0)
#define OTG_GRSTCTL_AHBIDL      (1UL << 31)
#define OTG_GRSTCTL_TXFFLSH     (1UL << 5)
#define OTG_GRSTCTL_TXFNUM_POS  6U
#define OTG_GRSTCTL_RXFFLSH     (1UL << 4)

#define OTG_GCCFG_PWRDWN        (1UL << 16)   /* 1 = PHY 掉电（本板实测，置 1 不枚举） */
#define OTG_GCCFG_VBUSASEN      (1UL << 18)
#define OTG_GCCFG_VBUSBSEN      (1UL << 19)
#define OTG_GCCFG_VBDEN         (1UL << 21)   /* 0 = 不用 VBUS 感知脚（PB13 被占） */
#define OTG_GCCFG_NOVBUSSENS    (1UL << 21)   /* 同一位置，别名 */

/* ---------------------------------------------------------- 设备位定义 */
#define OTG_DCFG_DSPD_FS        (3UL << 0)
#define OTG_DCFG_NZLSOHSK       (1UL << 2)
#define OTG_DCFG_DAD_POS        4U
#define OTG_DCFG_DAD_MASK       (0x7FUL << 4)

#define OTG_DCTL_RWUSIG         (1UL << 0)
#define OTG_DCTL_SDIS           (1UL << 1)
#define OTG_DCTL_GNPINNAK       (1UL << 2)
#define OTG_DCTL_GOUTNAK        (1UL << 3)
#define OTG_DCTL_SGNPINNAK      (1UL << 7)
#define OTG_DCTL_CGNPINNAK      (1UL << 8)
#define OTG_DCTL_SGONAK         (1UL << 9)
#define OTG_DCTL_CGONAK         (1UL << 10)

#define OTG_DSTS_SUSPSTS        (1UL << 0)
#define OTG_DSTS_ENUMSPD_MASK   (0x3UL << 1)
#define OTG_DSTS_ENUMSPD_FS     (1UL << 1)    /* 3'b01 = 全速 */

#define OTG_DIEPINT_XFRC        (1UL << 0)
#define OTG_DIEPINT_EPDISD      (1UL << 1)
#define OTG_DIEPINT_TIMEOUT     (1UL << 3)

#define OTG_DOEPINT_XFRC        (1UL << 0)
#define OTG_DOEPINT_EPDISD      (1UL << 1)
#define OTG_DOEPINT_SETUP       (1UL << 3)
#define OTG_DOEPINT_B2BSTUP     (1UL << 6)

/* 端点控制（IN/OUT 共用布局） */
#define OTG_EPCTL_MPSIZ_POS     0U
#define OTG_EPCTL_MPSIZ_MASK    (0x7FFUL << 0)
#define OTG_EPCTL_USBAEP        (1UL << 15)
#define OTG_EPCTL_NAKSTS        (1UL << 17)
#define OTG_EPCTL_EPTYP_POS     18U
#define OTG_EPCTL_EPTYP_CTRL    (0UL << 18)
#define OTG_EPCTL_EPTYP_ISOC    (1UL << 18)
#define OTG_EPCTL_EPTYP_BULK    (2UL << 18)
#define OTG_EPCTL_EPTYP_INTR    (3UL << 18)
#define OTG_EPCTL_STALL         (1UL << 21)
#define OTG_EPCTL_TXFNUM_POS    22U
#define OTG_EPCTL_CNAK          (1UL << 26)
#define OTG_EPCTL_SNAK          (1UL << 27)
#define OTG_EPCTL_EPDIS         (1UL << 30)
#define OTG_EPCTL_EPENA         (1UL << 31)

/* 传输尺寸 */
#define OTG_TSIZ_XFRSIZ_POS     0U
#define OTG_TSIZ_XFRSIZ_MASK    (0x7FFFFUL << 0)
#define OTG_TSIZ_PKTCNT_POS     19U
#define OTG_TSIZ_PKTCNT_MASK    (0x3FFUL << 19)
#define OTG_TSIZ_STUPCNT_POS    29U
#define OTG_TSIZ_STUPCNT_MASK   (0x3UL << 29)

/* GRXSTSP（POP 一次出一包） */
#define OTG_GRXSTSP_EPNUM_POS   0U
#define OTG_GRXSTSP_EPNUM_MASK  (0xFUL << 0)
#define OTG_GRXSTSP_BCNT_POS    4U
#define OTG_GRXSTSP_BCNT_MASK   (0x7FFUL << 4)
#define OTG_GRXSTSP_PKTSTS_POS  17U
#define OTG_GRXSTSP_PKTSTS_MASK (0xFUL << 17)

#define OTG_PKTSTS_OUT_DATA     2UL
#define OTG_PKTSTS_OUT_DONE     3UL
#define OTG_PKTSTS_SETUP        4UL
#define OTG_PKTSTS_SETUP_DONE   6UL

/* 只在 USB 模式下用得到的 RCC 位在 stm32f4_regs.h 里（RCC_CR_HSEON /
 * RCC_AHB2ENR_OTGHSEN）；这里不再重复定义，避免两处漂移。 */

#endif /* BSL_USB_REGS_H */
