/**
 * @file    bsl_sd.c
 * @brief   SD 卡（SDIO 1 位）认卡与读块。
 *
 * 与参考工程 bsl_sd.c 的差别，全部有理由：
 *   1. 不接设备树：boot 没有 fdt 层，引脚直接取 bsl_board.h 里的板级常量；
 *   2. 去掉 AP6181（BCM43362）SDIO 功能枚举那一大套：boot 不需要 WiFi；
 *   3. 只留单块读，不实现多块（CMD18）：省掉 DATAEND/CMD12 状态机，
 *      12 MHz 下每块约 0.6 ms，几百 KB 的升级包完全可以接受；
 *   4. 延时用 DWT->CYCCNT，不再依赖 i2c 的忙等函数（boot 没有 i2c 之外的用户）。
 *
 * 认卡顺序与参考工程一致（那套顺序是上板校准过的）：
 *   CMD0 → CMD8 → CMD55/ACMD41 → CMD2 → CMD3 → CMD9 → CMD7 →（SDSC）CMD16
 * 特别注意 CMD9 要在 CMD7 之前：本板实测选中后再发 CMD9 会等不到响应，
 * 而 CMD9 在 stby 态本来就合法。
 */
#include "bsl_sd.h"

#include <stddef.h>

#include "bsl_board.h"
#include "stm32f4_regs.h"

#define SD_BLOCK_WORDS      128U          /* 512 B / 4 */
#define SD_CMD_TIMEOUT_US   20000U
#define SD_DATA_TIMEOUT_US  400000U
#define SD_INIT_DIV         118U          /* 48 MHz / (118+2) = 400 kHz，认卡上限 */
#define SD_RUN_DIV          2U            /* 48 MHz / (2+2)   = 12 MHz */

static uint8_t  s_type;      /* 0 无卡，1 SDSC，2 SDHC/SDXC */
static uint8_t  s_present;
static uint8_t  s_inited;
static uint8_t  s_dwt_ready;
static uint32_t s_blocks;
static uint32_t s_rca;
static uint8_t  s_hw_on;     /* SDIO 的 APB2 时钟是否已被本驱动打开 */

/* ------------------------------------------------------------ 微秒延时 */

static void sd_dwt_init(void)
{
    if (s_dwt_ready != 0U) {
        return;
    }
    DEMCR |= DEMCR_TRCENA;
    DWT_CYCCNT = 0U;
    DWT_CTRL |= DWT_CTRL_CYCCNTENA;
    s_dwt_ready = 1U;
}

static void sd_delay_us(uint32_t us)
{
    const uint32_t start = DWT_CYCCNT;
    const uint32_t ticks = us * (BSL_SYSCLK_HZ / 1000000UL);

    while ((uint32_t)(DWT_CYCCNT - start) < ticks) {
        /* 忙等：认卡阶段本来就没有别的活可干 */
    }
}

static int sd_wait_flag(uint32_t mask, uint32_t timeout_us)
{
    const uint32_t start = DWT_CYCCNT;
    const uint32_t budget = timeout_us * (BSL_SYSCLK_HZ / 1000000UL);

    while ((SDIO->STA & mask) == 0U) {
        if ((uint32_t)(DWT_CYCCNT - start) > budget) {
            return -1;
        }
    }
    return 0;
}

/* --------------------------------------------------------------- 引脚 */

static void gpio_config_af(gpio_regs_t *port, uint8_t pin, uint8_t af, uint8_t pull)
{
    port->MODER = (port->MODER & ~(0x3UL << (pin * 2U))) | (GPIO_MODE_AF << (pin * 2U));
    port->OTYPER &= ~(1UL << pin);
    port->OSPEEDR = (port->OSPEEDR & ~(0x3UL << (pin * 2U))) | (GPIO_SPEED_VHIGH << (pin * 2U));
    port->PUPDR = (port->PUPDR & ~(0x3UL << (pin * 2U))) | ((uint32_t)pull << (pin * 2U));
    const uint32_t idx = (pin < 8U) ? 0U : 1U;
    const uint32_t shift = (pin % 8U) * 4U;
    port->AFR[idx] = (port->AFR[idx] & ~(0xFUL << shift)) | ((uint32_t)af << shift);
}

/* --------------------------------------------------------------- 命令 */

/* resp_kind：0 无响应，1 短响应（48 bit），3 长响应（136 bit）。
 * check_crc=0 只对 R3（ACMD41）放开——命令线噪声的表现就是 CCRCFAIL，
 * 放过它等于把错当成对。 */
static int sd_cmd(uint8_t idx, uint32_t arg, uint8_t resp_kind, int check_crc,
                  uint32_t *resp)
{
    uint32_t cmd;

    SDIO->ICR = SDIO_ICR_CLEAR_ALL;
    SDIO->ARG = arg;
    cmd = (uint32_t)idx | SDIO_CMD_CPSMEN;
    if (resp_kind != 0U) {
        cmd |= SDIO_CMD_WAITRESP_0;
        if (resp_kind == 3U) {
            cmd |= SDIO_CMD_WAITRESP_1;
        }
    }
    SDIO->CMD = cmd;

    if (resp_kind == 0U) {
        if (sd_wait_flag(SDIO_STA_CMDSENT, SD_CMD_TIMEOUT_US) != 0) {
            return BSL_SD_ERR_BUS;
        }
    } else {
        if (sd_wait_flag(SDIO_STA_CMDREND | SDIO_STA_CTIMEOUT | SDIO_STA_CCRCFAIL,
                         SD_CMD_TIMEOUT_US) != 0) {
            return BSL_SD_ERR_BUS;
        }
        if ((SDIO->STA & SDIO_STA_CTIMEOUT) != 0U) {
            return BSL_SD_ERR_BUS;
        }
        if ((check_crc != 0) && ((SDIO->STA & SDIO_STA_CCRCFAIL) != 0U)) {
            return BSL_SD_ERR_BUS;
        }
    }
    if (resp != NULL) {
        resp[0] = SDIO->RESP1;
        resp[1] = SDIO->RESP2;
        resp[2] = SDIO->RESP3;
        resp[3] = SDIO->RESP4;
    }
    SDIO->ICR = SDIO_ICR_CLEAR_ALL;
    return BSL_SD_OK;
}

/* 上电完成：CMD55 + ACMD41 直到卡把 busy 位放下。
 * 带 HCS（bit30）时 HC 卡才回 1；不带时按 SDSC 认。 */
static int sd_power_up(int high_capacity)
{
    const uint32_t arg = (high_capacity != 0) ? 0x40FF8000UL : 0x00FF8000UL;
    uint32_t resp[4];

    for (unsigned i = 0U; i < 500U; i++) {
        if (sd_cmd(55U, 0U, 1U, 1, resp) != BSL_SD_OK) {
            return BSL_SD_ERR_BUS;
        }
        if (sd_cmd(41U, arg, 1U, 0, resp) != BSL_SD_OK) {
            sd_delay_us(1000U);
            continue;
        }
        if ((resp[0] & 0x80000000UL) != 0U) {
            return BSL_SD_OK;
        }
        sd_delay_us(1000U);
    }
    return BSL_SD_ERR_NOCARD;
}

static int sd_read_csd(void)
{
    uint32_t resp[4];
    const int rc = sd_cmd(9U, s_rca << 16, 3U, 1, resp);

    if (rc != BSL_SD_OK) {
        return rc;
    }
    /* CSD v1（≤2 GB）不承诺容量：报错数比报错容量更危险，这里如实返回 0 */
    if (((resp[0] >> 30) & 0x3U) == 0U) {
        s_blocks = 0U;
        return BSL_SD_OK;
    }
    /* CSD v2：C_SIZE 位 [69:48]，容量 = (C_SIZE + 1) * 512 KB */
    const uint32_t c_size = ((resp[1] & 0x3FUL) << 16) | (resp[2] >> 16);
    s_blocks = (c_size + 1UL) << 10;
    return BSL_SD_OK;
}

static int sd_card_init(void)
{
    uint32_t resp[4];
    int high_capacity = 0;
    int rc;

    /* CMD0：不管上电时卡在什么状态，先送进 idle */
    if (sd_cmd(0U, 0U, 0U, 0, NULL) != BSL_SD_OK) {
        return BSL_SD_ERR_NOCARD;
    }
    /* CMD8：v2 卡原样回 0x1AA；超时就是老卡（SDSC），继续走不带 HCS 的路径 */
    if (sd_cmd(8U, 0x1AAUL, 1U, 0, resp) == BSL_SD_OK &&
        ((resp[0] & 0xFFFUL) == 0x1AAUL)) {
        high_capacity = 1;
    }
    rc = sd_power_up(high_capacity);
    if (rc != BSL_SD_OK) {
        return rc;
    }
    rc = sd_cmd(2U, 0U, 3U, 1, resp);          /* CID，仅为进入 ident 态 */
    if (rc != BSL_SD_OK) {
        return rc;
    }
    rc = sd_cmd(3U, 0U, 1U, 1, resp);          /* RCA 在 RESP1 高 16 位 */
    if (rc != BSL_SD_OK) {
        return rc;
    }
    s_rca = (resp[0] >> 16) & 0xFFFFUL;
    if (s_rca == 0U) {
        return BSL_SD_ERR_BUS;
    }
    rc = sd_read_csd();
    if (rc != BSL_SD_OK) {
        return rc;
    }
    rc = sd_cmd(7U, s_rca << 16, 1U, 1, resp); /* 选中卡 */
    if (rc != BSL_SD_OK) {
        return rc;
    }
    s_type = (uint8_t)((high_capacity != 0) ? 2U : 1U);
    if (high_capacity == 0) {
        /* SDSC 的块长默认不一定是 512，读块前必须显式设一次 */
        rc = sd_cmd(16U, BSL_SD_BLOCK_BYTES, 1U, 1, resp);
        if (rc != BSL_SD_OK) {
            return rc;
        }
    }
    return BSL_SD_OK;
}

/* --------------------------------------------------------------- 接口 */

int bsl_sd_init(void)
{
    int rc;

    if (s_inited != 0U) {
        return BSL_SD_OK;
    }

    sd_dwt_init();
    /* SDIO 内核时钟 = PLL48CK，必须先把 PLL 跑起来（不改 SYSCLK） */
    bsl_board_pll48_init();

    gpio_config_af(BSL_SD_CLK_GPIO, BSL_SD_CLK_PIN, BSL_SD_AF, GPIO_PULL_NONE);
    gpio_config_af(BSL_SD_CMD_GPIO, BSL_SD_CMD_PIN, BSL_SD_AF, GPIO_PULL_UP);
    gpio_config_af(BSL_SD_D0_GPIO, BSL_SD_D0_PIN, BSL_SD_AF, GPIO_PULL_UP);

    RCC_APB2ENR |= RCC_APB2ENR_SDIOEN;
    s_hw_on = 1U;
    (void)RCC_APB2ENR;                                  /* 读回一次，等时钟稳定 */

    /* 先上电再开卡时钟，顺序与参考手册的卡初始化流程一致 */
    SDIO->POWER = SDIO_POWER_PWRCTRL;
    SDIO->CLKCR = SD_INIT_DIV | SDIO_CLKCR_CLKEN | SDIO_CLKCR_WIDBUS_1;
    sd_delay_us(2000U);                                 /* 74 个 SDIOCLK + 上电爬坡 */

    rc = sd_card_init();
    if (rc != BSL_SD_OK) {
        /* 认卡失败要把硬件收回干净状态：留着 CLKEN/POWER 直接重试，
         * 卡可能停在上一次的传输态，第二次 CMD0 也救不回来。 */
        SDIO->CLKCR = 0U;
        SDIO->POWER = 0U;
        s_present = 0U;
        s_type = 0U;
        s_blocks = 0U;
        s_rca = 0U;
        s_inited = 0U;                                  /* 允许下次重试 */
        return rc;
    }

    /* 认到卡后一次写到 12 MHz。必须"一次写全"：先清 CLKEN 再回写会把时钟
     * 停在半路，之后的 CMD17 就挂死在 CMDACT 上（参考工程实测过）。 */
    SDIO->CLKCR = SD_RUN_DIV | SDIO_CLKCR_CLKEN | SDIO_CLKCR_HWFC_EN |
                  SDIO_CLKCR_WIDBUS_1;
    s_present = 1U;
    s_inited = 1U;
    return BSL_SD_OK;
}

void bsl_sd_deinit(void)
{
    /* 只在"本驱动真的打开过 SDIO 时钟"时才碰它的寄存器：
     * 时钟没开就访问外设寄存器是给启动流程添未知风险，而这条路径
     * （boot 没用过 SD 卡就直接跳 app）是最常见的正常启动路径。 */
    if (s_hw_on != 0U) {
        SDIO->CLKCR = 0U;
        SDIO->POWER = 0U;
    }
    s_present = 0U;
    s_type    = 0U;
    s_blocks  = 0U;
    s_rca     = 0U;
    s_inited  = 0U;                                     /* 下次调用从头认卡 */
}

int bsl_sd_present(void)
{
    return (s_present != 0U) ? 1 : 0;
}

uint8_t bsl_sd_card_type(void)
{
    return s_type;
}

uint32_t bsl_sd_blocks(void)
{
    return s_blocks;
}

int bsl_sd_read_block(uint32_t lba, void *buf)
{
    uint32_t *out = (uint32_t *)buf;
    uint32_t got = 0U;
    uint32_t arg;

    if (buf == NULL) {
        return BSL_SD_ERR_PARAM;
    }
    if (s_present == 0U) {
        return BSL_SD_ERR_NOCARD;
    }

    arg = (s_type == 2U) ? lba : (lba * BSL_SD_BLOCK_BYTES);

    SDIO->DTIMER = 0xFFFFFFFFUL;
    SDIO->DLEN = BSL_SD_BLOCK_BYTES;
    /* DTDIR=1 表示"卡 -> 控制器"，漏了这一位数据通路会反过来当成写块 */
    SDIO->DCTRL = (9UL << SDIO_DCTRL_DBLOCKSIZE_POS) | SDIO_DCTRL_DTDIR |
                  SDIO_DCTRL_DTEN;

    if (sd_cmd(17U, arg, 1U, 1, NULL) != BSL_SD_OK) {
        SDIO->DCTRL &= ~SDIO_DCTRL_DTEN;
        /* 命令都没走通，说明卡的最后状态不可信：作废缓存，下一位调用方重新认卡 */
        s_present = 0U;
        s_inited  = 0U;
        return BSL_SD_ERR_BUS;
    }

    /* 读 FIFO 用轮询而不是 DMA：一块 512 B 只有 128 个字，
     * DMA 的启动/中断成本比省下的 CPU 还大，出错还要多查一套状态 */
    while (got < SD_BLOCK_WORDS) {
        if ((SDIO->STA & (SDIO_STA_RXOVERR | SDIO_STA_DCRCFAIL |
                          SDIO_STA_DTIMEOUT | SDIO_STA_STBITERR)) != 0U) {
            SDIO->DCTRL &= ~SDIO_DCTRL_DTEN;
            s_present = 0U;                  /* 拔插卡/接触不良后必须能重新认卡 */
            s_inited  = 0U;
            return BSL_SD_ERR_DATA;
        }
        if ((SDIO->STA & SDIO_STA_RXDAVL) != 0U) {
            out[got++] = SDIO->FIFO;
        }
    }

    (void)sd_wait_flag(SDIO_STA_DATAEND, SD_DATA_TIMEOUT_US);
    SDIO->DCTRL &= ~SDIO_DCTRL_DTEN;
    SDIO->ICR = SDIO_ICR_CLEAR_ALL;
    return BSL_SD_OK;
}

int bsl_sd_read(uint32_t lba, void *buf, uint32_t blocks)
{
    uint8_t *p = (uint8_t *)buf;

    if ((buf == NULL) || (blocks == 0U)) {
        return (buf == NULL) ? BSL_SD_ERR_PARAM : BSL_SD_OK;
    }
    for (uint32_t i = 0U; i < blocks; i++) {
        const int rc = bsl_sd_read_block(lba + i, p + (i * BSL_SD_BLOCK_BYTES));
        if (rc != BSL_SD_OK) {
            return rc;
        }
    }
    return BSL_SD_OK;
}
