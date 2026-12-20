/**
 * @file    fml_meta.c
 */
#include "fml_meta.h"
#include "bsl_eeprom.h"

#include <string.h>

/* 记录前 8 字节（magic/seq/slot/btry）参与 CRC，rsvd 不参与。 */
#define CRC_SPAN 8U

typedef struct {
    uint32_t magic;
    uint16_t seq;
    uint8_t  slot;
    uint8_t  btry;
    uint16_t crc16;
    uint16_t rsvd;
} meta_rec_t;

_Static_assert(sizeof(meta_rec_t) == FML_META_REC_SIZE, "meta_rec_t size mismatch");

uint16_t fml_meta_crc16(const uint8_t *data, uint32_t len)
{
    uint16_t crc = 0xFFFFU;

    for (uint32_t i = 0U; i < len; i++) {
        crc ^= (uint16_t)((uint16_t)data[i] << 8);
        for (uint32_t b = 0U; b < 8U; b++) {
            if ((crc & 0x8000U) != 0U) {
                crc = (uint16_t)((uint16_t)(crc << 1) ^ 0x1021U);
            } else {
                crc = (uint16_t)(crc << 1);
            }
        }
    }
    return crc;
}

static int rec_ok(const meta_rec_t *r)
{
    if (r->magic != FML_META_MAGIC) {
        return 0;
    }
    if (r->slot >= 2U) {
        return 0;
    }
    return (fml_meta_crc16((const uint8_t *)r, CRC_SPAN) == r->crc16) ? 1 : 0;
}

static int read_copy(uint8_t base, meta_rec_t *out)
{
    if (bsl_eeprom_read(base, (uint8_t *)out, FML_META_REC_SIZE) != 0) {
        return -1;
    }
    return rec_ok(out) ? 0 : -2;
}

static void fill_rec(meta_rec_t *r, const fml_meta_t *m)
{
    memset(r, 0, sizeof(*r));
    r->magic = FML_META_MAGIC;
    r->seq   = m->seq;
    r->slot  = m->slot;
    r->btry  = m->btry;
    r->crc16 = fml_meta_crc16((const uint8_t *)r, CRC_SPAN);
}

/** seq 比较：处理 16 位回绕，差值在 ±32768 内视为"更新"。 */
static int seq_newer(uint16_t a, uint16_t b)
{
    return (int16_t)(a - b) > 0;
}

int fml_meta_load(fml_meta_t *meta)
{
    if (meta == 0) {
        return -1;
    }

    meta_rec_t r0;
    meta_rec_t r1;
    const int ok0 = (read_copy(FML_META_COPY0, &r0) == 0);
    const int ok1 = (read_copy(FML_META_COPY1, &r1) == 0);

    const meta_rec_t *pick;
    if (ok0 != 0 && ok1 != 0) {
        pick = seq_newer(r0.seq, r1.seq) ? &r0 : &r1;
    } else if (ok0 != 0) {
        pick = &r0;
    } else if (ok1 != 0) {
        pick = &r1;
    } else {
        meta->slot  = 0U;
        meta->btry  = 0U;
        meta->seq   = 0U;
        meta->valid = 0;
        return -1;
    }

    meta->slot  = pick->slot;
    meta->btry  = pick->btry;
    meta->seq   = pick->seq;
    meta->valid = 1;
    return 0;
}

int fml_meta_commit(const fml_meta_t *meta)
{
    if (meta == 0) {
        return -1;
    }

    meta_rec_t r0;
    meta_rec_t r1;
    const int ok0 = (read_copy(FML_META_COPY0, &r0) == 0);
    const int ok1 = (read_copy(FML_META_COPY1, &r1) == 0);

    /* 目标：较旧（或损坏）的那一份。都无效就写副本 0。 */
    uint8_t target = FML_META_COPY0;
    if (ok0 != 0 && ok1 != 0) {
        target = seq_newer(r0.seq, r1.seq) ? FML_META_COPY1 : FML_META_COPY0;
    } else if (ok0 != 0) {
        target = FML_META_COPY1;
    }

    meta_rec_t rec;
    fill_rec(&rec, meta);

    if (bsl_eeprom_write(target, (const uint8_t *)&rec, FML_META_REC_SIZE) != 0) {
        return -2;
    }

    /* 回读校验：EEPROM 写成功但内容不对（地址错位/器件异常）必须能被发现 */
    meta_rec_t back;
    if (bsl_eeprom_read(target, (uint8_t *)&back, FML_META_REC_SIZE) != 0) {
        return -3;
    }
    if (memcmp(&rec, &back, FML_META_REC_SIZE) != 0) {
        return -4;
    }
    return 0;
}

int fml_meta_clear_btry(void)
{
    fml_meta_t m;

    if (fml_meta_load(&m) != 0) {
        /* 没有有效记录：运行在单槽退化模式，没必要写 EEPROM */
        return -1;
    }
    if (m.btry == 0U) {
        return 0;      /* 已经干净，避免每次启动都写一遍 EEPROM */
    }
    m.btry = 0U;
    m.seq  = (uint16_t)(m.seq + 1U);
    return fml_meta_commit(&m);
}

int fml_meta_switch_slot(uint8_t slot)
{
    fml_meta_t m;

    if (slot >= 2U) {
        return -1;
    }
    if (fml_meta_load(&m) != 0) {
        m.slot = slot;
        m.btry = 0U;
        m.seq  = 1U;
    } else {
        m.slot = slot;
        m.btry = 0U;
        m.seq  = (uint16_t)(m.seq + 1U);
    }
    return fml_meta_commit(&m);
}

int fml_meta_clear(void)
{
    uint8_t zero[FML_META_REC_SIZE];

    /* 两份副本都写成全 0：magic 不匹配 -> load 返回"无记录"。
     * 只写一份是不够的——另一份的 seq 仍然有效，会立刻被选回去。 */
    for (uint32_t i = 0U; i < FML_META_REC_SIZE; i++) {
        zero[i] = 0U;
    }
    if (bsl_eeprom_write(FML_META_COPY0, zero, FML_META_REC_SIZE) != 0) {
        return -1;
    }
    if (bsl_eeprom_write(FML_META_COPY1, zero, FML_META_REC_SIZE) != 0) {
        return -2;
    }
    return 0;
}
