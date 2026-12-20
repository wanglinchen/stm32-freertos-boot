/**
 * @file    fml_bootslot.h
 * @brief   boot 槽记录：告诉跳板"该跳哪个 boot 副本"（AT24C02 双副本）。
 *
 * 为什么和 fml_meta 分开、不复用：
 *   fml_meta 记的是 app 的 A/B 槽（boot 跳 runtime 用），fml_bootslot 记的是
 *   boot 自己的 A/B 副本（跳板跳 boot 用）。两套计数必须互不干扰——
 *   boot 崩了不能连累 app 的回滚计数，反之亦然。
 *
 * 布局（EEPROM 0x10 / 0x90，与 app 元数据的 0x00 / 0x80 完全对称）：
 *   每份 12 字节：u32 magic | u16 seq | u8 slot | u8 btry | u16 crc16 | u16 rsvd
 *   magic = 'BTSL'，CRC16 覆盖前 8 字节，写法则照搬 fml_meta：
 *   只覆盖"较旧"的那一份 + 回读校验，任何时刻掉电都至少留一份完整记录。
 *
 * btry 语义（与 app 侧同构，主体从 boot 换成跳板）：
 *   跳板选中某副本、跳转前 btry+1 并落盘；该 boot 初始化完成后清 0。
 *   连续 3 次没走到清零点 = 这个副本起不来，跳板换另一个副本并复位 btry。
 *
 * 谁是"活动副本"：只由这份记录决定。记录无效时跳板按版本号兜底（见设计文档 §4.2），
 * 但 boot 自己收包时必须知道"我现在跑在哪个副本上"，才能把新包写进另一个。
 */
#ifndef FML_BOOTSLOT_H
#define FML_BOOTSLOT_H

#include <stdint.h>

#define FML_BOOTSLOT_MAGIC      0x4C535442UL   /* 'B''T''S''L'（小端） */
#define FML_BOOTSLOT_COPY0      0x10U
#define FML_BOOTSLOT_COPY1      0x90U
#define FML_BOOTSLOT_SIZE       12U
#define FML_BOOTSLOT_CRC_SPAN   8U             /* magic+seq+slot+btry */

typedef struct {
    uint8_t  slot;      /* 活动副本：0 = A，1 = B */
    uint8_t  btry;      /* 已尝试次数（未清零） */
    uint16_t seq;       /* 递增序号，用于挑最新副本 */
    int      valid;     /* 1 = 来自 EEPROM 的有效记录 */
} fml_bootslot_t;

/** 读记录：两份取 seq 较大的有效份；0 = 至少一份可用，-1 = 无有效记录（*s 置 A/0/0）。 */
int fml_bootslot_load(fml_bootslot_t *s);

/** 写记录：只覆盖较旧副本，写完回读校验；0 成功。 */
int fml_bootslot_commit(const fml_bootslot_t *s);

/** 切到指定副本并清零 btry（boot 收到新包、校验通过后调用）。 */
int fml_bootslot_switch(uint8_t slot);

/** 清零 btry（boot 初始化完成、表示这次启动成功）。已经是 0 时不写 EEPROM。 */
int fml_bootslot_clear_btry(void);

/** 清空记录（两份写全 0，load 之后返回"无记录"）。迁移与恢复模式用。 */
int fml_bootslot_clear(void);

#endif /* FML_BOOTSLOT_H */
