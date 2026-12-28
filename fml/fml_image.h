/**
 * @file    fml_image.h
 * @brief   镜像（header + payload）格式与 A/B 双槽分区地址。
 *
 * 一个镜像 = 128 字节头 + payload。payload 以向量表开头，
 * 所以 payload 起始地址天然 128 字节对齐，可直接写进 SCB->VTOR。
 *
 * A/B 双槽（REQ-OTA-001 R-AB-1）：
 *   跳板        S0      0x08000000  16 KB
 *   Boot A      S1-S3   0x08004000  48 KB  payload 0x08004080
 *   Boot B      S4      0x08010000  64 KB  payload 0x08010080
 *   Slot A      S5-S7   0x08020000 384 KB  payload 0x08020080
 *   Slot B      S8-S11  0x08080000 512 KB  payload 0x08080080
 * 两槽非对称是照搬参考工程——S4 只有 64 KB，S8 起才是 128 KB 扇区，
 * 所以 A 槽天然比 B 槽小。单槽时代的 staging（S11）已被 Slot B 占用，不再存在。
 *
 * boot 区（S0-S4，共 128 KB）从 v1.12 起重切成"跳板 + 双副本"，详见
 * docs/design/boot-recovery.md：
 *   擦掉自己脚下的代码这一步，交给不在被擦区间里的跳板去选副本；
 *   两份副本原地执行、互不搬运，一次升级只擦另一份，掉电也不会变砖。
 *   128 KB 只能切成 16 / 48 / 64：S0-S3 是四个 16 KB 扇区，S4 是单个 64 KB 扇区。
 */
#ifndef FML_IMAGE_H
#define FML_IMAGE_H

#include <stdint.h>

/* ------------------------------------------------------------- 分区地址
 *
 * 128 KB 的 boot 区（S0-S4）自 v1.12 起重切成"跳板 + boot 双副本"，
 * 设计见 docs/design/boot-recovery.md：
 *
 *   跳板    S0      0x08000000   16 KB   永不更新，量产开 WRP
 *   boot A  S1-S3   0x08004000   48 KB   副本基址（128 B 头），payload 0x08004080
 *   boot B  S4      0x08010000   64 KB   副本基址（128 B 头），payload 0x08010080
 *   Slot A  S5-S7   0x08020000  384 KB   不变
 *   Slot B  S8-S11  0x08080000  512 KB   不变
 *
 * 副本为什么带头、不烧裸 bin：跳板要读版本号和 CRC 才能选副本，裸 bin 只有向量表。
 * 包格式沿用 scripts/boot.py pack（与 runtime 槽完全一致），执行地址 = 副本基址 + 0x80。
 *
 * 旧结构（v1.11 及以前：运行区 S0-S3 64 KB + 暂存区 S4）的宏已全部删除。
 * 现在只有"副本 A / 副本 B"两个概念，没有"当前运行区"——哪个在跑由跳板决定。
 */
#ifndef FML_JUMPER_BASE
#define FML_JUMPER_BASE     0x08000000UL   /* S0，16 KB */
#endif
#ifndef FML_JUMPER_SIZE
#define FML_JUMPER_SIZE     0x00004000UL
#endif
#define FML_JUMPER_SECTOR_FIRST  0U
#define FML_JUMPER_SECTOR_LAST   0U

#ifndef FML_BOOT_A_BASE
#define FML_BOOT_A_BASE     0x08004000UL   /* S1-S3，48 KB */
#endif
#ifndef FML_BOOT_A_SIZE
#define FML_BOOT_A_SIZE     0x0000C000UL
#endif
#define FML_BOOT_A_SECTOR_FIRST  1U
#define FML_BOOT_A_SECTOR_LAST   3U

#ifndef FML_BOOT_B_BASE
#define FML_BOOT_B_BASE     0x08010000UL   /* S4，64 KB */
#endif
#ifndef FML_BOOT_B_SIZE
#define FML_BOOT_B_SIZE     0x00010000UL
#endif
#define FML_BOOT_B_SECTOR_FIRST  4U
#define FML_BOOT_B_SECTOR_LAST   4U

/** boot 副本数量：0 = A，1 = B。 */
#define FML_BOOT_COUNT      2U
#define FML_BOOT_A          0U
#define FML_BOOT_B          1U

/** boot 副本描述表（跳板选副本、收包、日志都从这里取地址）。 */
typedef struct {
    uint32_t base;        /* 副本基址 = 128 B 头所在 */
    uint32_t size;        /* 副本区总大小（含头） */
    uint8_t  first_sector;
    uint8_t  last_sector;
    const char *name;     /* "A" / "B" */
} fml_boot_copy_t;

/** 取 boot 副本描述（slot 越界返回 NULL）。 */
const fml_boot_copy_t *fml_boot_copy_get(uint8_t slot);

#ifndef FML_SLOT_A_BASE
#define FML_SLOT_A_BASE     0x08020000UL   /* 扇区 5-7，384 KB */
#endif
#ifndef FML_SLOT_A_SIZE
#define FML_SLOT_A_SIZE     0x00060000UL
#endif

#ifndef FML_SLOT_B_BASE
#define FML_SLOT_B_BASE     0x08080000UL   /* 扇区 8-11，512 KB */
#endif
#ifndef FML_SLOT_B_SIZE
#define FML_SLOT_B_SIZE     0x00080000UL
#endif

/** 槽数量：0 = A，1 = B。 */
#define FML_SLOT_COUNT      2U
#define FML_SLOT_A          0U
#define FML_SLOT_B          1U

/** 每槽的扇区区间（含端点），擦除/写保护按这个来。 */
#define FML_SLOT_A_SECTOR_FIRST  5U
#define FML_SLOT_A_SECTOR_LAST   7U
#define FML_SLOT_B_SECTOR_FIRST  8U
#define FML_SLOT_B_SECTOR_LAST   11U

/** 槽元信息表，boot 选槽/擦写/打包脚本共用一份数据。 */
typedef struct {
    uint32_t base;        /* 头部地址 = 槽起始 */
    uint32_t size;        /* 槽总大小（含 128 B 头） */
    uint8_t  first_sector;
    uint8_t  last_sector;
    const char *name;     /* "A" / "B" */
} fml_slot_t;

/** 取槽描述（slot 越界返回 NULL）。 */
const fml_slot_t *fml_slot_get(uint8_t slot);

/* --------------------------------------------------------------- 头部 */
#define FML_IMG_MAGIC       0x544F4F42UL   /* 'B''O''O''T'（小端） */
#define FML_IMG_HDR_VER     2U             /* v2 = 增加签名段（v1 包一律拒绝） */
#define FML_IMG_HDR_SIZE    0x80U          /* 128 字节，保证 payload 128 字节对齐 */

#define FML_SIG_ALG_NONE        0U         /* 未签名 */
#define FML_SIG_ALG_HMAC_SHA256 1U         /* HMAC-SHA256，32 B */
#define FML_SIG_MAX_LEN         32U

/** 签名是否强制：1 = 未签名镜像直接拒绝（默认，REQ-BOOT-013）。 */
#ifndef FML_SIGN_REQUIRE
#define FML_SIGN_REQUIRE    1
#endif

/**
 * 头部字节布局（小端，共 128 B）。签名覆盖范围 = "sig[32] 清零后的 128 B 头 + payload"，
 * 即 crc32/img_ver/build_id 也被签名保护，改任何一个字段都会验签失败。
 */
typedef struct {
    uint32_t magic;        /* @0   */
    uint16_t hdr_ver;      /* @4   */
    uint16_t img_ver;      /* @6   */
    uint32_t size;         /* @8   payload 字节数 */
    uint32_t crc32;        /* @12  payload 的 CRC32（zlib 算法） */
    uint32_t entry_off;    /* @16  入口相对 payload 起点的偏移，正常为 0 */
    uint32_t build_id;     /* @20  构建序号 / 时间戳，仅作追溯 */
    uint32_t sig_alg;      /* @24  0 = 未签名，1 = HMAC-SHA256 */
    uint32_t sig_len;      /* @28  签名实际长度 */
    uint8_t  sig[FML_SIG_MAX_LEN];   /* @32  */
    uint32_t reserved[16]; /* @64  留白，保持 128 B */
} fml_image_hdr_t;

_Static_assert(sizeof(fml_image_hdr_t) == FML_IMG_HDR_SIZE, "镜像头必须是 128 字节");

typedef struct {
    uint16_t img_ver;
    uint32_t size;
    uint32_t crc32;
    uint32_t build_id;
    uint32_t signed_ok;    /* 1 = 验签通过 */
} fml_image_info_t;

/* ------------------------------------------------------------ 向量表检查 */
#define FML_RAM_BASE        0x20000000UL
#define FML_RAM_END         0x20020000UL   /* 128 KB SRAM */
#define FML_FLASH_BASE      0x08000000UL
#define FML_FLASH_END       0x08100000UL   /* 1 MB */

/** CRC32（与 zlib.crc32 一致）。 */
uint32_t fml_image_crc32(const uint8_t *data, uint32_t len);

/** 流式 CRC32：分块算大镜像时用（begin -> feed... -> end）。 */
uint32_t fml_image_crc32_begin(void);
uint32_t fml_image_crc32_feed(uint32_t crc, const uint8_t *data, uint32_t len);
uint32_t fml_image_crc32_end(uint32_t crc);

/**
 * @brief 校验 base 处是否是一个可用镜像（Reset 必须落在本镜像 payload 内）。
 * @param base        头部地址
 * @param region_size 该区域总大小（用于越界判断）
 * @param info        可为 NULL
 * @return 0 有效；负值为具体原因（见 fml_image_strerror）
 */
int fml_image_check(uint32_t base, uint32_t region_size, fml_image_info_t *info);

/**
 * @brief 同上，但显式给出 Reset 向量允许的范围。
 *
 * boot 副本的 Reset 必须落在**该副本自己的** payload 区间（副本原地执行、不搬家），
 * 所以校验 A 副本的包时区间是 A，校验 B 副本的包时区间是 B。
 * 用 fml_image_check 的"按区域推断"去校验另一副本的包会稳定报 -6。
 */
int fml_image_check_vec(uint32_t base, uint32_t region_size, fml_image_info_t *info,
                        uint32_t vec_lo, uint32_t vec_hi);

/** 校验失败原因的短说明（日志/CLI 共用）。 */
const char *fml_image_strerror(int rc);

/** 取 payload 起始地址。 */
uint32_t fml_image_payload(uint32_t base);

/** 把镜像头作废（写 0 到 magic，不需要擦除）。 */
int fml_image_mark_invalid(uint32_t base);

#endif /* FML_IMAGE_H */
