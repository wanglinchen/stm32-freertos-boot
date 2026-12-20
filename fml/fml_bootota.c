/**
 * @file    fml_bootota.c
 *
 * 这里有两段截然不同的代码，别混在一起改：
 *   1) 普通 Flash 代码（收包、查状态、写 EEPROM）—— 随便调用 bsl_*；
 *   2) RAM 常驻拷贝器 fml_bootota_copy_ram —— 一旦开始擦 S0-S3，
 *      任何还留在 Flash 里的函数（包括 bsl_flash、bsl_uart、printf 风格打印）
 *      都会在自己的下一次取指时消失。所以它：
 *        - 不调用任何外部函数（擦写原语全部内联自写）；
 *        - 用 section(".data") 把自己放进初始化数据段，靠启动时的 .data 拷贝进 RAM；
 *        - 成功后不返回，直接装新镜像的 MSP/PC 跳过去。
 *      `nm` 里它的地址必须落在 0x2000_xxxx，落在 0x0800_xxxx 就说明放错了。
 */
#include "fml_bootota.h"

#include "bsl_eeprom.h"
#include "bsl_flash.h"
#include "bsl_led.h"
#include "bsl_time.h"
#include "bsl_uart.h"
#include "fml_meta.h"
#include "stm32f4_regs.h"

typedef struct {
    uint32_t magic;
    uint16_t ver;
    uint16_t crc16;
} pend_rec_t;

_Static_assert(sizeof(pend_rec_t) == FML_BOOTOTA_PEND_SIZE, "pending 记录必须是 8 字节");

/* ------------------------------------------------------------------ 记录 */

int fml_bootota_pending(uint16_t *ver)
{
    pend_rec_t rec;

    if (ver == 0) {
        return -2;
    }
    *ver = 0U;

    if (bsl_eeprom_read(FML_BOOTOTA_PEND_ADDR, (uint8_t *)&rec, sizeof(rec)) != 0) {
        return -2;
    }
    if (rec.magic != FML_BOOTOTA_PEND_MAGIC) {
        return -1;
    }
    if (fml_meta_crc16((const uint8_t *)&rec, FML_BOOTOTA_PEND_CRC_SPAN) != rec.crc16) {
        return -1;
    }
    *ver = rec.ver;
    return 0;
}

int fml_bootota_set_pending(uint16_t ver)
{
    pend_rec_t rec;

    rec.magic = FML_BOOTOTA_PEND_MAGIC;
    rec.ver   = ver;
    rec.crc16 = fml_meta_crc16((const uint8_t *)&rec, FML_BOOTOTA_PEND_CRC_SPAN);

    if (bsl_eeprom_write(FML_BOOTOTA_PEND_ADDR, (const uint8_t *)&rec, sizeof(rec)) != 0) {
        return -2;
    }
    return 0;
}

int fml_bootota_clear_pending(void)
{
    uint8_t zero[FML_BOOTOTA_PEND_SIZE];

    for (uint32_t i = 0U; i < sizeof(zero); i++) {
        zero[i] = 0U;
    }
    if (bsl_eeprom_write(FML_BOOTOTA_PEND_ADDR, zero, (uint16_t)sizeof(zero)) != 0) {
        return -2;
    }
    return 0;
}

/* ------------------------------------------------------------- RAM 拷贝器 */

#define RAM_WAIT_GUARD 4000000UL

/**
 * @brief 擦 S0-S3（运行区 64 KB）、把暂存区 payload 搬到运行区、逐字回读比对，
 *        成功后直接跳新镜像。
 *
 * @param dst 运行区起点（0x08000000）
 * @param src 暂存区 payload 起点（0x08010080）
 * @param len payload 字节数（4 字节对齐）
 * @return 只有失败才返回：0xE1 电压低、0xE2 擦除错、0xE3 写错、0xE4 回读不一致
 */
__attribute__((noinline, section(".ramfunc")))
uint32_t fml_bootota_copy_ram(uint32_t dst, uint32_t src, uint32_t len)
{
    uint32_t guard;
    uint32_t i;

    /* ---- 解锁 ---- */
    if ((FLASH_CR & FLASH_CR_LOCK) != 0U) {
        FLASH_KEYR = FLASH_KEY1;
        FLASH_KEYR = FLASH_KEY2;
    }

    /* ---- 擦运行区（v1.9：S0-S3，64 KB，扇区号跟随分区宏） ---- */
    for (uint32_t snb = FML_BOOT_RUN_SECTOR_FIRST; snb <= FML_BOOT_RUN_SECTOR_LAST; snb++) {
        if ((PWR_CSR & PWR_CSR_PVDO) != 0U) {
            FLASH_CR |= FLASH_CR_LOCK;
            return 0xE1U;
        }
        guard = RAM_WAIT_GUARD;
        while (((FLASH_SR & FLASH_SR_BSY) != 0U) && (--guard != 0U)) {
        }
        if (guard == 0U) {
            FLASH_CR |= FLASH_CR_LOCK;
            return 0xE2U;
        }
        FLASH_SR = FLASH_SR_EOP | FLASH_SR_ERRORS;

        FLASH_CR &= ~FLASH_CR_SNB_MASK;
        FLASH_CR |= ((snb << FLASH_CR_SNB_POS) & FLASH_CR_SNB_MASK);
        FLASH_CR |= FLASH_CR_PSIZE_X8;
        FLASH_CR |= FLASH_CR_SER;
        FLASH_CR |= FLASH_CR_STRT;

        guard = RAM_WAIT_GUARD;
        while (((FLASH_SR & FLASH_SR_BSY) != 0U) && (--guard != 0U)) {
        }
        FLASH_CR &= ~FLASH_CR_SER;
        FLASH_CR &= ~FLASH_CR_SNB_MASK;
        if ((guard == 0U) || ((FLASH_SR & FLASH_SR_ERRORS) != 0U)) {
            FLASH_SR = FLASH_SR_ERRORS;
            FLASH_CR |= FLASH_CR_LOCK;
            return 0xE2U;
        }
    }
    FLASH_SR = FLASH_SR_EOP | FLASH_SR_ERRORS;

    /* ---- 按 32 位编程 ---- */
    FLASH_CR |= FLASH_CR_PSIZE_X32;
    FLASH_CR |= FLASH_CR_PG;

    for (i = 0U; i < len; i += 4U) {
        if (((i & 0x3FFU) == 0U) && ((PWR_CSR & PWR_CSR_PVDO) != 0U)) {
            FLASH_CR &= ~FLASH_CR_PG;
            FLASH_CR |= FLASH_CR_LOCK;
            return 0xE3U;
        }
        *(volatile uint32_t *)(dst + i) = *(const volatile uint32_t *)(src + i);

        guard = RAM_WAIT_GUARD;
        while (((FLASH_SR & FLASH_SR_BSY) != 0U) && (--guard != 0U)) {
        }
        if ((guard == 0U) || ((FLASH_SR & FLASH_SR_ERRORS) != 0U)) {
            FLASH_SR = FLASH_SR_ERRORS;
            FLASH_CR &= ~FLASH_CR_PG;
            FLASH_CR |= FLASH_CR_LOCK;
            return 0xE3U;
        }
    }

    FLASH_CR &= ~FLASH_CR_PG;
    FLASH_CR |= FLASH_CR_LOCK;

    /* ---- 回读比对：写成功不等于内容对 ---- */
    for (i = 0U; i < len; i += 4U) {
        if (*(const volatile uint32_t *)(dst + i) != *(const volatile uint32_t *)(src + i)) {
            return 0xE4U;
        }
    }

    /* ---- 不返回：调用者所在的那片 Flash 已经换成新镜像了 ---- */
    SCB_VTOR = dst;
    {
        const uint32_t sp = *(const volatile uint32_t *)dst;
        const uint32_t pc = *(const volatile uint32_t *)(dst + 4U);

        __asm volatile ("msr msp, %0" : : "r" (sp));
        __asm volatile ("dsb");
        __asm volatile ("isb");
        __asm volatile ("bx %0" : : "r" (pc));
    }

    return 0xEEU;      /* 不可达；保留返回值以避免 noreturn 与内联汇编冲突 */
}

/* ------------------------------------------------------------- 收包 / 闸门 */

int fml_bootota_stage_check(fml_image_info_t *info)
{
    /* 暂存区里的 payload 是要搬到 0x08000000 去执行的，
     * 所以 Reset 向量必须落在运行区，而不是暂存区自身。 */
    return fml_image_check_vec(FML_BOOT_STAGE_BASE, FML_BOOT_STAGE_SIZE, info,
                               FML_BOOT_BASE, FML_BOOT_BASE + FML_BOOT_RUN_SIZE);
}

int fml_bootota_receive(fml_ota_progress_t progress)
{
    fml_ota_target_t tgt;
    fml_image_info_t info;

    tgt.base         = FML_BOOT_STAGE_BASE;
    tgt.size         = FML_BOOT_STAGE_SIZE;
    tgt.first_sector = FML_BOOT_STAGE_SECTOR_FIRST;
    tgt.last_sector  = FML_BOOT_STAGE_SECTOR_LAST;
    tgt.vec_lo       = FML_BOOT_BASE;
    tgt.vec_hi       = FML_BOOT_BASE + FML_BOOT_RUN_SIZE;
    tgt.check_floor  = 0U;                  /* boot 包不吃 app 的 floor：两套版本号 */
    tgt.name         = "boot-stage";

    if (bsl_flash_wrp_stage_area() != 0) {
        bsl_uart_puts("[boot] boot-upgrade: stage S4 is write-protected\r\n");
        bsl_uart_puts("[boot] boot-upgrade: run scripts/protect.ps1 -Action run (保护 S0-S3，放开 S4)\r\n");
        return -2;
    }

    const int rc = fml_ota_receive(&tgt, progress);
    if (rc != 0) {
        return rc;
    }
    if (fml_bootota_stage_check(&info) != 0) {
        return -5;
    }
    return fml_bootota_set_pending(info.img_ver);
}

/** 运行区当前内容是不是"就是暂存区里那个 payload"（搬完但没清记录）。 */
static int run_area_matches(uint32_t payload_size, uint32_t payload_crc32)
{
    const uint32_t crc = fml_image_crc32((const uint8_t *)FML_BOOT_BASE, payload_size);
    return (crc == payload_crc32) ? 1 : 0;
}

int fml_bootota_boot_guard(void)
{
    uint16_t pend_ver = 0U;
    fml_image_info_t info;

    if (fml_bootota_pending(&pend_ver) != 0) {
        return 0;                       /* 无记录：绝大多数启动走这条 */
    }

    bsl_uart_puts("[boot] boot-ota: pending v");
    bsl_uart_putu(pend_ver);
    bsl_uart_puts("\r\n");

    const int src = fml_bootota_stage_check(&info);
    if (src != 0) {
        bsl_uart_puts("[boot] boot-ota: stage invalid (");
        bsl_uart_puts(fml_image_strerror(src));
        bsl_uart_puts("), drop it\r\n");
        (void)fml_bootota_clear_pending();
        return 0;
    }

    /* 运行区内容已经等于待应用的 payload：说明上次搬完成功、只是没走到清记录
     * （或者有人用 SWD 直接把同一个 boot 又刷了一遍）。此时再搬一次纯属浪费。 */
    if (run_area_matches(info.size, info.crc32) != 0) {
        bsl_uart_puts("[boot] boot-ota: run area already updated, clear pending\r\n");
        (void)fml_bootota_clear_pending();
        return 0;
    }

    if (bsl_flash_wrp_run_area() != 0) {
        bsl_uart_puts("[boot] boot-ota: run area S0-S3 is write-protected\r\n");
        bsl_uart_puts("[boot] boot-ota: run scripts/protect.ps1 -Action disable first\r\n");
        return 0;                       /* 保留记录，等解除保护后再搬 */
    }

    bsl_uart_puts("[boot] boot-ota: copying ");
    bsl_uart_putu(info.size);
    bsl_uart_puts(" bytes from stage to run area ...\r\n");

    bsl_led_all_off();
    bsl_led_set(BSL_LED_BLUE, 1);

    /* 关中断：向量表还在 S0，擦除期间任何中断都会取指到半擦的 Flash */
    __asm volatile ("cpsid i" ::: "memory");

    const uint32_t rc = fml_bootota_copy_ram(FML_BOOT_BASE,
                                             fml_image_payload(FML_BOOT_STAGE_BASE),
                                             (info.size + 3U) & ~3UL);
    /* 只有失败才会回来（成功已在 RAM 里跳走） */
    __asm volatile ("cpsie i" ::: "memory");

    bsl_uart_puts("[boot] boot-ota: failed, code=");
    bsl_uart_puthex(rc);
    bsl_uart_puts("\r\n[boot] boot-ota: run area may be damaged, SWD recovery required\r\n");

    bsl_led_all_off();
    bsl_led_set(BSL_LED_RED, 1);
    (void)fml_bootota_clear_pending();
    return 0;
}
