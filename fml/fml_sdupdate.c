/**
 * @file    fml_sdupdate.c
 */
#include "fml_sdupdate.h"

#include "bsl_flash.h"
#include "bsl_pvd.h"
#include "bsl_sd.h"
#include "bsl_uart.h"
#include "fml_bootota.h"
#include "fml_bootslot.h"
#include "fml_fat32.h"
#include "fml_floor.h"
#include "fml_image.h"

/** 块缓冲：SD 读要求 4 字节对齐；512 B 正好一块。 */
static uint8_t s_blk[BSL_SD_BLOCK_BYTES] __attribute__((aligned(4)));

/* ---------------------------------------------------------- 包来源 */

/*
 * 两种来源，编译期/运行期二选一：
 *   source = 1：卡是 FAT32 且根目录里有包 → 按文件读（fml_fat32）
 *   source = 0：否则退回"固定块号"裸块读（FML_SD_PKG_LBA 起）
 * 上层（落盘、CRC、验签、floor、PVD）完全看不到差别。
 */
static uint8_t          s_use_file;
static uint32_t         s_src_bytes;        /* 文件模式下文件长度 */
static char             s_src_label[20];    /* 日志/CLI 用："RUNTIME.BIN" 或 "LBA 1024" */

/* 卡上包文件名（FAT32 根目录，8.3 大写）：
 *   RUNTIME.BIN —— app 整包，写 A/B 槽（sdupdate a|b）
 *   BOOT.BIN    —— boot 整包，写非活动副本（sdupdate boot，按包内 Reset 选副本）
 *   UPDATE.BIN  —— v1.7~v1.11 的旧名，只作为 app 的备选继续接受，老卡不必改名。
 * 写成数组而不是字符串字面量：长度必须正好 11，字面量进数组 GCC 会报 stringop-overread。 */
static const char k_name_runtime[11] = { 'R','U','N','T','I','M','E',' ','B','I','N' };
static const char k_name_boot[11]    = { 'B','O','O','T',' ',' ',' ',' ','B','I','N' };
static const char k_name_legacy[11]  = { 'U','P','D','A','T','E',' ',' ','B','I','N' };
static fml_fat_t        s_fs;
static fml_fat_file_t   s_file;

static int sd_block_read(uint32_t lba, void *buf)
{
    return (bsl_sd_read_block(lba, buf) == BSL_SD_OK) ? 0 : -1;
}

/** 把 11 字节 8.3 名格式化成可打印的 "NAME.EXT"。 */
static void label_from_name(const char name11[11], char *out5)
{
    uint32_t n = 0U;
    for (uint32_t i = 0U; i < 8U; i++) {
        if (name11[i] != ' ') {
            out5[n++] = name11[i];
        }
    }
    uint32_t e = 8U;
    while ((e < 11U) && (name11[e] == ' ')) {
        e++;
    }
    if (e < 11U) {
        out5[n++] = '.';
        for (uint32_t i = e; i < 11U; i++) {
            out5[n++] = name11[i];
        }
    }
    out5[n] = '\0';
}

/**
 * @brief 认定一个包来源。
 * @param name11 首选 8.3 名；@param alt11 备选（找不到首选时试它）
 * @return FML_SD_OK 或 FML_SD_ERR_NOCARD
 * @note  文件找不到不是错误：退回裸块，由包头校验去判定到底有没有包。
 */
static int src_begin(const char name11[11], const char alt11[11])
{
    if (bsl_sd_init() != BSL_SD_OK) {
        return FML_SD_ERR_NOCARD;
    }

    s_use_file = 0U;
    s_src_bytes = 0U;
    {
        /* 不用字面量直接进 11 字节参数：长度不匹配 GCC 会报 stringop-overread */
        static const char k_raw[9] = { 'L', 'B', 'A', ' ', '1', '0', '2', '4', 0 };
        uint32_t i = 0U;
        while (k_raw[i] != '\0') {
            s_src_label[i] = k_raw[i];
            i++;
        }
        s_src_label[i] = '\0';
    }

    if (fml_fat_mount(&s_fs, sd_block_read) == FML_FAT_OK) {
        if (fml_fat_open(&s_fs, name11, &s_file) == FML_FAT_OK) {
            s_use_file = 1U;
            s_src_bytes = s_file.bytes;
            label_from_name(name11, s_src_label);
        } else if ((alt11 != 0) && (fml_fat_open(&s_fs, alt11, &s_file) == FML_FAT_OK)) {
            s_use_file = 1U;
            s_src_bytes = s_file.bytes;
            label_from_name(alt11, s_src_label);
        }
    }
    return FML_SD_OK;
}

/** 读源的第 blk 块（512 B）。返回 0 成功，负值为 FML_SD_ERR_xxx。
 *  @note 文件模式的最后一块常常不是整 512 B（包长 = 128 B 头 + payload，
 *        基本不会对齐），这里允许短读并补 0xFF；上层只按 total 写 chunk
 *        字节，补齐部分不会进 Flash。以前这里要求"必须够 512 B"，
 *        表现是文件拷贝进卡后刷到最后一块报 read failed。 */
static int src_read_block(uint32_t blk, uint8_t *buf)
{
    if (s_use_file != 0U) {
        const uint32_t off = blk * BSL_SD_BLOCK_BYTES;
        uint32_t n;

        if (off >= s_src_bytes) {
            return FML_SD_ERR_HDR;          /* 文件比包头声明的短 */
        }
        n = s_src_bytes - off;
        if (n >= BSL_SD_BLOCK_BYTES) {
            n = BSL_SD_BLOCK_BYTES;
        }
        if (fml_fat_read(&s_fs, &s_file, off, buf, n) != FML_FAT_OK) {
            return FML_SD_ERR_READ;
        }
        for (uint32_t i = n; i < BSL_SD_BLOCK_BYTES; i++) {
            buf[i] = 0xFFU;
        }
        return 0;
    }
    return (bsl_sd_read_block(FML_SD_PKG_LBA + blk, buf) == BSL_SD_OK) ? 0 : FML_SD_ERR_READ;
}

/* ------------------------------------------------------------ 诊断 */

static void diag_one(const char *name, uint32_t bytes, void *ctx)
{
    uint32_t *shown = (uint32_t *)ctx;
    (*shown)++;
    bsl_uart_puts("  file    : ");
    bsl_uart_puts(name);
    bsl_uart_puts(" ");
    bsl_uart_putu(bytes);
    bsl_uart_puts(" B\r\n");
}

int fml_sd_diag(void)
{
    if (bsl_sd_init() != BSL_SD_OK) {
        bsl_uart_puts("  diag    : no card\r\n");
        return FML_SD_ERR_NOCARD;
    }

    const int mrc = fml_fat_mount(&s_fs, sd_block_read);
    if (mrc != FML_FAT_OK) {
        bsl_uart_puts("  diag    : fat32 mount failed: ");
        bsl_uart_puts(fml_fat_strerror(mrc));
        bsl_uart_puts("\r\n");
        return mrc;
    }

    bsl_uart_puts("  diag    : fat32 ok part=");
    bsl_uart_putu(s_fs.part_lba);
    bsl_uart_puts(" spc=");
    bsl_uart_putu(s_fs.sec_per_clust);
    bsl_uart_puts(" root_cl=");
    bsl_uart_putu(s_fs.root_cluster);
    bsl_uart_puts("\r\n");

    uint32_t shown = 0U;
    const int cnt = fml_fat_list_root(&s_fs, diag_one, &shown, 8U);
    if (cnt <= 0) {
        bsl_uart_puts("  diag    : root has no file entry\r\n");
    }
    return FML_SD_OK;
}

static int load_header(fml_image_hdr_t *hdr)
{
    const int rc = src_read_block(0U, s_blk);
    if (rc != 0) {
        return rc;
    }

    const fml_image_hdr_t *src = (const fml_image_hdr_t *)(const void *)s_blk;
    *hdr = *src;

    if ((hdr->magic != FML_IMG_MAGIC) || (hdr->hdr_ver != FML_IMG_HDR_VER) ||
        (hdr->size == 0U)) {
        return FML_SD_ERR_HDR;
    }
    return FML_SD_OK;
}

/** 从块 0 缓存里取 payload 的 Reset 向量（载荷偏移 4，小端）。 */
static uint32_t reset_from_block0(void)
{
    const uint8_t *p = &s_blk[FML_IMG_HDR_SIZE + 4U];
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

/* ---------------------------------------------------------- 核心：落盘 */

/**
 * 把卡上的整包原样写进 [dst, dst+dst_size)，再从 Flash 回读校验。
 *
 * 顺序不能变：先把目标段整段擦完，再逐块"读卡 → 写 Flash"。
 * 反过来做（边擦边读）会让每次擦除（最大 128 KB 扇区要 1~2 s）把 SD 读打断，
 * 而且擦除期间 CPU 取指被 Flash 拉停，SDIO 的时序余量会变得很糟。
 */
static int stream_package(uint32_t dst, uint32_t dst_size,
                          uint8_t sec_first, uint8_t sec_last,
                          uint32_t vec_lo, uint32_t vec_hi,
                          int wrp_locked, const char name11[11], const char alt11[11],
                          fml_sd_progress_t progress, fml_image_info_t *out_info)
{
    int rc = src_begin(name11, alt11);
    if (rc != FML_SD_OK) {
        bsl_uart_puts("[sd] error: ");
        bsl_uart_puts(fml_sd_strerror(rc));
        bsl_uart_puts("\r\n");
        return rc;
    }

    fml_image_hdr_t hdr;
    rc = load_header(&hdr);
    if (rc != FML_SD_OK) {
        bsl_uart_puts("[sd] error: ");
        bsl_uart_puts(fml_sd_strerror(rc));
        bsl_uart_puts(" (");
        bsl_uart_puts(s_src_label);
        bsl_uart_puts(")\r\n");
        return rc;
    }

    /* 上界用减法：hdr.size 由卡上内容决定，0xFFFFFFxx 这类值加法一回绕就会被
     * 当成"装得下"，后面按 total 读卡会一直读到卡尾才报错。 */
    if ((dst_size <= FML_IMG_HDR_SIZE) || (hdr.size > (dst_size - FML_IMG_HDR_SIZE))) {
        bsl_uart_puts("[sd] error: package ");
        bsl_uart_putu(hdr.size);
        bsl_uart_puts(" B payload does not fit target ");
        bsl_uart_putu(dst_size);
        bsl_uart_puts(" B\r\n");
        return FML_SD_ERR_TOOBIG;
    }
    const uint32_t total = FML_IMG_HDR_SIZE + hdr.size;

    /* 目标判定：先把 Reset 向量核一遍再动 Flash。
     * 拿错包（把 boot 包刷进 A 槽）时，擦除不可逆，必须在这一步就拦住。 */
    const uint32_t reset = reset_from_block0();
    if ((reset < vec_lo) || (reset >= vec_hi)) {
        bsl_uart_puts("[sd] error: package reset 0x");
        bsl_uart_puthex(reset);
        bsl_uart_puts(" outside target ");
        bsl_uart_puthex(vec_lo);
        bsl_uart_puts("..");
        bsl_uart_puthex(vec_hi);
        bsl_uart_puts("\r\n");
        return FML_SD_ERR_HDR;
    }

    if (s_use_file != 0U) {
        if (total > s_src_bytes) {
            bsl_uart_puts("[sd] error: file ");
            bsl_uart_putu(s_src_bytes);
            bsl_uart_puts(" B shorter than package ");
            bsl_uart_putu(total);
            bsl_uart_puts(" B\r\n");
            return FML_SD_ERR_TOOBIG;
        }
    } else {
        /* 卡容量检查：卡认到了容量才查（SDSC 的容量按 0 = 未知处理） */
        const uint32_t need_blk = (total + BSL_SD_BLOCK_BYTES - 1U) / BSL_SD_BLOCK_BYTES;
        const uint32_t card_blk = bsl_sd_blocks();
        if ((card_blk != 0U) && ((FML_SD_PKG_LBA + need_blk) > card_blk)) {
            bsl_uart_puts("[sd] error: package runs past end of card\r\n");
            return FML_SD_ERR_TOOBIG;
        }
    }

    /* 防降级：卡上的包也必须过 floor，否则"插卡刷旧版"就是一个回滚漏洞 */
    uint16_t floor_ver = 0U;
    (void)fml_floor_load(&floor_ver);
    if (hdr.img_ver < floor_ver) {
        bsl_uart_puts("[sd] error: v");
        bsl_uart_putu(hdr.img_ver);
        bsl_uart_puts(" below floor v");
        bsl_uart_putu(floor_ver);
        bsl_uart_puts("\r\n");
        return FML_SD_ERR_FLOOR;
    }

    if (wrp_locked != 0) {
        bsl_uart_puts("[sd] error: target area is write-protected\r\n");
        return FML_SD_ERR_WRP;
    }
    if (bsl_pvd_ok() == 0) {
        bsl_uart_puts("[sd] error: VDD below PVD threshold\r\n");
        return FML_SD_ERR_VOLT;
    }

    bsl_uart_puts("[sd] package v");
    bsl_uart_putu(hdr.img_ver);
    bsl_uart_puts(" payload=");
    bsl_uart_putu(hdr.size);
    bsl_uart_puts(" crc=");
    bsl_uart_puthex(hdr.crc32);
    bsl_uart_puts(" from ");
    bsl_uart_puts(s_src_label);
    bsl_uart_puts("\r\n");

    bsl_flash_unlock();
    rc = bsl_flash_erase_sectors(sec_first, sec_last);
    if (rc != 0) {
        bsl_flash_lock();
        bsl_uart_puts("[sd] error: erase failed, rc=");
        bsl_uart_puthex((uint32_t)rc);
        bsl_uart_puts("\r\n");
        return FML_SD_ERR_ERASE;
    }

    uint32_t written = 0U;
    uint32_t blk = 0U;
    while (written < total) {
        rc = src_read_block(blk, s_blk);
        if (rc != 0) {
            bsl_flash_lock();
            bsl_uart_puts("[sd] error: read failed at block ");
            bsl_uart_putu(blk);
            bsl_uart_puts("\r\n");
            return FML_SD_ERR_READ;
        }

        uint32_t chunk = total - written;
        if (chunk > BSL_SD_BLOCK_BYTES) {
            chunk = BSL_SD_BLOCK_BYTES;
        }
        rc = bsl_flash_write(dst + written, s_blk, chunk);
        if (rc != 0) {
            bsl_flash_lock();
            bsl_uart_puts("[sd] error: flash write failed at offset ");
            bsl_uart_putu(written);
            bsl_uart_puts(" rc=");
            bsl_uart_puthex((uint32_t)rc);
            bsl_uart_puts("\r\n");
            return (rc == -3) ? FML_SD_ERR_VOLT : FML_SD_ERR_WRITE;
        }

        written += chunk;
        blk++;
        if (progress != 0) {
            progress(written, total);
        }
    }
    bsl_flash_lock();

    /* 整体校验：从 Flash 回读算 CRC32 + 验签 + Reset 落点，和串口升级同一把尺子 */
    fml_image_info_t info;
    rc = fml_image_check_vec(dst, dst_size, &info, vec_lo, vec_hi);
    if (rc != 0) {
        bsl_uart_puts("[sd] error: verify failed: ");
        bsl_uart_puts(fml_image_strerror(rc));
        bsl_uart_puts("\r\n");
        return FML_SD_ERR_VERIFY;
    }
    if (out_info != 0) {
        *out_info = info;
    }
    return FML_SD_OK;
}

/* ------------------------------------------------------------------ 接口 */

int fml_sd_info(fml_sd_info_t *out)
{
    if (out == 0) {
        return FML_SD_ERR_HDR;
    }
    out->present = 0U;
    out->card_type = 0U;
    out->blocks = 0U;
    out->source = FML_SD_SRC_NONE;
    out->file_bytes = 0U;
    out->pkg_rc = FML_SD_ERR_NOCARD;
    out->img_ver = 0U;
    out->payload_size = 0U;
    out->crc32 = 0U;
    out->build_id = 0U;

    if (src_begin(k_name_runtime, k_name_legacy) != FML_SD_OK) {
        return FML_SD_ERR_NOCARD;
    }
    out->present = 1U;
    out->card_type = bsl_sd_card_type();
    out->blocks = bsl_sd_blocks();
    out->source = (s_use_file != 0U) ? FML_SD_SRC_FILE : FML_SD_SRC_RAW;
    out->file_bytes = s_src_bytes;

    fml_image_hdr_t hdr;
    const int rc = load_header(&hdr);
    out->pkg_rc = rc;
    if (rc == FML_SD_OK) {
        out->img_ver = hdr.img_ver;
        out->payload_size = hdr.size;
        out->crc32 = hdr.crc32;
        out->build_id = hdr.build_id;
    }
    return FML_SD_OK;
}

const char *fml_sd_source_name(void)
{
    return s_src_label;
}

int fml_sd_update_slot(uint8_t slot, fml_sd_progress_t progress)
{
    const fml_slot_t *s = fml_slot_get(slot);

    if (s == 0) {
        return FML_SD_ERR_HDR;
    }

    bsl_uart_puts("[sd] target slot ");
    bsl_uart_puts(s->name);
    bsl_uart_puts(" @");
    bsl_uart_puthex(s->base);
    bsl_uart_puts("\r\n");

    return stream_package(s->base, s->size, s->first_sector, s->last_sector,
                          s->base + FML_IMG_HDR_SIZE, s->base + s->size,
                          0, k_name_runtime, k_name_legacy, progress, 0);
}

int fml_sd_update_boot(fml_sd_progress_t progress)
{
    /* v1.12：卡上只放一个 BOOT.BIN，写哪个副本由**包本身**决定——
     * 包里 Reset 落在哪个副本区间，就写哪个。用户不需要记"我现在跑的是 A 还是 B"。
     * 落点正好是当前正在执行的那份副本时必须拒绝：原地擦自己就是砖。 */
    int rc = src_begin(k_name_boot, 0);
    if (rc != FML_SD_OK) {
        bsl_uart_puts("[sd] error: ");
        bsl_uart_puts(fml_sd_strerror(rc));
        bsl_uart_puts("\r\n");
        return rc;
    }

    fml_image_hdr_t hdr;
    rc = load_header(&hdr);
    if (rc != FML_SD_OK) {
        bsl_uart_puts("[sd] error: ");
        bsl_uart_puts(fml_sd_strerror(rc));
        bsl_uart_puts(" (");
        bsl_uart_puts(s_src_label);
        bsl_uart_puts(")\r\n");
        return rc;
    }

    const uint32_t reset = reset_from_block0();
    int slot = -1;
    for (uint8_t c = 0U; c < FML_BOOT_COUNT; c++) {
        const fml_boot_copy_t *cp = fml_boot_copy_get(c);
        if ((reset >= (cp->base + FML_IMG_HDR_SIZE)) && (reset < (cp->base + cp->size))) {
            slot = (int)c;
            break;
        }
    }
    if (slot < 0) {
        bsl_uart_puts("[sd] error: boot package reset 0x");
        bsl_uart_puthex(reset);
        bsl_uart_puts(" fits neither boot copy\r\n");
        return FML_SD_ERR_HDR;
    }
    if (slot == fml_bootota_active_slot()) {
        bsl_uart_puts("[sd] error: this package is linked for the RUNNING copy ");
        bsl_uart_puts(fml_boot_copy_get((uint8_t)slot)->name);
        bsl_uart_puts("\r\n");
        bsl_uart_puts("[sd] hint : flash the other copy's package (boot-");
        bsl_uart_puts((slot == (int)FML_BOOT_A) ? "b" : "a");
        bsl_uart_puts(".bin)\r\n");
        return FML_SD_ERR_ACTIVE;
    }

    const fml_boot_copy_t *c = fml_boot_copy_get((uint8_t)slot);
    bsl_uart_puts("[sd] target boot copy ");
    bsl_uart_puts(c->name);
    bsl_uart_puts(" @");
    bsl_uart_puthex(c->base);
    bsl_uart_puts(" (inactive)\r\n");

    /* 副本原地执行：Reset 只需落在自己这段区间内，和串口收包一致 */
    rc = stream_package(c->base, c->size, c->first_sector, c->last_sector,
                        c->base + FML_IMG_HDR_SIZE, c->base + c->size,
                        bsl_flash_wrp_boot_region(), k_name_boot, 0, progress, 0);
    if (rc != FML_SD_OK) {
        return rc;
    }

    if (fml_bootslot_switch((uint8_t)slot) != 0) {
        bsl_uart_puts("[sd] warn: boot copy written but record switch failed\r\n");
        return FML_SD_ERR_WRITE;
    }
    return FML_SD_OK;
}

const char *fml_sd_strerror(int rc)
{
    switch (rc) {
    case FML_SD_OK:
        return "ok";
    case FML_SD_ERR_NOCARD:
        return "no card";
    case FML_SD_ERR_HDR:
        return "bad package header";
    case FML_SD_ERR_TOOBIG:
        return "package too big";
    case FML_SD_ERR_READ:
        return "card read failed";
    case FML_SD_ERR_VOLT:
        return "VDD too low";
    case FML_SD_ERR_ERASE:
        return "flash erase failed";
    case FML_SD_ERR_WRITE:
        return "flash write failed";
    case FML_SD_ERR_VERIFY:
        return "crc/signature mismatch";
    case FML_SD_ERR_FLOOR:
        return "below anti-rollback floor";
    case FML_SD_ERR_WRP:
        return "target write-protected";
    case FML_SD_ERR_ACTIVE:
        return "package targets the running copy";
    default:
        return "unknown";
    }
}
