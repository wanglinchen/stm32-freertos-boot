/**
 * @file    fml_bootslot.c
 *
 * 写法则与 fml_meta.c 完全一致（只覆盖较旧副本 + 回读校验），
 * 差别只有 magic、地址、以及"seq 从 1 起而不是 0"这一个细节：
 * 记录全 0 时 seq 也是 0，所以 seq=0 的合法记录必须避开——
 * 否则"刚写过的一份"会被当成"没写过"。
 */
#include "fml_bootslot.h"

#include "bsl_eeprom.h"
#include "fml_image.h"
#include "fml_meta.h"

#include <string.h>

typedef struct {
    uint32_t magic;
    uint16_t seq;
    uint8_t  slot;
    uint8_t  btry;
    uint16_t crc16;
    uint16_t rsvd;
} rec_t;

_Static_assert(sizeof(rec_t) == FML_BOOTSLOT_SIZE, "boot 槽记录必须是 12 字节");

static int rec_ok(const rec_t *r)
{
    if (r->magic != FML_BOOTSLOT_MAGIC) {
        return 0;
    }
    if (r->slot >= FML_BOOT_COUNT) {
        return 0;
    }
    if (r->seq == 0U) {
        return 0;                       /* seq 0 留给"未写过" */
    }
    return (fml_meta_crc16((const uint8_t *)r, FML_BOOTSLOT_CRC_SPAN) == r->crc16) ? 1 : 0;
}

static int read_copy(uint8_t addr, rec_t *out)
{
    if (bsl_eeprom_read(addr, (uint8_t *)out, FML_BOOTSLOT_SIZE) != 0) {
        return -1;
    }
    return rec_ok(out) ? 0 : -2;
}

static int seq_newer(uint16_t a, uint16_t b)
{
    return (int16_t)(a - b) > 0;
}

int fml_bootslot_load(fml_bootslot_t *s)
{
    if (s == 0) {
        return -1;
    }

    rec_t r0;
    rec_t r1;
    const int ok0 = (read_copy(FML_BOOTSLOT_COPY0, &r0) == 0);
    const int ok1 = (read_copy(FML_BOOTSLOT_COPY1, &r1) == 0);

    const rec_t *pick;
    if (ok0 != 0 && ok1 != 0) {
        pick = seq_newer(r0.seq, r1.seq) ? &r0 : &r1;
    } else if (ok0 != 0) {
        pick = &r0;
    } else if (ok1 != 0) {
        pick = &r1;
    } else {
        /* 无记录：按 A 启动、无回滚计数。跳板在同样情况下会再按版本号兜底。 */
        s->slot  = FML_BOOT_A;
        s->btry  = 0U;
        s->seq   = 0U;
        s->valid = 0;
        return -1;
    }

    s->slot  = pick->slot;
    s->btry  = pick->btry;
    s->seq   = pick->seq;
    s->valid = 1;
    return 0;
}

int fml_bootslot_commit(const fml_bootslot_t *s)
{
    if (s == 0) {
        return -1;
    }
    if (s->slot >= FML_BOOT_COUNT) {
        return -1;
    }
    /* seq 0 是"未写过"的哨兵，落盘时不许出现 */
    if (s->seq == 0U) {
        return -1;
    }

    rec_t r0;
    rec_t r1;
    const int ok0 = (read_copy(FML_BOOTSLOT_COPY0, &r0) == 0);
    const int ok1 = (read_copy(FML_BOOTSLOT_COPY1, &r1) == 0);

    uint8_t target = FML_BOOTSLOT_COPY0;
    if (ok0 != 0 && ok1 != 0) {
        target = seq_newer(r0.seq, r1.seq) ? FML_BOOTSLOT_COPY1 : FML_BOOTSLOT_COPY0;
    } else if (ok0 != 0) {
        target = FML_BOOTSLOT_COPY1;
    }

    rec_t rec;
    memset(&rec, 0, sizeof(rec));
    rec.magic = FML_BOOTSLOT_MAGIC;
    rec.seq   = s->seq;
    rec.slot  = s->slot;
    rec.btry  = s->btry;
    rec.crc16 = fml_meta_crc16((const uint8_t *)&rec, FML_BOOTSLOT_CRC_SPAN);

    if (bsl_eeprom_write(target, (const uint8_t *)&rec, FML_BOOTSLOT_SIZE) != 0) {
        return -2;
    }

    rec_t back;
    if (bsl_eeprom_read(target, (uint8_t *)&back, FML_BOOTSLOT_SIZE) != 0) {
        return -3;
    }
    if (memcmp(&rec, &back, FML_BOOTSLOT_SIZE) != 0) {
        return -4;
    }
    return 0;
}

int fml_bootslot_switch(uint8_t slot)
{
    fml_bootslot_t s;

    if (slot >= FML_BOOT_COUNT) {
        return -1;
    }
    if (fml_bootslot_load(&s) != 0) {
        s.slot  = slot;
        s.btry  = 0U;
        s.seq   = 1U;
        s.valid = 1;
    } else {
        s.slot = slot;
        s.btry = 0U;
        s.seq  = (uint16_t)(s.seq + 1U);
        if (s.seq == 0U) {
            s.seq = 1U;                 /* 16 位回绕，跳过哨兵 */
        }
    }
    return fml_bootslot_commit(&s);
}

int fml_bootslot_clear_btry(void)
{
    fml_bootslot_t s;

    if (fml_bootslot_load(&s) != 0) {
        return -1;                      /* 没记录：跳板按版本兜底，boot 不需要写 */
    }
    if (s.btry == 0U) {
        return 0;                       /* 已经干净，避免每次启动都写 EEPROM */
    }
    s.btry = 0U;
    s.seq  = (uint16_t)(s.seq + 1U);
    if (s.seq == 0U) {
        s.seq = 1U;
    }
    return fml_bootslot_commit(&s);
}

int fml_bootslot_clear(void)
{
    uint8_t zero[FML_BOOTSLOT_SIZE];

    memset(zero, 0, sizeof(zero));
    if (bsl_eeprom_write(FML_BOOTSLOT_COPY0, zero, FML_BOOTSLOT_SIZE) != 0) {
        return -1;
    }
    if (bsl_eeprom_write(FML_BOOTSLOT_COPY1, zero, FML_BOOTSLOT_SIZE) != 0) {
        return -2;
    }
    return 0;
}
