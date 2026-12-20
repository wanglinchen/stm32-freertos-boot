/**
 * @file    fml_recov.c
 */
#include "fml_recov.h"

#include <stddef.h>
#include <string.h>

#include "bsl_eeprom.h"
#include "fml_meta.h"      /* 复用 fml_meta_crc16，避免两套 CRC 实现漂移 */

_Static_assert(sizeof(fml_recov_t) == FML_RECOV_REC_SIZE, "recov record size mismatch");
_Static_assert(offsetof(fml_recov_t, cnt)   == 4U,  "cnt offset");
_Static_assert(offsetof(fml_recov_t, crc16) == 12U, "crc16 offset");
_Static_assert(FML_RECOV_ADDR + FML_RECOV_REC_SIZE <= 0xC0U, "must not overlap floor record");

static int rec_ok(const fml_recov_t *r)
{
    if (r->magic != FML_RECOV_MAGIC) {
        return 0;
    }
    return (fml_meta_crc16((const uint8_t *)r, FML_RECOV_CRC_SPAN) == r->crc16) ? 1 : 0;
}

int fml_recov_load(uint8_t *out_cnt)
{
    fml_recov_t rec;

    if (out_cnt == 0) {
        return -1;
    }
    *out_cnt = 0U;

    if (bsl_eeprom_read(FML_RECOV_ADDR, (uint8_t *)&rec, FML_RECOV_REC_SIZE) != 0) {
        return -1;
    }
    if (rec_ok(&rec) == 0) {
        return -1;
    }
    *out_cnt = rec.cnt;
    return 0;
}

int fml_recov_bump(uint8_t *out_cnt)
{
    fml_recov_t rec;

    uint8_t cur = 0U;
    (void)fml_recov_load(&cur);
    cur = (cur < 0xFFU) ? (uint8_t)(cur + 1U) : 0xFFU;
    if (out_cnt != 0) {
        *out_cnt = cur;
    }

    memset(&rec, 0, sizeof(rec));
    rec.magic = FML_RECOV_MAGIC;
    rec.cnt   = cur;
    rec.crc16 = fml_meta_crc16((const uint8_t *)&rec, FML_RECOV_CRC_SPAN);

    if (bsl_eeprom_write(FML_RECOV_ADDR, (const uint8_t *)&rec, FML_RECOV_REC_SIZE) != 0) {
        return -1;
    }

    /* 回读确认：EEPROM 写失败在 I2C 上是静默的（ACK 了但内容没落地），
     * 不核对就会拿"以为写进去了"的计数去做"要不要放弃"的决策。 */
    fml_recov_t back;
    if (bsl_eeprom_read(FML_RECOV_ADDR, (uint8_t *)&back, FML_RECOV_REC_SIZE) != 0) {
        return -2;
    }
    return (memcmp(&rec, &back, FML_RECOV_REC_SIZE) == 0) ? 0 : -3;
}

int fml_recov_clear(void)
{
    uint8_t zero[FML_RECOV_REC_SIZE];

    memset(zero, 0, sizeof(zero));
    return (bsl_eeprom_write(FML_RECOV_ADDR, zero, FML_RECOV_REC_SIZE) == 0) ? 0 : -1;
}
