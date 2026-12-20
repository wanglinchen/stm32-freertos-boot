/**
 * @file    fml_floor.c
 */
#include "fml_floor.h"
#include "bsl_eeprom.h"
#include "fml_meta.h"

typedef struct {
    uint32_t magic;
    uint16_t ver_min;
    uint16_t rsvd;
    uint16_t crc16;
    uint16_t rsvd2;
} floor_rec_t;

_Static_assert(sizeof(floor_rec_t) == FML_FLOOR_REC_SIZE, "floor 记录必须是 12 字节");

int fml_floor_load(uint16_t *ver_min)
{
    floor_rec_t rec;

    if (ver_min == 0) {
        return -2;
    }
    *ver_min = 0U;

    if (bsl_eeprom_read(FML_FLOOR_ADDR, (uint8_t *)&rec, sizeof(rec)) != 0) {
        return -2;
    }
    if (rec.magic != FML_FLOOR_MAGIC) {
        return -1;
    }
    if (fml_meta_crc16((const uint8_t *)&rec, FML_FLOOR_CRC_SPAN) != rec.crc16) {
        return -1;
    }

    *ver_min = rec.ver_min;
    return 0;
}

int fml_floor_set(uint16_t ver_min)
{
    floor_rec_t rec;
    floor_rec_t back;

    rec.magic   = FML_FLOOR_MAGIC;
    rec.ver_min = ver_min;
    rec.rsvd    = 0U;
    rec.rsvd2   = 0U;
    rec.crc16   = fml_meta_crc16((const uint8_t *)&rec, FML_FLOOR_CRC_SPAN);

    if (bsl_eeprom_write(FML_FLOOR_ADDR, (const uint8_t *)&rec, sizeof(rec)) != 0) {
        return -2;
    }
    if (bsl_eeprom_read(FML_FLOOR_ADDR, (uint8_t *)&back, sizeof(back)) != 0) {
        return -2;
    }
    /* 回读校验：EEPROM 写成功的应答不代表内容对（页写越界/电压不足会静默出错），
     * 而这条记录一旦写错就会让所有镜像都被拒，必须当场确认。 */
    for (uint32_t i = 0U; i < sizeof(back); i++) {
        if (((const uint8_t *)&back)[i] != ((const uint8_t *)&rec)[i]) {
            return -4;
        }
    }
    return 0;
}

int fml_floor_clear(void)
{
    uint8_t zero[FML_FLOOR_REC_SIZE];

    for (uint32_t i = 0U; i < sizeof(zero); i++) {
        zero[i] = 0U;
    }
    if (bsl_eeprom_write(FML_FLOOR_ADDR, zero, (uint16_t)sizeof(zero)) != 0) {
        return -2;
    }
    return 0;
}
