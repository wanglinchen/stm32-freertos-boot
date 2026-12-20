/**
 * @file    fml_panic.c
 */
#include "fml_panic.h"

#include <stddef.h>
#include "bsl_eeprom.h"
#include "fml_meta.h"      /* 复用 fml_meta_crc16，避免两套 CRC 实现漂移 */

_Static_assert(sizeof(fml_panic_rec_t) == FML_PANIC_REC_SIZE, "panic record size mismatch");
/* 字段偏移与 runtime 的 bsl_panic.h 必须逐字节一致，否则 boot 读到的是垃圾 */
_Static_assert(offsetof(fml_panic_rec_t, kind)  == 4U,  "kind offset");
_Static_assert(offsetof(fml_panic_rec_t, count) == 6U,  "count offset");
_Static_assert(offsetof(fml_panic_rec_t, pc)    == 8U,  "pc offset");
_Static_assert(offsetof(fml_panic_rec_t, cfsr)  == 16U, "cfsr offset");
_Static_assert(offsetof(fml_panic_rec_t, crc16) == 28U, "crc16 offset");
_Static_assert(FML_PANIC_ADDR + FML_PANIC_REC_SIZE <= 256U, "must fit in AT24C02");

const char *fml_panic_kind_str(uint8_t kind)
{
    switch (kind) {
    case FML_PANIC_KIND_HARDFAULT:  return "HardFault";
    case FML_PANIC_KIND_MEMMANAGE:  return "MemManage";
    case FML_PANIC_KIND_BUSFAULT:   return "BusFault";
    case FML_PANIC_KIND_USAGEFAULT: return "UsageFault";
    case FML_PANIC_KIND_ASSERT:     return "Assert";
    case FML_PANIC_KIND_PANIC:      return "Panic";
    case FML_PANIC_KIND_IRQ:        return "UnhandledIRQ";
    case FML_PANIC_KIND_STACK:      return "StackOverflow";
    case FML_PANIC_KIND_HEAP:       return "HeapExhausted";
    default:                        return "Unknown";
    }
}

static int rec_ok(const fml_panic_rec_t *r)
{
    if (r->magic != FML_PANIC_MAGIC) {
        return 0;
    }
    return (fml_meta_crc16((const uint8_t *)r, FML_PANIC_CRC_SPAN) == r->crc16) ? 1 : 0;
}

int fml_panic_load(fml_panic_rec_t *out)
{
    if (out == 0) {
        return -1;
    }
    if (bsl_eeprom_read(FML_PANIC_ADDR, (uint8_t *)out, FML_PANIC_REC_SIZE) != 0) {
        return -1;
    }
    return (rec_ok(out) != 0) ? 0 : -1;
}

int fml_panic_clear(void)
{
    uint8_t zero[FML_PANIC_REC_SIZE];

    for (uint32_t i = 0U; i < FML_PANIC_REC_SIZE; i++) {
        zero[i] = 0U;
    }
    return (bsl_eeprom_write(FML_PANIC_ADDR, zero, FML_PANIC_REC_SIZE) == 0) ? 0 : -1;
}
