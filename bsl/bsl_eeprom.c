/**
 * @file    bsl_eeprom.c
 * @brief   AT24C02 位操作 I2C 驱动（只做主模式、单主、100 kHz）。
 */
#include "bsl_eeprom.h"
#include "bsl_board.h"
#include "bsl_time.h"

#define SCL_PORT    BSL_EEPROM_SCL_GPIO
#define SCL_PIN     BSL_EEPROM_SCL_PIN
#define SDA_PORT    BSL_EEPROM_SDA_GPIO
#define SDA_PIN     BSL_EEPROM_SDA_PIN

/* 半位周期 ~5 us（100 kHz）。HSI 16 MHz，volatile 空转每圈约 4-5 个周期。 */
#define I2C_DLY_LOOPS 12U

/* AT24C02 内部写周期最大 5 ms */
#define I2C_WRITE_CYCLE_MS 5U

static void dly(void)
{
    for (volatile uint32_t i = 0U; i < I2C_DLY_LOOPS; i++) {
        /* 空转，只做延时 */
    }
}

static void pin_od_out(gpio_regs_t *port, uint32_t pin)
{
    const uint32_t sh = pin * 2U;
    port->OTYPER  |= (1UL << pin);                    /* 开漏 */
    port->OSPEEDR |= (0x3UL << sh);                   /* 高速，边沿够陡 */
    port->PUPDR   &= ~(0x3UL << sh);                  /* 板上已有 4.7K 上拉 */
    port->MODER    = (port->MODER & ~(0x3UL << sh)) | (GPIO_MODE_OUTPUT << sh);
    port->BSRR     = (1UL << pin);                    /* ODR=1：释放总线 */
}

static void scl_write(uint32_t level)
{
    SCL_PORT->BSRR = level ? (1UL << SCL_PIN) : (1UL << (SCL_PIN + 16U));
}

static void sda_write(uint32_t level)
{
    SDA_PORT->BSRR = level ? (1UL << SDA_PIN) : (1UL << (SDA_PIN + 16U));
}

static uint32_t sda_read(void)
{
    const uint32_t sh = SDA_PIN * 2U;
    const uint32_t moder = SDA_PORT->MODER;
    uint32_t v;

    SDA_PORT->MODER = moder & ~(0x3UL << sh);         /* 输入 */
    dly();
    v = (SDA_PORT->IDR >> SDA_PIN) & 1UL;
    SDA_PORT->MODER = (moder & ~(0x3UL << sh)) | (GPIO_MODE_OUTPUT << sh);
    return v;
}

static void i2c_start(void)
{
    sda_write(1U);
    scl_write(1U);
    dly();
    sda_write(0U);      /* SCL 高时 SDA 下降 = START */
    dly();
    scl_write(0U);
    dly();
}

static void i2c_stop(void)
{
    sda_write(0U);
    dly();
    scl_write(1U);
    dly();
    sda_write(1U);      /* SCL 高时 SDA 上升 = STOP */
    dly();
}

/** @return 0 = 收到 ACK；-1 = NACK */
static int i2c_write_byte(uint8_t byte)
{
    for (uint32_t i = 0U; i < 8U; i++) {
        sda_write(((uint32_t)byte >> (7U - i)) & 1UL);
        dly();
        scl_write(1U);
        dly();
        scl_write(0U);
    }

    sda_write(1U);      /* 释放 SDA，读从机应答 */
    dly();
    scl_write(1U);
    dly();
    const uint32_t ack = sda_read();
    scl_write(0U);
    dly();

    return (ack == 0UL) ? 0 : -1;
}

static uint8_t i2c_read_byte(int send_ack)
{
    uint8_t byte = 0U;

    sda_write(1U);      /* 主机释放数据线 */
    for (uint32_t i = 0U; i < 8U; i++) {
        dly();
        scl_write(1U);
        dly();
        byte = (uint8_t)((byte << 1) | (uint8_t)sda_read());
        scl_write(0U);
    }

    sda_write(send_ack ? 0U : 1U);   /* ACK = 拉低；最后一字节 NACK */
    dly();
    scl_write(1U);
    dly();
    scl_write(0U);
    sda_write(1U);
    dly();

    return byte;
}

void bsl_eeprom_init(void)
{
    pin_od_out(SCL_PORT, SCL_PIN);
    pin_od_out(SDA_PORT, SDA_PIN);

    /* 解卡：从机若在传输中途掉电，可能把 SDA 拉死；补 9 个时钟 + STOP 让它复位 */
    for (uint32_t i = 0U; i < 9U; i++) {
        scl_write(0U);
        dly();
        scl_write(1U);
        dly();
    }
    i2c_stop();
}

static int i2c_probe(void)
{
    i2c_start();
    const int ack = i2c_write_byte((uint8_t)(BSL_EEPROM_ADDR << 1));
    i2c_stop();
    return ack;
}

int bsl_eeprom_present(void)
{
    return (i2c_probe() == 0) ? 0 : -2;
}

static int eeprom_write_page(uint8_t mem, const uint8_t *buf, uint16_t len)
{
    i2c_start();
    if (i2c_write_byte((uint8_t)(BSL_EEPROM_ADDR << 1)) != 0) {
        i2c_stop();
        return -2;
    }
    if (i2c_write_byte(mem) != 0) {
        i2c_stop();
        return -2;
    }
    for (uint16_t i = 0U; i < len; i++) {
        if (i2c_write_byte(buf[i]) != 0) {
            i2c_stop();
            return -2;
        }
    }
    i2c_stop();
    return 0;
}

int bsl_eeprom_read(uint8_t addr, uint8_t *buf, uint16_t len)
{
    if ((buf == 0) || (len == 0U) ||
        ((uint32_t)addr + len > BSL_EEPROM_SIZE)) {
        return -3;
    }

    /* 哑写：只发字地址、不发数据，再 repeated START 切读 */
    i2c_start();
    if (i2c_write_byte((uint8_t)(BSL_EEPROM_ADDR << 1)) != 0) {
        i2c_stop();
        return -2;
    }
    if (i2c_write_byte(addr) != 0) {
        i2c_stop();
        return -2;
    }

    i2c_start();
    if (i2c_write_byte((uint8_t)((BSL_EEPROM_ADDR << 1) | 1U)) != 0) {
        i2c_stop();
        return -2;
    }
    for (uint16_t i = 0U; i < len; i++) {
        buf[i] = i2c_read_byte((i + 1U) < len);
    }
    i2c_stop();
    return 0;
}

int bsl_eeprom_write(uint8_t addr, const uint8_t *buf, uint16_t len)
{
    if ((buf == 0) || (len == 0U) ||
        ((uint32_t)addr + len > BSL_EEPROM_SIZE)) {
        return -3;
    }

    uint8_t mem = addr;
    uint16_t left = len;
    const uint8_t *p = buf;

    while (left > 0U) {
        const uint16_t page_left = (uint16_t)(BSL_EEPROM_PAGE - (mem % BSL_EEPROM_PAGE));
        const uint16_t chunk = (left < page_left) ? left : page_left;

        const int rc = eeprom_write_page(mem, p, chunk);
        if (rc != 0) {
            return rc;
        }
        bsl_time_delay_ms(I2C_WRITE_CYCLE_MS);  /* 等内部写完成，否则下一帧被 NACK */

        mem  = (uint8_t)(mem + chunk);
        p   += chunk;
        left = (uint16_t)(left - chunk);
    }
    return 0;
}
