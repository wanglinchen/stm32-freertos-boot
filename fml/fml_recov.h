/**
 * @file    fml_recov.h
 * @brief   恢复模式重试计数（AT24C02 0xA0 起 16 字节）。
 *
 * 为什么需要：
 *   两槽都坏时 boot 进恢复模式，告警 1.5 s 后武装 IWDG，6 s 复位重来。
 *   如果没人处理，这个循环会**一夜不停**：灯一直在闪、蜂鸣一直在滴、
 *   引脚一直在被看门狗复位。产线上最怕的就是这种"看起来在工作其实在空转"。
 *   所以记一个跨复位的计数：连续进恢复模式超过 FML_RECOV_MAX 次就停止自动复位，
 *   停在 shell 等人来（灯继续闪，声音停掉），把"需要人工"这件事明确下来。
 *
 * 布局（16 B，1 个 EEPROM 页）：
 *   0xA0 magic u32 'R''C''V''R'（小端 0x52564352）
 *   0xA4 cnt   u8  连续进恢复模式次数（饱和到 255）
 *   0xA5 rsvd  u8
 *   0xA6 rsvd2 u16
 *   0xA8 rsvd3 u32
 *   0xAC crc16 u16 | rsvd4 u16
 *  CRC16-CCITT（init 0xFFFF）覆盖前 12 字节。
 *
 * 失败方向：读不出/校验不过一律当 0（重新计数）。计数丢失只会让设备"多试几轮"，
 * 不会让它提前放弃——这个方向比反过来安全得多。
 */
#ifndef FML_RECOV_H
#define FML_RECOV_H

#include <stdint.h>

#define FML_RECOV_MAGIC   0x52564352UL   /* 'R''C''V''R'（小端） */
#define FML_RECOV_ADDR    0xA0U
#define FML_RECOV_REC_SIZE 16U
#define FML_RECOV_CRC_SPAN 12U
#ifndef FML_RECOV_MAX
#define FML_RECOV_MAX     5U             /* 连续 6 次进恢复模式后停止自动复位 */
#endif

typedef struct {
    uint32_t magic;
    uint8_t  cnt;
    uint8_t  rsvd;
    uint16_t rsvd2;
    uint32_t rsvd3;
    uint16_t crc16;
    uint16_t rsvd4;
} fml_recov_t;

/**
 * @brief 读计数。无记录/损坏/EEPROM 不在都返回 0。
 * @return 0 = 读到了（out_cnt 有效）；-1 = 按 0 处理
 */
int fml_recov_load(uint8_t *out_cnt);

/**
 * @brief 计数 +1 并落盘。
 * @param out_cnt 输出落盘后的计数（即使写失败也给出内存值，供本运行期使用）
 * @return 0 = 已落盘；<0 = 写失败（本次运行仍按 out_cnt 判断）
 */
int fml_recov_bump(uint8_t *out_cnt);

/** 清零计数（跳转 runtime 前调用：说明这次不是"进不去"，恢复正常）。 */
int fml_recov_clear(void);

#endif /* FML_RECOV_H */
