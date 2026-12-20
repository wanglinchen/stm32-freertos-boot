/**
 * @file    fml_panic.h
 * @brief   跨复位的 panic 记录（AT24C02 0xE0 起 32 字节）。
 *
 * 为什么需要：
 *   runtime 崩了以后如果只是停机亮灯，现场只能看到"亮红灯/不亮"，
 *   无法知道崩在哪、崩了几次。把崩溃现场落到 EEPROM，下次 boot 起来
 *   就能在串口上打出 `[boot] last panic: ...`，不需要拆机接调试器。
 *
 * 为什么放 EEPROM 而不是 RTC 备份寄存器：
 *   备份寄存器要求开 PWR 时钟 + DBP，还得处理 RTC 域的读时序差异；
 *   而 EEPROM 这条通路 boot 与 runtime 都已有实现，且断电也不丢。
 *
 * 布局（与 runtime 的 bsl_panic.c 必须逐字节一致，总 32 B = 4 个 EEPROM 页）：
 *   0xE0  magic    u32   'P''A''N''I'
 *   0xE4  kind     u8    见 FML_PANIC_KIND_*
 *   0xE5  slot     u8    panic 时所在槽（0=A，1=B，0xFF=未知）
 *   0xE6  count    u16   连续 panic 次数（boot 打印后清零时保留 0）
 *   0xE8  pc       u32   出错指令地址 / panic 调用点
 *   0xEC  lr       u32   链接寄存器
 *   0xF0  cfsr     u32   Cortex-M4 配置故障状态
 *   0xF4  hfsr     u32   硬故障状态
 *   0xF8  rsvd     u32
 *   0xFC  crc16    u16 | rsvd2 u16
 *  CRC16-CCITT（init 0xFFFF）覆盖前 28 字节（到 rsvd 为止，不含 crc16 自身）。
 *
 * 写入策略：runtime 侧先写前面各字段、最后写 magic，掉电最多留下"magic 不匹配"的
 * 半条记录，boot 会当成"无记录"处理，不会误报。
 */
#ifndef FML_PANIC_H
#define FML_PANIC_H

#include <stdint.h>

#define FML_PANIC_MAGIC     0x494E4150UL   /* 'P''A''N''I'（小端） */
#define FML_PANIC_ADDR      0xE0U
#define FML_PANIC_REC_SIZE  32U
#define FML_PANIC_CRC_SPAN  28U
#define FML_PANIC_SLOT_NONE 0xFFU

/* kind：与 runtime bsl_panic.h 同值，两边改动必须同步 */
#define FML_PANIC_KIND_HARDFAULT   0U
#define FML_PANIC_KIND_MEMMANAGE   1U
#define FML_PANIC_KIND_BUSFAULT    2U
#define FML_PANIC_KIND_USAGEFAULT  3U
#define FML_PANIC_KIND_ASSERT      4U
#define FML_PANIC_KIND_PANIC       5U
#define FML_PANIC_KIND_IRQ         6U
#define FML_PANIC_KIND_STACK       7U
#define FML_PANIC_KIND_HEAP        8U

typedef struct {
    uint32_t magic;
    uint8_t  kind;
    uint8_t  slot;
    uint16_t count;
    uint32_t pc;
    uint32_t lr;
    uint32_t cfsr;
    uint32_t hfsr;
    uint32_t rsvd;
    uint16_t crc16;
    uint16_t rsvd2;
} fml_panic_rec_t;

/** kind 转短名（串口带宽有限，用英文缩写）。 */
const char *fml_panic_kind_str(uint8_t kind);

/**
 * @brief 读记录。
 * @return 0 = 有有效记录（已填 out）；-1 = 无记录/记录损坏/EEPROM 不在
 */
int fml_panic_load(fml_panic_rec_t *out);

/** 清记录（boot 打印完后调用，避免每次启动都重复报同一条旧崩溃）。 */
int fml_panic_clear(void);

#endif /* FML_PANIC_H */
