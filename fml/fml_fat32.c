/**
 * @file    fml_fat32.c
 * @brief   FAT32 只读实现（MBR / BPB / 根目录 8.3 名 / 簇链 / 顺序读）
 *
 * 内存：2 个 512 B 静态缓冲（一块用于元数据，一块用于 FAT 扇区），
 *       外加 8 字节"上一个簇"的缓存 —— 顺序读时链式前进，不必每块都从首簇走。
 */
#include "fml_fat32.h"

#include <string.h>

static uint8_t  s_meta[FML_FAT_BLOCK_BYTES];   /* 通用块缓冲：BPB / 目录扇区 / 数据 */
static uint8_t  s_fat[FML_FAT_BLOCK_BYTES];    /* FAT 表扇区缓存 */
static uint32_t s_fat_lba = 0xFFFFFFFFUL;      /* s_fat 缓存的是哪一块 */

/* 簇链遍历缓存：记住"第 idx 个簇 = cluster"，下一块直接前进一格 */
static uint32_t s_chain_idx = 0xFFFFFFFFUL;
static uint32_t s_chain_cluster = 0UL;

/* ------------------------------------------------------------ 小工具 */

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void chain_reset(void)
{
    s_chain_idx = 0xFFFFFFFFUL;
    s_chain_cluster = 0UL;
    s_fat_lba = 0xFFFFFFFFUL;
}

/* -------------------------------------------------------- BPB / 挂载 */

/** 读 lba 处的 BPB，合法则填 fs（此时 fs->read 已就绪）。 */
static int read_bpb(fml_fat_t *fs, uint32_t lba)
{
    if (fs->read(lba, s_meta) != 0) {
        return FML_FAT_ERR_IO;
    }
    if (rd16(&s_meta[510]) != 0xAA55U) {
        return FML_FAT_ERR_NOMOUNT;
    }
    /* 偏移 82 的 "FAT32" 是 FAT32 的招牌；FAT12/16 那里是 "FAT12"/"FAT16" */
    if (memcmp(&s_meta[82], "FAT32", 5U) != 0) {
        return FML_FAT_ERR_NOMOUNT;
    }

    const uint16_t bps      = rd16(&s_meta[11]);
    const uint8_t  spc      = s_meta[13];
    const uint16_t rsvd     = rd16(&s_meta[14]);
    const uint8_t  nfat     = s_meta[16];
    const uint16_t root_ent = rd16(&s_meta[17]);
    const uint16_t fat16sz  = rd16(&s_meta[22]);
    const uint32_t tot32    = rd32(&s_meta[32]);
    const uint32_t fat_sz   = rd32(&s_meta[36]);
    const uint32_t root_cl  = rd32(&s_meta[44]);

    /* FAT32 的硬特征：每扇区 512 B、根目录条目数 0、FAT 大小 32 位 */
    if ((bps != FML_FAT_BLOCK_BYTES) || (root_ent != 0U) || (fat16sz != 0U)) {
        return FML_FAT_ERR_NOMOUNT;
    }
    if ((spc == 0U) || ((spc & (uint8_t)(spc - 1U)) != 0U) || (rsvd == 0U) || (nfat == 0U) ||
        (tot32 == 0U) || (fat_sz == 0U)) {
        return FML_FAT_ERR_NOMOUNT;
    }

    const uint32_t meta_sec = (uint32_t)rsvd + ((uint32_t)nfat * fat_sz);
    if (tot32 <= meta_sec) {
        return FML_FAT_ERR_NOMOUNT;
    }
    if ((root_cl < 2U) || (root_cl >= 0x0FFFFFF8UL)) {
        return FML_FAT_ERR_NOMOUNT;
    }

    fs->part_lba      = lba;
    fs->fat_lba       = lba + rsvd;
    fs->data_lba      = fs->fat_lba + ((uint32_t)nfat * fat_sz);
    fs->root_cluster  = root_cl;
    fs->sec_per_clust = spc;
    fs->max_cluster   = (tot32 - meta_sec) / spc + 2U;
    return FML_FAT_OK;
}

int fml_fat_mount(fml_fat_t *fs, fml_fat_read_t read)
{
    if ((fs == 0) || (read == 0)) {
        return FML_FAT_ERR_NOMOUNT;
    }
    fs->read = read;
    chain_reset();

    /* 情况一：整盘就是一个 FAT32 卷（超级软盘） */
    if (read_bpb(fs, 0U) == FML_FAT_OK) {
        return FML_FAT_OK;
    }

    /* 情况二：有 MBR，逐个分区试。SD 卡出厂基本都是这种 */
    if (fs->read(0U, s_meta) != 0) {
        return FML_FAT_ERR_IO;
    }
    if (rd16(&s_meta[510]) != 0xAA55U) {
        return FML_FAT_ERR_NOMOUNT;
    }
    for (uint32_t i = 0U; i < 4U; i++) {
        const uint8_t *e = &s_meta[446U + (i * 16U)];
        const uint32_t lba = rd32(&e[8]);
        if ((e[4] == 0U) || (lba == 0U)) {
            continue;
        }
        if (read_bpb(fs, lba) == FML_FAT_OK) {
            return FML_FAT_OK;
        }
    }
    return FML_FAT_ERR_NOMOUNT;
}

/* ---------------------------------------------------------- 簇链 */

/** 取 cluster 在 FAT 里的下一簇。4 字节条目不会跨 512 B 边界。 */
static int fat_next(const fml_fat_t *fs, uint32_t cluster, uint32_t *next)
{
    const uint32_t off = cluster * 4U;
    const uint32_t lba = fs->fat_lba + (off / FML_FAT_BLOCK_BYTES);

    if (lba != s_fat_lba) {
        if (fs->read(lba, s_fat) != 0) {
            return FML_FAT_ERR_IO;
        }
        s_fat_lba = lba;
    }
    *next = rd32(&s_fat[off % FML_FAT_BLOCK_BYTES]) & 0x0FFFFFFFUL;
    return FML_FAT_OK;
}

/** 文件里第 idx 个簇的簇号（顺序访问走缓存，跳读从首簇重走）。 */
static int chain_at(const fml_fat_t *fs, const fml_fat_file_t *f, uint32_t idx, uint32_t *out)
{
    if (s_chain_idx == idx) {
        *out = s_chain_cluster;
        return FML_FAT_OK;
    }

    uint32_t c;
    uint32_t i;
    if ((s_chain_idx != 0xFFFFFFFFUL) && (idx == (s_chain_idx + 1U))) {
        /* 缓存里存的是 idx-1 号簇，从这里前进一格就够 */
        c = s_chain_cluster;
        i = s_chain_idx;
    } else {
        c = f->first_cluster;
        i = 0U;
    }

    while (i < idx) {
        uint32_t n;
        const int rc = fat_next(fs, c, &n);
        if (rc != FML_FAT_OK) {
            return rc;
        }
        if ((n < 2U) || (n >= FML_FAT_EOC) || (n >= fs->max_cluster)) {
            return FML_FAT_ERR_CORRUPT;   /* 链断了但文件还没读完 */
        }
        c = n;
        i++;
    }

    s_chain_idx = idx;
    s_chain_cluster = c;
    *out = c;
    return FML_FAT_OK;
}

/** 数据簇 -> 该簇首块号。 */
static uint32_t cluster_lba(const fml_fat_t *fs, uint32_t cluster)
{
    return fs->data_lba + ((cluster - 2U) * (uint32_t)fs->sec_per_clust);
}

/* -------------------------------------------------------- 目录查找 */

static int name_eq(const uint8_t *ent, const char name11[11])
{
    for (uint32_t i = 0U; i < 11U; i++) {
        /* 两边都折叠成大写再比：卡上可能存小写，调用方传的名字也可能小写 */
        char a = (char)ent[i];
        char b = name11[i];
        if ((a >= 'a') && (a <= 'z')) {
            a = (char)(a - 32);
        }
        if ((b >= 'a') && (b <= 'z')) {
            b = (char)(b - 32);
        }
        if (a != b) {
            return 0;
        }
    }
    return 1;
}

int fml_fat_open(fml_fat_t *fs, const char name11[11], fml_fat_file_t *out)
{
    if ((fs == 0) || (name11 == 0) || (out == 0) || (fs->read == 0)) {
        return FML_FAT_ERR_CORRUPT;
    }
    if ((fs->root_cluster < 2U) || (fs->root_cluster >= fs->max_cluster)) {
        return FML_FAT_ERR_CORRUPT;
    }

    out->first_cluster = 0U;
    out->bytes = 0U;
    chain_reset();

    uint32_t cluster = fs->root_cluster;
    for (uint32_t guard = 0U; guard < 2048U; guard++) {
        const uint32_t base = cluster_lba(fs, cluster);
        for (uint32_t s = 0U; s < fs->sec_per_clust; s++) {
            if (fs->read(base + s, s_meta) != 0) {
                return FML_FAT_ERR_IO;
            }
            for (uint32_t k = 0U; k < (FML_FAT_BLOCK_BYTES / 32U); k++) {
                const uint8_t *e = &s_meta[k * 32U];
                if (e[0] == 0x00U) {
                    return FML_FAT_ERR_NOFILE;      /* 目录项到末尾 */
                }
                if (e[0] == 0xE5U) {
                    continue;                        /* 已删除 */
                }
                if ((e[11] & 0x3FU) == 0x0FU) {
                    continue;                        /* 长文件名辅助项 */
                }
                if ((e[11] & 0x10U) != 0U) {
                    continue;                        /* 子目录，不递归 */
                }
                if (name_eq(e, name11) == 0) {
                    continue;
                }
                const uint32_t first = (uint32_t)rd16(&e[26]) |
                                       ((uint32_t)rd16(&e[20]) << 16);
                const uint32_t bytes = rd32(&e[28]);
                if ((first < 2U) || (first >= fs->max_cluster) || (bytes == 0U)) {
                    return FML_FAT_ERR_NOFILE;      /* 空文件或簇号坏了 */
                }
                out->first_cluster = first;
                out->bytes = bytes;
                return FML_FAT_OK;
            }
        }

        uint32_t n;
        const int rc = fat_next(fs, cluster, &n);
        if (rc != FML_FAT_OK) {
            return rc;
        }
        if ((n < 2U) || (n >= FML_FAT_EOC) || (n >= fs->max_cluster)) {
            break;                                   /* 根目录走完 */
        }
        cluster = n;
    }
    return FML_FAT_ERR_NOFILE;
}

/* ------------------------------------------------------------ 根目录遍历 */

/** 11 字节 8.3 名 -> "NAME.EXT"，供诊断打印。 */
static void fmt_83(const uint8_t *ent, char *out)
{
    uint32_t n = 0U;
    for (uint32_t i = 0U; i < 8U; i++) {
        if (ent[i] != (uint8_t)' ') {
            out[n++] = (char)ent[i];
        }
    }
    uint32_t e = 8U;
    while ((e < 11U) && (ent[e] == (uint8_t)' ')) {
        e++;
    }
    if (e < 11U) {
        out[n++] = '.';
        for (uint32_t i = e; i < 11U; i++) {
            out[n++] = (char)ent[i];
        }
    }
    out[n] = '\0';
}

int fml_fat_list_root(fml_fat_t *fs, fml_fat_list_cb cb, void *ctx, uint32_t max)
{
    if ((fs == 0) || (cb == 0) || (fs->read == 0)) {
        return FML_FAT_ERR_CORRUPT;
    }
    if ((fs->root_cluster < 2U) || (fs->root_cluster >= fs->max_cluster)) {
        return FML_FAT_ERR_CORRUPT;
    }

    uint32_t found = 0U;
    uint32_t cluster = fs->root_cluster;
    for (uint32_t guard = 0U; guard < 2048U; guard++) {
        const uint32_t base = cluster_lba(fs, cluster);
        for (uint32_t s = 0U; s < fs->sec_per_clust; s++) {
            if (fs->read(base + s, s_meta) != 0) {
                return FML_FAT_ERR_IO;
            }
            for (uint32_t k = 0U; k < (FML_FAT_BLOCK_BYTES / 32U); k++) {
                const uint8_t *e = &s_meta[k * 32U];
                if (e[0] == 0x00U) {
                    return (int)found;
                }
                if ((e[0] == 0xE5U) || ((e[11] & 0x3FU) == 0x0FU) || ((e[11] & 0x10U) != 0U)) {
                    continue;
                }
                if ((e[11] & 0x08U) != 0U) {
                    continue;                        /* 卷标 */
                }
                char name[16];
                fmt_83(e, name);
                cb(name, rd32(&e[28]), ctx);
                found++;
                if ((max != 0U) && (found >= max)) {
                    return (int)found;
                }
            }
        }

        uint32_t n;
        const int rc = fat_next(fs, cluster, &n);
        if (rc != FML_FAT_OK) {
            return rc;
        }
        if ((n < 2U) || (n >= FML_FAT_EOC) || (n >= fs->max_cluster)) {
            break;
        }
        cluster = n;
    }
    return (int)found;
}

/* ------------------------------------------------------------ 读 */

int fml_fat_read(fml_fat_t *fs, const fml_fat_file_t *f, uint32_t off, void *buf, uint32_t len)
{
    if ((fs == 0) || (f == 0) || (buf == 0) || (fs->read == 0)) {
        return FML_FAT_ERR_CORRUPT;
    }
    if ((off > f->bytes) || ((f->bytes - off) < len)) {
        return FML_FAT_ERR_IO;          /* 越界：宁可报错也不返回半块数据 */
    }

    uint8_t *dst = (uint8_t *)buf;
    const uint32_t clust_bytes = (uint32_t)fs->sec_per_clust * FML_FAT_BLOCK_BYTES;

    while (len > 0U) {
        const uint32_t idx = off / clust_bytes;
        const uint32_t in_clust = off % clust_bytes;
        const uint32_t in_sec = in_clust % FML_FAT_BLOCK_BYTES;

        uint32_t cluster;
        const int rc = chain_at(fs, f, idx, &cluster);
        if (rc != FML_FAT_OK) {
            return rc;
        }
        const uint32_t lba = cluster_lba(fs, cluster) + (in_clust / FML_FAT_BLOCK_BYTES);
        if (fs->read(lba, s_meta) != 0) {
            return FML_FAT_ERR_IO;
        }

        uint32_t chunk = FML_FAT_BLOCK_BYTES - in_sec;
        if (chunk > len) {
            chunk = len;
        }
        memcpy(dst, &s_meta[in_sec], chunk);
        dst += chunk;
        off += chunk;
        len -= chunk;
    }
    return FML_FAT_OK;
}

const char *fml_fat_strerror(int rc)
{
    switch (rc) {
    case FML_FAT_OK:
        return "ok";
    case FML_FAT_ERR_NOMOUNT:
        return "no fat32 volume";
    case FML_FAT_ERR_NOFILE:
        return "file not found";
    case FML_FAT_ERR_IO:
        return "card read failed";
    case FML_FAT_ERR_CORRUPT:
        return "cluster chain corrupt";
    default:
        return "unknown";
    }
}
