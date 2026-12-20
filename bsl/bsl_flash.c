/**
 * @file    bsl_flash.c
 */
#include "bsl_flash.h"
#include "bsl_pvd.h"
#include "stm32f4_regs.h"

#define FLASH_WAIT_LOOPS 2000000UL

static int flash_wait_done(void)
{
    uint32_t guard = FLASH_WAIT_LOOPS;
    while ((FLASH_SR & FLASH_SR_BSY) != 0U) {
        if (--guard == 0U) {
            return -1;
        }
    }
    if ((FLASH_SR & FLASH_SR_ERRORS) != 0U) {
        FLASH_SR = FLASH_SR_ERRORS; /* 写 1 清标志 */
        return -2;
    }
    return 0;
}

void bsl_flash_unlock(void)
{
    if ((FLASH_CR & FLASH_CR_LOCK) != 0U) {
        FLASH_KEYR = FLASH_KEY1;
        FLASH_KEYR = FLASH_KEY2;
    }
}

void bsl_flash_lock(void)
{
    FLASH_CR |= FLASH_CR_LOCK;
}

int bsl_flash_erase_sector(uint32_t snb)
{
    int rc;

    /* 掉电闸门：擦一个 128 KB 扇区要 1-2 s，中途掉电就留半个槽 */
    if (bsl_pvd_ok() == 0) {
        return -3;
    }
    if (flash_wait_done() != 0) {
        return -1;
    }
    FLASH_SR = FLASH_SR_EOP | FLASH_SR_ERRORS;

    FLASH_CR &= ~FLASH_CR_SNB_MASK;
    FLASH_CR |= ((snb << FLASH_CR_SNB_POS) & FLASH_CR_SNB_MASK);
    FLASH_CR |= FLASH_CR_PSIZE_X8;
    FLASH_CR |= FLASH_CR_SER;
    FLASH_CR |= FLASH_CR_STRT;

    rc = flash_wait_done();

    FLASH_CR &= ~FLASH_CR_SER;
    FLASH_CR &= ~FLASH_CR_SNB_MASK;
    return rc;
}

int bsl_flash_erase_sectors(uint32_t first, uint32_t last)
{
    for (uint32_t snb = first; snb <= last; snb++) {
        const int rc = bsl_flash_erase_sector(snb);
        if (rc != 0) {
            return rc;
        }
    }
    return 0;
}

int bsl_flash_write(uint32_t addr, const uint8_t *src, uint32_t len)
{
    int rc = 0;

    if (bsl_pvd_ok() == 0) {
        return -3;
    }
    if (flash_wait_done() != 0) {
        return -1;
    }
    FLASH_SR = FLASH_SR_EOP | FLASH_SR_ERRORS;
    FLASH_CR |= FLASH_CR_PSIZE_X8;
    FLASH_CR |= FLASH_CR_PG;

    for (uint32_t i = 0U; i < len; i++) {
        /* 每 256 字节复查一次电压：编程耗时随容量线性增长，
         * 只在入口检查挡不住"传输到一半电源掉了" */
        if (((i & 0xFFU) == 0U) && (bsl_pvd_ok() == 0)) {
            rc = -3;
            break;
        }
        *(volatile uint8_t *)(addr + i) = src[i];
        if (flash_wait_done() != 0) {
            rc = -2;
            break;
        }
    }

    FLASH_CR &= ~FLASH_CR_PG;
    return rc;
}

void bsl_flash_read(uint32_t addr, uint8_t *dst, uint32_t len)
{
    const volatile uint8_t *src = (const volatile uint8_t *)addr;
    for (uint32_t i = 0U; i < len; i++) {
        dst[i] = src[i];
    }
}

int bsl_flash_wrp_run_area(void)
{
    /* v1.9：运行区 = S0-S3（64 KB）。把 nWRP 字段右移到 bit0 再判，
     * 不能先 &= 掩码再和 0xF 比——那样比的是 OPTCR 的 bit4..7，恒为 0。 */
    const uint32_t nwrp = (FLASH_OPTCR >> FLASH_OPTCR_NWRP_S0_S3_POS) & 0xFUL;
    return (nwrp == 0U) ? 1 : 0;
}

int bsl_flash_wrp_stage_area(void)
{
    /* v1.9：暂存区 = S4，即 nWRP[4] */
    const uint32_t nwrp = (FLASH_OPTCR >> FLASH_OPTCR_NWRP_S0_S3_POS) & 0x1FUL;
    return ((nwrp & 0x10UL) == 0U) ? 1 : 0;
}

int bsl_flash_wrp_s0_s3(void)
{
    /* boot 区（S0-S4）全保护：nWRP[4:0] 全 0。位为 0 = 该扇区写保护。 */
    const uint32_t nwrp = (FLASH_OPTCR >> FLASH_OPTCR_NWRP_S0_S3_POS) & 0x1FUL;
    return (nwrp == 0U) ? 1 : 0;
}

