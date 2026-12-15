/**
 * @file    fml_image.h
 * @brief   镜像（header + payload）格式与分区地址。
 *
 * 一个镜像 = 128 字节头 + payload。payload 以向量表开头，
 * 所以 payload 起始地址天然 128 字节对齐，可直接写进 SCB->VTOR。
 */
#ifndef FML_IMAGE_H
#define FML_IMAGE_H

#include <stdint.h>

/* ------------------------------------------------------------- 分区地址 */
#ifndef FML_BOOT_BASE
#define FML_BOOT_BASE       0x08000000UL   /* 扇区 0-3，64 KB */
#endif
#ifndef FML_APP_BASE
#define FML_APP_BASE        0x08010000UL   /* 扇区 4-10，832 KB */
#endif
#ifndef FML_APP_SIZE
#define FML_APP_SIZE        0x000D0000UL
#endif
#ifndef FML_STAGING_BASE
#define FML_STAGING_BASE    0x080E0000UL   /* 扇区 11，128 KB，升级包暂存区 */
#endif
#ifndef FML_STAGING_SIZE
#define FML_STAGING_SIZE    0x00020000UL
#endif

#define FML_APP_SECTOR_FIRST  4U
#define FML_APP_SECTOR_LAST   10U
#define FML_STAGING_SECTOR    11U

/* --------------------------------------------------------------- 头部 */
#define FML_IMG_MAGIC       0x544F4F42UL   /* 'B''O''O''T'（小端） */
#define FML_IMG_HDR_VER     1U
#define FML_IMG_HDR_SIZE    0x80U          /* 128 字节，保证 payload 128 字节对齐 */

typedef struct {
    uint32_t magic;
    uint16_t hdr_ver;
    uint16_t img_ver;
    uint32_t size;        /* payload 字节数 */
    uint32_t crc32;       /* payload 的 CRC32（zlib 算法） */
    uint32_t entry_off;   /* 入口相对 payload 起点的偏移，正常为 0 */
    uint32_t build_id;    /* 构建序号 / 时间戳，仅作追溯 */
    uint32_t reserved[26];
} fml_image_hdr_t;

typedef struct {
    uint16_t img_ver;
    uint32_t size;
    uint32_t crc32;
    uint32_t build_id;
} fml_image_info_t;

/* ------------------------------------------------------------ 向量表检查 */
#define FML_RAM_BASE        0x20000000UL
#define FML_RAM_END         0x20020000UL   /* 128 KB SRAM */
#define FML_FLASH_BASE      0x08000000UL
#define FML_FLASH_END       0x08100000UL   /* 1 MB */

/** CRC32（与 zlib.crc32 一致）。 */
uint32_t fml_image_crc32(const uint8_t *data, uint32_t len);

/**
 * @brief 校验 base 处是否是一个可用镜像。
 * @param base        头部地址
 * @param region_size 该区域总大小（用于越界判断）
 * @param info        可为 NULL
 * @return 0 有效；负值为具体原因
 */
int fml_image_check(uint32_t base, uint32_t region_size, fml_image_info_t *info);

/** 取 payload 起始地址。 */
uint32_t fml_image_payload(uint32_t base);

/** 把镜像头作废（写 0 到 magic，不需要擦除）。 */
int fml_image_mark_invalid(uint32_t base);

#endif /* FML_IMAGE_H */
