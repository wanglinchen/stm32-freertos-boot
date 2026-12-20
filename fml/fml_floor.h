/**
 * @file    fml_floor.h
 * @brief   防降级下限（anti-rollback floor），AT24C02 0xC0 单副本 12 字节。
 *
 * 布局（EEPROM 0xC0 起，避开 panic 记录 0xE0）：
 *   u32 magic | u16 ver_min | u16 rsvd | u16 crc16 | u16 rsvd2
 *   crc16 覆盖前 8 字节。
 *
 * 语义（REQ-BOOT-012）：
 *   img_ver < ver_min 的镜像，即使 CRC/签名都对，也判为"不可用"，不参与选槽。
 *
 * 为什么不自动提升下限：
 *   自动把下限提到"刚启动过的版本"，会把"新版本起不来 → 回滚到旧槽"这条路
 *   直接锁死：旧槽版本号一定低于新下限，回滚过去就被拒，等于亲手把变砖做出来。
 *   所以只允许在恢复模式里由人显式 `floor <n>` 提升。
 */
#ifndef FML_FLOOR_H
#define FML_FLOOR_H

#include <stdint.h>

#define FML_FLOOR_MAGIC     0x524C4F46UL   /* 'F''L''O''R'（小端） */
#define FML_FLOOR_ADDR      0xC0U
#define FML_FLOOR_REC_SIZE  12U
#define FML_FLOOR_CRC_SPAN  8U

/**
 * @brief 读下限。
 * @param ver_min 输出：允许运行的最低 img_ver
 * @return 0 = 有有效记录（*ver_min 已写）；-1 = 无记录（视作下限 0）；-2 = EEPROM 读失败
 */
int fml_floor_load(uint16_t *ver_min);

/**
 * @brief 写下限。
 * @return 0 成功；-2 器件不在/写失败；-4 回读不一致
 */
int fml_floor_set(uint16_t ver_min);

/** 清下限（写成全 0，load 之后视作 0）。 */
int fml_floor_clear(void);

#endif /* FML_FLOOR_H */
