/**
 * @file    bsl_usb.c
 * @brief   CDC-ACM 虚拟串口（OTG_HS 核 + 片内全速 PHY，PB14/PB15）。
 *
 * 实现取舍（都写在出错时能救命的地方）：
 * 1. 只用 EP0 控制 + EP1 批量双向 + EP2 中断（通知，NV 发送、恒 NAK）。
 *    CDC 规范要求 comm 接口有一个中断 IN 端点，缺了 Windows 会挑描述符，
 *    所以留着它但不发数据——usbser 不会因为通知端点沉默而罢工。
 * 2. 全轮询：不开 OTG 中断、不开 DMA。boot 没有 RTOS，YMODEM 又是阻塞式，
 *    在 getc 的等待循环里推状态机就够了，也避免多一个向量表条目。
 * 3. 收发缓冲都在 bss：接收环形 1 KB、EP0 单包 64 B。不动态分配。
 * 4. 设备类请求只实现 SET_LINE_CODING / GET_LINE_CODING /
 *    SET_CONTROL_LINE_STATE / SEND_BREAK 四个，其余一律 STALL——
 *    我们不是真的串口，没人会去调别的。
 */
#include "bsl_usb.h"

#include "bsl_board.h"
#include "bsl_time.h"
#include "bsl_usb_regs.h"

/* ------------------------------------------------------------------ 常量 */
#define USB_EP0_MPS      64U
#define USB_BULK_MPS     64U
#define USB_NOTIFY_MPS   16U

#define USB_VID          0x0483U
#define USB_PID          0x5740U

#define RX_FIFO_WORDS    128U   /* 512 B：够两包批量数据 + 一个 SETUP */
#define EP0_TX_WORDS     16U
#define EP1_TX_WORDS     16U
#define EP2_TX_WORDS     8U

#define RX_RING_BYTES    1024U
#define RX_RING_MASK     (RX_RING_BYTES - 1U)

#define USB_TIMEOUT_MS   200U   /* 单次端点操作最长等多久 */

/* -------------------------------------------------------------- 描述符 */
static const uint8_t s_dev_desc[] = {
    18, 0x01,                   /* bLength, DEVICE */
    0x00, 0x02,                 /* bcdUSB 2.00 */
    0x02, 0x00, 0x00,         /* class CDC / subclass 0 / proto 0 */
    USB_EP0_MPS,
    (uint8_t)(USB_VID & 0xFFU), (uint8_t)(USB_VID >> 8),
    (uint8_t)(USB_PID & 0xFFU), (uint8_t)(USB_PID >> 8),
    0x07, 0x01,                 /* bcdDevice 1.07（v1.7 起有 USB 通道） */
    1, 2, 3,                    /* iManufacturer / iProduct / iSerial */
    1                           /* bNumConfigurations */
};

static const uint8_t s_cfg_desc[] = {
    /* 配置：总长 67、2 个接口、100 mA */
    9, 0x02, 67, 0, 2, 1, 0, 0x80, 50,

    /* 接口 0：CDC 通信类，1 个中断 IN 端点 */
    9, 0x04, 0, 0, 1, 0x02, 0x02, 0x01, 0,
    5, 0x24, 0x00, 0x10, 0x01,               /* header，CDC 1.10 */
    5, 0x24, 0x01, 0x00, 0x01,               /* call management：数据接口 1 */
    4, 0x24, 0x02, 0x02,                     /* ACM：支持 line coding + 串行状态 */
    5, 0x24, 0x06, 0x00, 0x01,               /* union：master 0 / slave 1 */
    7, 0x05, 0x82, 0x03, USB_NOTIFY_MPS, 0, 16,

    /* 接口 1：CDC 数据类，批量 OUT(1) + 批量 IN(1) */
    9, 0x04, 1, 0, 2, 0x0A, 0x00, 0x00, 0,
    7, 0x05, 0x01, 0x02, USB_BULK_MPS, 0, 0,
    7, 0x05, 0x81, 0x02, USB_BULK_MPS, 0, 0
};

/* --------------------------------------------------------------- 状态 */
static uint8_t  s_state;             /* BSL_USB_STATE_* */
static uint8_t  s_setup_pending;
static uint8_t  s_ep1_armed;
static uint32_t s_bitrate = 115200U;
static uint32_t s_rx_bytes;
static uint32_t s_tx_bytes;

static uint8_t  s_setup[8];
static uint8_t  s_ep0[64];
static uint32_t s_ep0_rx_len;

static uint8_t  s_ring[RX_RING_BYTES];
static volatile uint16_t s_ring_head;   /* 写入位置（rx_drain） */
static volatile uint16_t s_ring_tail;   /* 读出位置（getc） */

/* ------------------------------------------------------------ 小工具 */
static int wait_ms_until(uint32_t t0, uint32_t tmo)
{
    return ((uint32_t)(bsl_time_ms() - t0) >= tmo) ? 1 : 0;
}

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

/* 往 IN 端点 FIFO 写数据：按 32 位字拼，尾包补零（硬件会丢弃多余字节）。 */
static void fifo_write(uint32_t f, const uint8_t *buf, uint32_t len)
{
    uint32_t i = 0U;

    while (i < len) {
        uint32_t w = 0U;
        for (uint32_t b = 0U; (b < 4U) && ((i + b) < len); b++) {
            w |= (uint32_t)buf[i + b] << (8U * b);
        }
        OTG_FIFO(f) = w;
        i += 4U;
    }
}

/* 从接收 FIFO 读 len 字节：每个字弹一次，多余字节丢掉。 */
static void fifo_read(uint8_t *buf, uint32_t len)
{
    uint32_t i = 0U;

    while (i < len) {
        const uint32_t w = OTG_FIFO(0);
        for (uint32_t b = 0U; (b < 4U) && (i < len); b++) {
            buf[i] = (uint8_t)(w >> (8U * b));
            i++;
        }
    }
}

/* ---------------------------------------------------------- 端点操作 */
static uint32_t ep_in_pktcnt(uint32_t len)
{
    return ((len + (USB_EP0_MPS - 1U)) / USB_EP0_MPS) + ((len == 0U) ? 1U : 0U);
}

/* 给某个 IN 端点挂一次传输（0 长度的 ZLP 也走这里）。 */
static void ep_in_xfer(uint32_t ep, const uint8_t *buf, uint32_t len)
{
    const uint32_t t0 = bsl_time_ms();

    /* 上一次还没收尾就先停掉：EPENA 在时必须先 EPDIS 才允许改 TSIZ */
    if ((OTG_DIEPCTL(ep) & OTG_EPCTL_EPENA) != 0U) {
        OTG_DIEPCTL(ep) |= OTG_EPCTL_EPDIS;
        while (((OTG_DIEPINT(ep) & OTG_DIEPINT_EPDISD) == 0U) &&
               (wait_ms_until(t0, USB_TIMEOUT_MS) == 0)) {
            /* 等端点停稳 */
        }
        OTG_DIEPINT(ep) = 0xFFFFFFFFU;
    }

    if (len > 0U) {
        fifo_write(ep, buf, len);
    }

    OTG_DIEPTSIZ(ep) = (len & OTG_TSIZ_XFRSIZ_MASK) |
                       ((ep_in_pktcnt(len) & 0x3FFUL) << OTG_TSIZ_PKTCNT_POS);
    OTG_DIEPCTL(ep) |= OTG_EPCTL_EPENA | OTG_EPCTL_CNAK;
}

/* 等 IN 端点传输完成；超时返回 -1。 */
static int ep_in_wait(uint32_t ep)
{
    const uint32_t t0 = bsl_time_ms();

    for (;;) {
        if ((OTG_DIEPINT(ep) & OTG_DIEPINT_XFRC) != 0U) {
            OTG_DIEPINT(ep) = OTG_DIEPINT_XFRC;
            return 0;
        }
        if (wait_ms_until(t0, USB_TIMEOUT_MS) != 0) {
            return -1;
        }
    }
}

/* 给某个 OUT 端点挂一次接收。 */
static void ep_out_xfer(uint32_t ep, uint32_t size, uint32_t pktcnt)
{
    const uint32_t t0 = bsl_time_ms();

    if ((OTG_DOEPCTL(ep) & OTG_EPCTL_EPENA) != 0U) {
        OTG_DOEPCTL(ep) |= OTG_EPCTL_EPDIS;
        while ((((OTG_DOEPINT(ep) & OTG_DOEPINT_EPDISD) == 0U) &&
                (wait_ms_until(t0, USB_TIMEOUT_MS) == 0)) ||
               (0)) {
            /* 等端点停稳 */
        }
        OTG_DOEPINT(ep) = 0xFFFFFFFFU;
    }

    OTG_DOEPTSIZ(ep) = (size & OTG_TSIZ_XFRSIZ_MASK) |
                       ((pktcnt & 0x3FFUL) << OTG_TSIZ_PKTCNT_POS);
    OTG_DOEPCTL(ep) |= OTG_EPCTL_EPENA | OTG_EPCTL_CNAK;
}

static int ep_out_wait(uint32_t ep)
{
    const uint32_t t0 = bsl_time_ms();

    for (;;) {
        if ((OTG_DOEPINT(ep) & OTG_DOEPINT_XFRC) != 0U) {
            OTG_DOEPINT(ep) = OTG_DOEPINT_XFRC;
            return 0;
        }
        if (wait_ms_until(t0, USB_TIMEOUT_MS) != 0) {
            return -1;
        }
    }
}

/* --------------------------------------------------------- EP0 控制流 */
static void ep0_rx_setup_arm(void)
{
    ep_out_xfer(0U, USB_EP0_MPS, 1U);
    /* STUPCNT = 1：一次只接一个 SETUP，处理完再挂下一个 */
    OTG_DOEPTSIZ(0) |= (1UL << OTG_TSIZ_STUPCNT_POS);
}

/* 读请求的状态阶段：OUT ZLP。 */
static void ep0_status_out(void)
{
    ep_out_xfer(0U, USB_EP0_MPS, 1U);
    (void)ep_out_wait(0U);
}

/* 写请求（含无数据请求）的状态阶段：IN ZLP。 */
static void ep0_status_in(void)
{
    ep_in_xfer(0U, 0, 0U);
    (void)ep_in_wait(0U);
}

static void ep0_send(const uint8_t *buf, uint32_t len, uint16_t wlen)
{
    uint32_t n = (len < (uint32_t)wlen) ? len : (uint32_t)wlen;

    ep_in_xfer(0U, buf, n);
    (void)ep_in_wait(0U);

    /* 数据短于 wLength 时，主机还等着，靠状态阶段的 OUT ZLP 收尾 */
    ep0_status_out();
}

/* 字符串描述符：现拼在 EP0 缓冲里，省掉一张 const 表。 */
static uint32_t build_string(uint8_t idx)
{
    const char *s;
    uint32_t n;

    s_ep0[1] = 0x03;

    switch (idx) {
    case 0U:                       /* LANGID：0x0409 = 英文（美国） */
        s_ep0[2] = 0x09; s_ep0[3] = 0x04;
        s_ep0[0] = 4;
        return 4U;
    case 1U:
        s = "stm32-freertos";
        break;
    case 2U:
        s = "F429 bootloader CDC";
        break;
    default:
        s = "F429BOOT0001";
        break;
    }

    for (n = 0U; (n < 63U) && (s[n] != '\0'); n++) {
        s_ep0[2U + (2U * n)] = (uint8_t)s[n];
        s_ep0[3U + (2U * n)] = 0U;
    }
    s_ep0[0] = (uint8_t)(2U + (2U * n));
    return (uint32_t)s_ep0[0];
}

static void ep1_enable(void)
{
    /* 批量 OUT：先配 MPSIZ/类型，再挂一次接收 */
    OTG_DOEPCTL(1) = ((USB_BULK_MPS << OTG_EPCTL_MPSIZ_POS) & OTG_EPCTL_MPSIZ_MASK) |
                     OTG_EPCTL_USBAEP | OTG_EPCTL_EPTYP_BULK;
    OTG_DOEPINT(1) = 0xFFFFFFFFU;
    ep_out_xfer(1U, USB_BULK_MPS, 1U);
    s_ep1_armed = 1U;

    /* 批量 IN：TXFNUM = 1 */
    OTG_DIEPCTL(1) = ((USB_BULK_MPS << OTG_EPCTL_MPSIZ_POS) & OTG_EPCTL_MPSIZ_MASK) |
                     OTG_EPCTL_USBAEP | OTG_EPCTL_EPTYP_BULK |
                     (1UL << OTG_EPCTL_TXFNUM_POS);
    OTG_DIEPINT(1) = 0xFFFFFFFFU;
}

static void ep2_notify_enable(void)
{
    /* 通知端点：只登记，不使能。核心对未使能端点回 NAK，usbser 接受这一点。 */
    OTG_DIEPCTL(2) = ((USB_NOTIFY_MPS << OTG_EPCTL_MPSIZ_POS) & OTG_EPCTL_MPSIZ_MASK) |
                     OTG_EPCTL_USBAEP | OTG_EPCTL_EPTYP_INTR |
                     (2UL << OTG_EPCTL_TXFNUM_POS);
    OTG_DIEPINT(2) = 0xFFFFFFFFU;
}

/* --------------------------------------------------------- SETUP 处理 */
static void handle_setup(void)
{
    const uint8_t  type = s_setup[0];
    const uint8_t  req  = s_setup[1];
    const uint16_t val  = rd16(&s_setup[2]);
    const uint16_t wlen = rd16(&s_setup[6]);

    if ((type & 0x60U) == 0x00U) {              /* 标准请求 */
        switch (req) {
        case 0x00U:                             /* GET_STATUS */
            s_ep0[0] = 0U; s_ep0[1] = 0U;
            ep0_send(s_ep0, 2U, wlen);
            return;
        case 0x01U:                             /* CLEAR_FEATURE */
        case 0x03U:                             /* SET_FEATURE */
            ep0_status_in();
            return;
        case 0x05U: {                           /* SET_ADDRESS */
            const uint32_t addr = (uint32_t)(val & 0x7FU);
            ep0_status_in();
            OTG_DCFG = (OTG_DCFG & ~OTG_DCFG_DAD_MASK) |
                       ((addr << OTG_DCFG_DAD_POS) & OTG_DCFG_DAD_MASK);
            return;
        }
        case 0x06U: {                           /* GET_DESCRIPTOR */
            const uint8_t dt = (uint8_t)(val >> 8);
            const uint8_t di = (uint8_t)(val & 0xFFU);

            if (dt == 0x01U) {
                ep0_send(s_dev_desc, sizeof(s_dev_desc), wlen);
            } else if (dt == 0x02U) {
                ep0_send(s_cfg_desc, sizeof(s_cfg_desc), wlen);
            } else if (dt == 0x03U) {
                const uint32_t n = build_string(di);
                ep0_send(s_ep0, n, wlen);
            } else {
                goto stall;             /* BOS / 设备限定符：不支持 */
            }
            return;
        }
        case 0x08U:                             /* GET_CONFIGURATION */
            s_ep0[0] = s_ep1_armed;
            ep0_send(s_ep0, 1U, wlen);
            return;
        case 0x09U:                             /* SET_CONFIGURATION */
            if ((val & 0xFFU) != 0U) {
                ep1_enable();
                ep2_notify_enable();
            }
            ep0_status_in();
            return;
        case 0x0AU:                             /* GET_INTERFACE */
            s_ep0[0] = 0U;
            ep0_send(s_ep0, 1U, wlen);
            return;
        case 0x0BU:                             /* SET_INTERFACE */
            ep0_status_in();
            return;
        default:
            goto stall;
        }
    }

    /* CDC 类请求：只认 ACM 那四个 */
    if (((type & 0x60U) == 0x20U)) {
        switch (req) {
        case 0x20U:                             /* SET_LINE_CODING：OUT 7 字节 */
            if (wlen == 0U) {
                ep0_status_in();
                return;
            }
            {
                ep_out_xfer(0U, (wlen > sizeof(s_ep0)) ? sizeof(s_ep0) : wlen, 1U);
                if (ep_out_wait(0U) == 0) {
                    s_ep0_rx_len = wlen;
                    /* dwDTERate 在 s_ep0[0..3]（rx_drain 已经搬进来） */
                    s_bitrate = (uint32_t)s_ep0[0] | ((uint32_t)s_ep0[1] << 8) |
                                ((uint32_t)s_ep0[2] << 16) | ((uint32_t)s_ep0[3] << 24);
                }
                ep0_status_in();
            }
            return;
        case 0x21U:                             /* GET_LINE_CODING：IN 7 字节 */
            s_ep0[0] = (uint8_t)(s_bitrate & 0xFFU);
            s_ep0[1] = (uint8_t)((s_bitrate >> 8) & 0xFFU);
            s_ep0[2] = (uint8_t)((s_bitrate >> 16) & 0xFFU);
            s_ep0[3] = (uint8_t)((s_bitrate >> 24) & 0xFFU);
            s_ep0[4] = 0U;                      /* 1 stop bit */
            s_ep0[5] = 0U;                      /* no parity */
            s_ep0[6] = 8U;                      /* 8 data bits */
            ep0_send(s_ep0, 7U, wlen);
            return;
        case 0x22U:                             /* SET_CONTROL_LINE_STATE */
        case 0x23U:                             /* SEND_BREAK */
            ep0_status_in();
            return;
        default:
            goto stall;
        }
    }

stall:
    /* 没人会问我们要别的：直接 STALL 掉，主机立刻收手 */
    OTG_DIEPCTL(0) |= OTG_EPCTL_STALL;
    OTG_DOEPCTL(0) |= OTG_EPCTL_STALL;
    OTG_DIEPINT(0) = 0xFFFFFFFFU;
    OTG_DOEPINT(0) = 0xFFFFFFFFU;
}

/* ------------------------------------------------------------ 事件泵 */
static void rx_drain(void)
{
    while ((OTG_GINTSTS & OTG_GINTSTS_RXFLVL) != 0U) {
        const uint32_t st = OTG_GRXSTSP;
        const uint32_t ep = (st & OTG_GRXSTSP_EPNUM_MASK) >> OTG_GRXSTSP_EPNUM_POS;
        const uint32_t bc = (st & OTG_GRXSTSP_BCNT_MASK) >> OTG_GRXSTSP_BCNT_POS;
        const uint32_t ps = (st & OTG_GRXSTSP_PKTSTS_MASK) >> OTG_GRXSTSP_PKTSTS_POS;

        if (ps == OTG_PKTSTS_SETUP) {
            fifo_read(s_setup, 8U);
            s_setup_pending = 1U;
        } else if (ps == OTG_PKTSTS_OUT_DATA) {
            if (ep == 0U) {
                const uint32_t n = (bc > sizeof(s_ep0)) ? sizeof(s_ep0) : bc;
                fifo_read(s_ep0, n);
                if (bc > n) {                   /* 多余字节必须从 FIFO 里吃掉 */
                    uint8_t junk[4];
                    uint32_t left = bc - n;
                    while (left > 0U) {
                        const uint32_t chunk = (left > 4U) ? 4U : left;
                        fifo_read(junk, chunk);
                        left -= chunk;
                    }
                }
                s_ep0_rx_len = n;
            } else if (ep == 1U) {
                /* 批量 OUT：进环形缓冲；满了就丢（YMODEM 会因校验失败重传） */
                uint8_t tmp[64];
                const uint32_t n = (bc > sizeof(tmp)) ? sizeof(tmp) : bc;
                fifo_read(tmp, n);
                if (bc > n) {
                    uint8_t junk[4];
                    uint32_t left = bc - n;
                    while (left > 0U) {
                        const uint32_t chunk = (left > 4U) ? 4U : left;
                        fifo_read(junk, chunk);
                        left -= chunk;
                    }
                }
                for (uint32_t i = 0U; i < n; i++) {
                    const uint16_t nx = (uint16_t)((s_ring_head + 1U) & RX_RING_MASK);
                    if (nx == s_ring_tail) {
                        break;                  /* 满：丢后面的字节 */
                    }
                    s_ring[s_ring_head] = tmp[i];
                    s_ring_head = nx;
                }
                s_rx_bytes += n;
            } else {
                uint8_t junk[4];
                uint32_t left = bc;
                while (left > 0U) {
                    const uint32_t chunk = (left > 4U) ? 4U : left;
                    fifo_read(junk, chunk);
                    left -= chunk;
                }
            }
        }
        /* PKTSTS = OUT_DONE / SETUP_DONE：只是"这一包收完了"，无数据可搬 */
    }
}

static void on_bus_reset(void)
{
    s_ep1_armed = 0U;
    s_ring_head = 0U;
    s_ring_tail = 0U;
    OTG_DCFG = (OTG_DCFG & ~OTG_DCFG_DAD_MASK) | OTG_DCFG_DSPD_FS | OTG_DCFG_NZLSOHSK;
    OTG_DOEPINT(0) = 0xFFFFFFFFU;
    OTG_DIEPINT(0) = 0xFFFFFFFFU;
    ep0_rx_setup_arm();
    s_state = (uint8_t)((s_state == BSL_USB_STATE_OFF) ? BSL_USB_STATE_OFF
                                                      : BSL_USB_STATE_READY);
}

static void usb_service(void)
{
    const uint32_t g = OTG_GINTSTS;

    if ((g & OTG_GINTSTS_USBRST) != 0U) {
        OTG_GINTSTS = OTG_GINTSTS_USBRST;
        on_bus_reset();
    }
    if ((g & OTG_GINTSTS_ENUMDNE) != 0U) {
        OTG_GINTSTS = OTG_GINTSTS_ENUMDNE;
        OTG_DCTL &= ~OTG_DCTL_SDIS;
    }
    if ((g & OTG_GINTSTS_USBSUSP) != 0U) {
        OTG_GINTSTS = OTG_GINTSTS_USBSUSP;
        /* 挂起不等于拔线：主机可能只是睡了，不改变状态 */
    }

    rx_drain();

    if (s_setup_pending != 0U) {
        s_setup_pending = 0U;
        OTG_DOEPINT(0) = 0xFFFFFFFFU;
        handle_setup();
        if (s_ep1_armed != 0U) {
            s_state = BSL_USB_STATE_READY;
        }
        ep0_rx_setup_arm();
    }

    /* 批量 OUT 的每包收完都要重挂一次（ep0 的由上面统一挂） */
    if ((s_ep1_armed != 0U) && ((OTG_DOEPINT(1) & OTG_DOEPINT_XFRC) != 0U)) {
        OTG_DOEPINT(1) = OTG_DOEPINT_XFRC;
        ep_out_xfer(1U, USB_BULK_MPS, 1U);
    }
}

/* ------------------------------------------------------------ 核心初始化 */
static void gpio_init(void)
{
    RCC_AHB1ENR |= RCC_AHB1ENR_GPIOBEN;

    /* PB14 = DP、PB15 = DM，AF12，最高速，不用内部上下拉（USB 靠主机的 15K 下拉） */
    BSL_USB_DM_GPIO->MODER = (BSL_USB_DM_GPIO->MODER &
                              ~(0x3UL << (BSL_USB_DM_PIN * 2U))) |
                             (GPIO_MODE_AF << (BSL_USB_DM_PIN * 2U));
    BSL_USB_DP_GPIO->MODER = (BSL_USB_DP_GPIO->MODER &
                              ~(0x3UL << (BSL_USB_DP_PIN * 2U))) |
                             (GPIO_MODE_AF << (BSL_USB_DP_PIN * 2U));

    BSL_USB_DM_GPIO->OSPEEDR = (BSL_USB_DM_GPIO->OSPEEDR &
                                ~(0x3UL << (BSL_USB_DM_PIN * 2U))) |
                               (GPIO_SPEED_VHIGH << (BSL_USB_DM_PIN * 2U));
    BSL_USB_DP_GPIO->OSPEEDR = (BSL_USB_DP_GPIO->OSPEEDR &
                                ~(0x3UL << (BSL_USB_DP_PIN * 2U))) |
                               (GPIO_SPEED_VHIGH << (BSL_USB_DP_PIN * 2U));

    BSL_USB_DM_GPIO->PUPDR &= ~(0x3UL << (BSL_USB_DM_PIN * 2U));
    BSL_USB_DP_GPIO->PUPDR &= ~(0x3UL << (BSL_USB_DP_PIN * 2U));

    /* PB14/PB15 都在 AFR[1]：位偏移 = (引脚 - 8) * 4 */
    BSL_USB_DM_GPIO->AFR[1] = (BSL_USB_DM_GPIO->AFR[1] &
                               ~(0xFUL << ((BSL_USB_DM_PIN - 8U) * 4U))) |
                              ((uint32_t)BSL_USB_AF << ((BSL_USB_DM_PIN - 8U) * 4U));
    BSL_USB_DP_GPIO->AFR[1] = (BSL_USB_DP_GPIO->AFR[1] &
                               ~(0xFUL << ((BSL_USB_DP_PIN - 8U) * 4U))) |
                              ((uint32_t)BSL_USB_AF << ((BSL_USB_DP_PIN - 8U) * 4U));
}

static int core_init(void)
{
    const uint32_t t0 = bsl_time_ms();

    RCC_AHB1ENR |= RCC_AHB1ENR_OTGHSEN;
    bsl_time_delay_ms(2U);          /* 外设时钟起来要几毫秒（参考手册要求） */

    OTG_GINTMSK = 0U;               /* 全轮询：一个 OTG 中断都不要 */

    /* 1) PHY 选择 + 强制设备模式 + 收发转向时间（16 MHz AHB 取 9 偏保守）。
     *    这里不写 CSRST 软复位：本板实测（备份工程 V269/V270，本板 V1.8 复核）
     *    CSRST 置 1 后从不自清，DAP 连续读 40 次恒为 0x80000001，写 0 也清不掉，
     *    一置位就把核心锁在复位态、后面所有寄存器读回全 0。
     *    核心每次 MCU 复位都会跟着复位，直接用它上电/系统复位留下的复位态即可。 */
    OTG_GUSBCFG = (OTG_GUSBCFG & ~(OTG_GUSBCFG_PHYSEL | OTG_GUSBCFG_FHMOD |
                                   OTG_GUSBCFG_TRDT_MASK)) |
                  OTG_GUSBCFG_FDMOD |
                  (9UL << OTG_GUSBCFG_TRDT_POS);

    /* 2) PHY 上电 + 不用 VBUS 感知脚（PB13 被 NAND/WIFI 占着）。
     *    PWRDWN 必须清 0：本板上它=1 时 PHY 停在掉电态，D+ 拉不起来、主机不枚举。 */
    OTG_GCCFG &= ~(OTG_GCCFG_PWRDWN | OTG_GCCFG_VBUSASEN | OTG_GCCFG_VBUSBSEN);
    OTG_GCCFG |= OTG_GCCFG_NOVBUSSENS;

    /* 3) 等 AHB 空闲（复位刚结束时总线可能还在收尾） */
    while ((OTG_GRSTCTL & OTG_GRSTCTL_AHBIDL) == 0U) {
        if (wait_ms_until(t0, USB_TIMEOUT_MS) != 0) {
            return -3;
        }
    }

    /* 4) 全局 AHB：收发 FIFO 空阈值，不开全局中断 */
    OTG_GAHBCFG = OTG_GAHBCFG_TXFELVL | OTG_GAHBCFG_PTXFELVL;

    /* 5) 清 FIFO。TX 用 0x10 = 全部刷。
     *    本板实测 RXFFLSH 同样可能不自清（与 CSRST 一样卡住），而 FIFO 在系统复位后
     *    本来就是空的，所以这一步做成"尽力而为"：等不到就算了，不让它挡后续初始化。 */
    OTG_GRSTCTL |= OTG_GRSTCTL_RXFFLSH;
    {
        const uint32_t tf = bsl_time_ms();
        while ((OTG_GRSTCTL & OTG_GRSTCTL_RXFFLSH) != 0U) {
            if ((uint32_t)(bsl_time_ms() - tf) > 20U) {
                break;
            }
        }
    }
    OTG_GRSTCTL |= OTG_GRSTCTL_TXFFLSH | (0x10UL << OTG_GRSTCTL_TXFNUM_POS);
    {
        const uint32_t tf = bsl_time_ms();
        while ((OTG_GRSTCTL & OTG_GRSTCTL_TXFFLSH) != 0U) {
            if ((uint32_t)(bsl_time_ms() - tf) > 20U) {
                break;
            }
        }
    }

    /* 6) 分配 FIFO（单位是 32 位字）。EP0 从 RX 之后开始，依次往后排 */
    OTG_GRXFSIZ = RX_FIFO_WORDS;
    OTG_HNPTXFSIZ = (EP0_TX_WORDS << 16) | RX_FIFO_WORDS;
    OTG_DIEPTXF(1) = (EP1_TX_WORDS << 16) | (RX_FIFO_WORDS + EP0_TX_WORDS);
    OTG_DIEPTXF(2) = (EP2_TX_WORDS << 16) | (RX_FIFO_WORDS + EP0_TX_WORDS + EP1_TX_WORDS);

    /* 7) 设备配置：全速、地址 0、非零长度状态包正确处理 */
    OTG_DCFG = OTG_DCFG_DSPD_FS | OTG_DCFG_NZLSOHSK;

    /* 8) 清所有挂起中断，EP0 上电即挂 SETUP */
    OTG_DIEPMSK = OTG_DIEPINT_XFRC;
    OTG_DOEPMSK = OTG_DOEPINT_XFRC | OTG_DOEPINT_SETUP;
    OTG_DAINTMSK = (1UL << 0) | (1UL << 16);

    OTG_DIEPCTL(0) = ((USB_EP0_MPS << OTG_EPCTL_MPSIZ_POS) & OTG_EPCTL_MPSIZ_MASK) |
                     OTG_EPCTL_USBAEP | OTG_EPCTL_EPTYP_CTRL;
    OTG_DOEPCTL(0) = ((USB_EP0_MPS << OTG_EPCTL_MPSIZ_POS) & OTG_EPCTL_MPSIZ_MASK) |
                     OTG_EPCTL_USBAEP | OTG_EPCTL_EPTYP_CTRL;

    ep0_rx_setup_arm();

    /* 9) 软连接：撤掉 D+ 上拉断开，主机才看得见我们 */
    OTG_DCTL &= ~OTG_DCTL_SDIS;

    return 0;
}

static void core_deinit(void)
{
    /* 软断开：以后主机不会再枚举这个口 */
    OTG_DCTL |= OTG_DCTL_SDIS;
    bsl_time_delay_ms(2U);

    RCC_AHB1ENR &= ~RCC_AHB1ENR_OTGHSEN;

    /* 引脚还回浮空输入，免得带电插拔时灌电流 */
    BSL_USB_DM_GPIO->MODER &= ~(0x3UL << (BSL_USB_DM_PIN * 2U));
    BSL_USB_DP_GPIO->MODER &= ~(0x3UL << (BSL_USB_DP_PIN * 2U));
    BSL_USB_DM_GPIO->PUPDR &= ~(0x3UL << (BSL_USB_DM_PIN * 2U));
    BSL_USB_DP_GPIO->PUPDR &= ~(0x3UL << (BSL_USB_DP_PIN * 2U));
}

/* --------------------------------------------------------------- 公开 API */
int bsl_usb_start(uint32_t wait_ms)
{
    if (s_state == BSL_USB_STATE_READY) {
        return 0;
    }

    s_ring_head = 0U;
    s_ring_tail = 0U;
    s_setup_pending = 0U;
    s_ep1_armed = 0U;
    s_rx_bytes = 0U;
    s_tx_bytes = 0U;
    s_state = BSL_USB_STATE_OFF;

    if (bsl_board_usb48_init() != 0) {
        s_state = BSL_USB_STATE_NO_CLOCK;
        return -1;
    }

    gpio_init();

    if (core_init() != 0) {
        s_state = BSL_USB_STATE_NO_CLOCK;
        return -3;
    }

    s_state = BSL_USB_STATE_WAIT_HOST;

    {
        const uint32_t t0 = bsl_time_ms();
        while (wait_ms > 0U) {
            usb_service();
            if (s_ep1_armed != 0U) {
                s_state = BSL_USB_STATE_READY;
                return 0;
            }
            if (wait_ms_until(t0, wait_ms) != 0) {
                break;
            }
        }
    }

    return (s_ep1_armed != 0U) ? 0 : -2;
}

void bsl_usb_stop(void)
{
    if (s_state == BSL_USB_STATE_OFF) {
        return;
    }

    core_deinit();
    bsl_board_usb48_off();
    s_state = BSL_USB_STATE_OFF;
    s_ep1_armed = 0U;
}

int bsl_usb_state(void)
{
    return (int)s_state;
}

const char *bsl_usb_state_text(void)
{
    switch (s_state) {
    case BSL_USB_STATE_NO_CLOCK:  return "no-clock";
    case BSL_USB_STATE_WAIT_HOST: return "wait-host";
    case BSL_USB_STATE_READY:     return "ready";
    default:                      return "off";
    }
}

uint32_t bsl_usb_bitrate(void)
{
    return s_bitrate;
}

int bsl_usb_getc(uint32_t timeout_ms)
{
    const uint32_t t0 = bsl_time_ms();

    for (;;) {
        usb_service();

        if (s_ring_tail != s_ring_head) {
            const uint8_t c = s_ring[s_ring_tail];
            s_ring_tail = (uint16_t)((s_ring_tail + 1U) & RX_RING_MASK);
            return (int)c;
        }

        if (s_ep1_armed == 0U) {
            return -2;                  /* 主机撤了配置/复位了 */
        }

        if ((timeout_ms == 0U) || (wait_ms_until(t0, timeout_ms) != 0)) {
            return -1;
        }
    }
}

void bsl_usb_putc(char c)
{
    if (s_ep1_armed == 0U) {
        return;
    }

    s_ep0[0] = (uint8_t)c;
    ep_in_xfer(1U, s_ep0, 1U);
    (void)ep_in_wait(1U);
    s_tx_bytes++;
}

void bsl_usb_rx_flush(void)
{
    s_ring_tail = s_ring_head;
}

uint32_t bsl_usb_rx_bytes(void)
{
    return s_rx_bytes;
}

uint32_t bsl_usb_tx_bytes(void)
{
    return s_tx_bytes;
}
