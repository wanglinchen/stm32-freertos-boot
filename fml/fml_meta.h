/**
 * @file    fml_meta.h
 * @brief   OTA 元数据（当前生效槽 / 尝试次数 / 序号），AT24C02 双副本。
 *
 * 布局（EEPROM 0x00 起）：
 *   副本 0 @ 0x00，副本 1 @ 0x80，每份 12 字节：
 *     u32 magic | u16 seq | u8 slot | u8 btry | u16 crc16 | u16 rsvd
 * 写入永远只覆盖"较旧"的那一份，任何时刻断电都至少留着一份完整记录。
 *
 * btry 语义（REQ-OTA-001 R-AB-5/R-AB-6）：
 *   boot 跳转前 +1 并落盘；runtime 起来后清 0。
 *   因此"连续失败 3 次"= app 三次都没能跑到清零点（HardFault/看门狗/卡死），
 *   boot 据此换槽。
 */
#ifndef FML_META_H
#define FML_META_H

#include <stdint.h>

#define FML_META_MAGIC      0x544F4F42UL   /* 'B''O''O''T'（小端） */
#define FML_META_COPY0      0x00U
#define FML_META_COPY1      0x80U
#define FML_META_REC_SIZE   12U
#ifndef FML_TRY_MAX
#define FML_TRY_MAX         3U             /* 同一槽允许的连续启动尝试次数 */
#endif

typedef struct {
    uint8_t  slot;      /* 生效槽：0 = A，1 = B */
    uint8_t  btry;      /* 已尝试次数（未清零） */
    uint16_t seq;       /* 递增序号，用于挑最新副本 */
    int      valid;     /* 1 = 来自 EEPROM 的有效记录 */
} fml_meta_t;

/** 读元数据：两份副本取 seq 较大的有效份；0 = 至少一份可用，-1 = 无有效记录。 */
int fml_meta_load(fml_meta_t *meta);

/** 写元数据：只覆盖较旧副本，写完回读校验；0 成功。 */
int fml_meta_commit(const fml_meta_t *meta);

/** 递增序号并清零 btry（runtime 启动后调用，表示这次启动成功）。 */
int fml_meta_clear_btry(void);

/** 把元数据指向指定槽并清零 btry（升级成功后调用）。 */
int fml_meta_switch_slot(uint8_t slot);

/**
 * @brief 清空元数据：两份副本都写成全 0，load 之后返回"无记录"。
 * @return 0 成功；-1/-2 写副本 0/1 失败
 * @note  恢复模式的 `clear` 命令用它回到"按 A 槽启动、无回滚计数"的初态。
 */
int fml_meta_clear(void);

/** CRC16-CCITT（poly 0x1021，init 0xFFFF）。 */
uint16_t fml_meta_crc16(const uint8_t *data, uint32_t len);

#endif /* FML_META_H */
