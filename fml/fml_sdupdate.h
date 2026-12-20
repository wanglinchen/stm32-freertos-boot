/**
 * @file    fml_sdupdate.h
 * @brief   从 SD 卡读整包、写进 A/B 槽或 boot 暂存区。
 *
 * 与串口升级的差别只在"字节从哪来"：
 *   串口：YMODEM 逐块收 → 落盘 → 校验
 *   SD 卡：按文件（FAT32）或按固定块号读 → 落盘 → 校验
 * 落盘与校验走的是同一套（bsl_flash + fml_image_check_vec），
 * 所以 CRC32、HMAC-SHA256 验签、Reset 向量范围检查、防降级下限全部自动继承。
 *
 * 两种包来源，运行期自动选：
 *   1) 文件优先：卡是 FAT32、根目录里有 8.3 名 `UPDATE.BIN`（app 包）
 *      或 `BOOT.BIN`（boot 包）→ 按文件读。用户在电脑上直接拖进去即可。
 *      只读、只认根目录、只认 8.3 名（长文件名 / exFAT / 子目录都不支持）。
 *   2) 裸块回退：卡不是 FAT32 或没有上述文件 → 退回从第 FML_SD_PKG_LBA 块
 *      起读整包（老的产线写法）：
 *        dd if=update.bin of=\\.\X: bs=512 seek=1024 conv=notrunc
 *   两条路的包头、体积、目标区、验签规则完全一致，日志会打出用的是哪个来源。
 */
#ifndef FML_SD_UPDATE_H
#define FML_SD_UPDATE_H

#include <stdint.h>

/**
 * 卡上整包起始块号（裸块回退用）。
 *
 * 2048 是"很多卡第一个分区正好起步"的位置——往那儿写裸包会把 FAT32 的
 * BPB 一起覆盖掉，卡就废了。1024 落在 MBR(0) 与首个分区(2048) 之间的
 * 对齐空洞里，文件系统永远不会碰，写坏不了文件系统。
 * 代价：手搓的分区表若把分区起始压到 1024 以内（几乎不会），裸块路不可用，
 * fml_sd_put() 会直接拒写并提示走 FAT32 文件路。
 */
#ifndef FML_SD_PKG_LBA
#define FML_SD_PKG_LBA      1024U
#endif

/** 包来源（fml_sd_info_t.source）。 */
#define FML_SD_SRC_NONE     0U   /* 没认到卡 */
#define FML_SD_SRC_RAW      1U   /* 从 FML_SD_PKG_LBA 读裸块 */
#define FML_SD_SRC_FILE     2U   /* FAT32 根目录里的文件 */

/** 进度回调（已写/总数），可为 NULL。 */
typedef void (*fml_sd_progress_t)(uint32_t done, uint32_t total);

/** 返回码（全部 ≤ 0）。 */
#define FML_SD_OK           0
#define FML_SD_ERR_NOCARD  (-1)   /* 没认到卡 */
#define FML_SD_ERR_HDR     (-2)   /* 卡上包的头部非法（magic/hdr_ver/size） */
#define FML_SD_ERR_TOOBIG  (-3)   /* 包比目标区大 */
#define FML_SD_ERR_READ    (-4)   /* 读卡失败 */
#define FML_SD_ERR_VOLT    (-5)   /* 电压低于 PVD 阈值 */
#define FML_SD_ERR_ERASE   (-6)   /* 擦除失败 */
#define FML_SD_ERR_WRITE   (-7)   /* 写 Flash 失败 */
#define FML_SD_ERR_VERIFY  (-8)   /* 整体校验失败（CRC32 / 未签名 / 验签不符） */
#define FML_SD_ERR_FLOOR   (-9)   /* 版本低于防降级下限 */
#define FML_SD_ERR_WRP     (-10)  /* 目标区被写保护 */

/** 卡与卡上包的只读概览（CLI 的 `sd` 命令用）。 */
typedef struct {
    uint8_t  present;      /* 1 = 认到卡 */
    uint8_t  card_type;    /* 0 无卡 / 1 SDSC / 2 SDHC·SDXC */
    uint8_t  source;       /* FML_SD_SRC_xxx：这个包是从文件还是裸块读的 */
    uint32_t blocks;       /* 卡容量（512 B 块），SDSC 为 0 */
    uint32_t file_bytes;   /* 文件来源时的文件长度，裸块为 0 */
    int      pkg_rc;       /* 0 = 卡上包头合法；否则是上面的错误码 */
    uint16_t img_ver;
    uint32_t payload_size;
    uint32_t crc32;
    uint32_t build_id;
} fml_sd_info_t;

/** 探测卡与卡上的包；只读，不动 Flash。返回 0（探测本身完成）或负值。 */
int fml_sd_info(fml_sd_info_t *out);

/**
 * @brief 诊断：打印 FAT32 挂载结果与根目录里的前几个文件（只读，不动卡）。
 * @return FML_SD_OK 卡与文件系统都正常；否则为 FML_SD_ERR_xxx / FML_FAT_ERR_xxx
 */
int fml_sd_diag(void);

/**
 * @brief 把串口收下来的整包预置到卡上 FML_SD_PKG_LBA 起的连续块（写卡）。
 * @note  协议：先收 4 字节小端长度，随后每 512 B 回一个 0x06；末块用 0xFF 补齐。
 *        写完立刻回读比 CRC。上位机：scripts/sdput.ps1。
 */
int fml_sd_put(void);
/** 最近一次认定到的来源名（"UPDATE.BIN" / "LBA 2048"），失败时给上一条。 */
const char *fml_sd_source_name(void);

/**
 * @brief 把卡上的整包写进 app 槽。
 * @param slot     0 = A，1 = B
 * @param progress 可为 NULL
 * @return FML_SD_OK 或负值
 * @note  成功只代表"槽里已是校验通过的镜像"，切槽由调用方做（fml_meta_switch_slot）。
 */
int fml_sd_update_slot(uint8_t slot, fml_sd_progress_t progress);

/**
 * @brief 把卡上的 boot 整包写进暂存区（S2-S3）。
 * @note  成功后调用方需要 fml_bootota_set_pending()，下次上电由 boot_guard 搬运。
 */
int fml_sd_update_boot(fml_sd_progress_t progress);

/** 返回码的短说明（日志/CLI 共用）。 */
const char *fml_sd_strerror(int rc);

#endif /* FML_SD_UPDATE_H */
