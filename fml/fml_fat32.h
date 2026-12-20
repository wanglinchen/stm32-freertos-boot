/**
 * @file    fml_fat32.h
 * @brief   FAT32 只读：在卡上按 8.3 文件名找一个包，然后按块顺序读它。
 *
 * 刻意只做"只读 + 根目录 + 8.3 名"这三件事：
 *   - 写、建目录、长文件名、exFAT 一律不支持，省下的 Flash 留给升级逻辑；
 *   - 调用方只需要给一个"读 512 B 块"的函数，其余与硬件无关（可在 PC 上单测）。
 *
 * 与裸块通道的关系：卡是 FAT32 且找得到文件就用文件，否则调用方回落到
 * 固定块号（FML_SD_PKG_LBA）。两条路最终喂给同一套落盘 + 校验逻辑。
 */
#ifndef FML_FAT32_H
#define FML_FAT32_H

#include <stdint.h>

/** 返回码（≤ 0）。 */
#define FML_FAT_OK           0
#define FML_FAT_ERR_NOMOUNT (-1)   /* 不是 FAT32（无 MBR/无分区/BPB 不合法） */
#define FML_FAT_ERR_NOFILE  (-2)   /* 根目录里没有这个名字 */
#define FML_FAT_ERR_IO      (-3)   /* 底层读块失败 */
#define FML_FAT_ERR_CORRUPT (-4)   /* 簇链断/簇号越界/参数非法 */

/** 块大小固定 512 B（SD 卡扇区）。 */
#define FML_FAT_BLOCK_BYTES  512U
/** FAT32 结束标记起点。 */
#define FML_FAT_EOC          0x0FFFFFF8UL

/** 读一个 512 B 块；返回 0 成功，非 0 失败。 */
typedef int (*fml_fat_read_t)(uint32_t lba, void *buf);

/** 挂载结果（只读字段，不含缓冲）。 */
typedef struct {
    fml_fat_read_t read;        /* 块设备读函数 */
    uint32_t part_lba;          /* 分区起始块号（无分区表时为 0） */
    uint32_t fat_lba;           /* FAT 表起始块号 */
    uint32_t data_lba;          /* 数据区起始块号 */
    uint32_t root_cluster;      /* 根目录首簇 */
    uint32_t max_cluster;       /* 簇号上界（不含） */
    uint8_t  sec_per_clust;     /* 每簇 512 B 块数 */
} fml_fat_t;

/** 打开的文件（只用首簇 + 长度；顺序读走簇链）。 */
typedef struct {
    uint32_t first_cluster;
    uint32_t bytes;
} fml_fat_file_t;

/** 挂载：先试"整盘就是 FAT32"，再按 MBR 分区表找第一个 FAT32 分区。 */
int fml_fat_mount(fml_fat_t *fs, fml_fat_read_t read);

/**
 * @brief 在根目录里找 11 字节 8.3 名（大写、无点，如 "UPDATE  BIN"）。
 * @note  大小写不敏感；跳过 LFN 项与子目录项；不递归。
 */
int fml_fat_open(fml_fat_t *fs, const char name11[11], fml_fat_file_t *out);

/**
 * @brief 从文件偏移 off 读 len 字节（可跨簇、非 512 对齐）。
 * @note  越界直接返回 IO 错误，绝不返回"截断但成功"的数据。
 */
int fml_fat_read(fml_fat_t *fs, const fml_fat_file_t *f, uint32_t off, void *buf, uint32_t len);

/** 返回码短说明。 */
const char *fml_fat_strerror(int rc);

/** 根目录条目回调：name 是格式化好的 "NAME.EXT"，bytes 是文件长度。 */
typedef void (*fml_fat_list_cb)(const char *name, uint32_t bytes, void *ctx);

/**
 * @brief 遍历根目录，把普通文件（跳过 LFN/已删除/卷标/子目录）逐个回调出去。
 * @param max 最多回调多少个（0 = 不限）
 * @return 回调数量；负值为 FML_FAT_ERR_xxx
 * @note  只给诊断用，正常取包仍走 fml_fat_open。
 */
int fml_fat_list_root(fml_fat_t *fs, fml_fat_list_cb cb, void *ctx, uint32_t max);

#endif /* FML_FAT32_H */
