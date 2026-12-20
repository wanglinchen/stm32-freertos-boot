/**
 * @file    fml_bootota.h
 * @brief   boot 自身 OTA：新 boot 包落到暂存区（S2-S3），下次启动搬到运行区（S0-S1）。
 *
 * 为什么必须"暂存 + 重启再搬"，不能收完就地覆盖：
 *   擦 S0 的时候 CPU 正在从 S0 取指，擦除一结束自己就没了。
 *   所以把"擦 + 写"压缩成一段不依赖 Flash 的 RAM 常驻代码，
 *   并且整段搬运发生在**启动最早期**（还没有任何状态要保）。
 *
 * 状态机（EEPROM 0xD0，8 字节）：
 *   magic('PEND') | ver_min? -> ver（待应用镜像的 img_ver）| crc16
 *   没有记录 = 没有待应用的 boot 升级。
 *
 * 启动判定顺序（fml_bootota_boot_guard）：
 *   1. 无记录            -> 正常启动
 *   2. 暂存区包校验失败  -> 清记录、告警、正常启动（不能让坏包把板子拖住）
 *   3. 运行区已是该版本  -> 说明上次搬运已成功、只是没来得及清记录 -> 清记录
 *   4. 运行区被写保护    -> 保留记录、打印提示（先 protect.ps1 -Action disable）
 *   5. 其余              -> 调 RAM 拷贝器搬运；成功即跳进新 boot，不再返回
 *
 * 掉电窗口：第 5 步擦掉 S0 之后掉电，运行区就是半成品，只能靠 SWD 恢复。
 *   F429 没有双 bank，这个窗口无法彻底消除——文档里必须写清楚，不能含糊。
 */
#ifndef FML_BOOTOTA_H
#define FML_BOOTOTA_H

#include <stdint.h>
#include "fml_image.h"
#include "fml_ota.h"

#define FML_BOOTOTA_PEND_MAGIC     0x444E4550UL   /* 'P''E''N''D'（小端） */
#define FML_BOOTOTA_PEND_ADDR      0xD0U
#define FML_BOOTOTA_PEND_SIZE      8U
#define FML_BOOTOTA_PEND_CRC_SPAN  6U

/** 读待应用记录：0 = 有待应用升级（*ver 已写）；-1 = 无记录；-2 = EEPROM 读失败。 */
int fml_bootota_pending(uint16_t *ver);

/** 写待应用记录（收包校验通过后调用）。 */
int fml_bootota_set_pending(uint16_t ver);

/** 清待应用记录。 */
int fml_bootota_clear_pending(void);

/** 校验暂存区的 boot 包（Reset 必须落在运行区）。 */
int fml_bootota_stage_check(fml_image_info_t *info);

/** 接收 boot 包到暂存区；成功后自动置 pending。 */
int fml_bootota_receive(fml_ota_progress_t progress);

/**
 * @brief 启动早期的 boot 自更新闸门。
 * @return 0 = 继续正常启动（无事可做 / 已处理完 / 失败已放弃）
 * @note  搬运成功时不会返回：直接从 RAM 切到新镜像。
 */
int fml_bootota_boot_guard(void);

#endif /* FML_BOOTOTA_H */
