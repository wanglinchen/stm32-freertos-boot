/**
 * @file    fml_bootota.c
 *
 * 这一版没有 RAM 常驻代码：擦的永远是"另一份副本"，当前执行的这份不动，
 * 所以收包、擦写、校验、跳转全部可以留在 Flash 里正常执行。
 * v1.11 的 `fml_bootota_copy_ram`（.ramfunc 拷贝器）随旧结构一起删掉了。
 *
 * 唯一需要小心的边界：擦 S1-S3 时 CPU 在 S0（跳板）或 S4（副本 B）里执行，
 * 两者都与被擦区间不重叠；反之写 S4 时 CPU 在 S0 或 S1-S3，也不重叠。
 */
#include "fml_bootota.h"

#include "bsl_flash.h"
#include "bsl_uart.h"
#include "fml_bootslot.h"

int fml_bootota_active_slot(void)
{
    fml_bootslot_t s;

    if (fml_bootslot_load(&s) == 0) {
        return (int)s.slot;
    }
    return (int)FML_BOOT_A;
}

int fml_bootota_target_slot(void)
{
    return 1 - fml_bootota_active_slot();
}

int fml_bootota_copy_check(uint8_t slot, fml_image_info_t *info)
{
    const fml_boot_copy_t *c = fml_boot_copy_get(slot);

    if (c == 0) {
        return -1;
    }
    /* 副本在原地执行：Reset 必须落在自己这段区间内，不需要额外的向量范围参数 */
    return fml_image_check(c->base, c->size, info);
}

int fml_bootota_receive(fml_ota_progress_t progress)
{
    const int slot = fml_bootota_target_slot();
    const fml_boot_copy_t *c = fml_boot_copy_get((uint8_t)slot);
    fml_image_info_t info;
    fml_ota_target_t tgt;

    if (c == 0) {
        return -2;
    }

    if (bsl_flash_wrp_boot_region() != 0) {
        bsl_uart_puts("[boot] boot-upgrade: boot region S0-S4 is write-protected\r\n");
        bsl_uart_puts("[boot] boot-upgrade: run scripts/protect.ps1 -Action disable first\r\n");
        return -2;
    }

    bsl_uart_puts("[boot] boot-upgrade: target copy ");
    bsl_uart_puts(c->name);
    bsl_uart_puts(" @");
    bsl_uart_puthex(c->base);
    bsl_uart_puts(" (active is ");
    bsl_uart_puts(fml_boot_copy_get((uint8_t)fml_bootota_active_slot())->name);
    bsl_uart_puts(")\r\n");

    tgt.base         = c->base;
    tgt.size         = c->size;
    tgt.first_sector = c->first_sector;
    tgt.last_sector  = c->last_sector;
    tgt.vec_lo       = c->base + FML_IMG_HDR_SIZE;
    tgt.vec_hi       = c->base + c->size;
    /* 反向区间：Reset 落在这里说明包是给活动副本链接的，收下来只会毁掉另一份 */
    const fml_boot_copy_t *act = fml_boot_copy_get((uint8_t)fml_bootota_active_slot());
    tgt.reject_lo    = (act != 0) ? (act->base + FML_IMG_HDR_SIZE) : 0U;
    tgt.reject_hi    = (act != 0) ? (act->base + act->size) : 0U;
    tgt.check_floor  = 0U;              /* boot 包不吃 app 的 floor：两套版本号 */
    tgt.name         = c->name;

    const int rc = fml_ota_receive(&tgt, progress);
    if (rc == -7) {
        /* 与 SD 路径同一个语义：boot 包链接在当前运行的副本上，不能原地写 */
        bsl_uart_puts("[boot] boot-upgrade: failed=FML_SD_ERR_ACTIVE (-11), both copies untouched\r\n");
        return -11;
    }
    if (rc != 0) {
        return rc;
    }

    if (fml_bootota_copy_check((uint8_t)slot, &info) != 0) {
        return -5;
    }

    /* 切记录 = 生效点。此后任何时刻复位，跳板都会跳这份新副本；
     * 它起不来时 btry 累积到 3 次，跳板自动回退到另一份。 */
    const int src = fml_bootslot_switch((uint8_t)slot);
    if (src != 0) {
        bsl_uart_puts("[boot] boot-upgrade: WARN record write failed, new copy will only be used after manual switch\r\n");
        return -6;
    }

    bsl_uart_puts("[boot] boot-upgrade: copy ");
    bsl_uart_puts(c->name);
    bsl_uart_puts(" v");
    bsl_uart_putu(info.img_ver);
    bsl_uart_puts(" ready, reboot to apply\r\n");
    return 0;
}
