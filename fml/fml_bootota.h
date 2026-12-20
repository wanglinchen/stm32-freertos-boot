/**
 * @file    fml_bootota.h
 * @brief   boot 自身 OTA：新包写进**非活动副本**，切记录，下次复位由跳板跳过去。
 *
 * 与 v1.11 的根本区别：不再有"暂存区 + RAM 拷贝器 + 下次启动擦运行区"。
 *   旧方案擦的是自己正在执行的扇区，擦到一半掉电就是砖（`fml_bootota_copy_ram`）；
 *   新方案只写另一个副本，跳板按记录选，掉电最坏损失那个副本，另一份照跑。
 *
 * 没有 pending 记录：EEPROM 0xD0 那套已废弃。
 *   "新副本已写好、下次跳它"就是 fml_bootslot 记录本身，多一个中间状态只多一个掉电点。
 *
 * 收包流程（fml_bootota_receive）：
 *   1. 读 boot 槽记录，非活动副本 = 1 - 记录里的 slot（无记录时按 A 活动、写 B）
 *   2. 收块 0 拿包大小，收首块按包内 Reset 判归属：落在**活动副本**区间就拒收
 *      （-11，等于 SD 路径的 FML_SD_ERR_ACTIVE），此时一个扇区都没擦
 *   3. 擦非活动副本扇区、逐块落盘、CRC32 + 验签
 *   4. Reset 必须落在**该副本自己的 payload 区间**——它就在原地执行，不搬家，
 *      这一点和旧方案相反（旧方案要求 Reset 指向运行区）
 *   5. fml_bootslot_switch(该副本)：落盘即生效，下次复位跳板跳它
 *
 * 掉电语义：第 2 步任意位置掉电，只损坏非活动副本；记录没切，跳板继续跳原地那份。
 */
#ifndef FML_BOOTOTA_H
#define FML_BOOTOTA_H

#include <stdint.h>
#include "fml_image.h"
#include "fml_ota.h"

/** 当前活动副本：0 = A，1 = B。无记录时返回 A（跳板在那种情况下会按版本号兜底）。 */
int fml_bootota_active_slot(void);

/** 准备写入的目标副本 = 非活动副本。 */
int fml_bootota_target_slot(void);

/** 校验某个副本里的包（Reset 必须落在该副本自己的区间内）。 */
int fml_bootota_copy_check(uint8_t slot, fml_image_info_t *info);

/** 接收 boot 包到非活动副本；成功后切记录（下次复位生效）。 */
int fml_bootota_receive(fml_ota_progress_t progress);

#endif /* FML_BOOTOTA_H */
