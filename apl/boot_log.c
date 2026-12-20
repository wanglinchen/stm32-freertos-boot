/**
 * @file    boot_log.c
 * @brief   启动日志与升级进度输出。
 */
#include "boot_log.h"

#include "bsl_uart.h"
#include "fml_panic.h"

void boot_log_err(const char *what, int rc)
{
    bsl_uart_puts(what);
    bsl_uart_putc('=');
    bsl_uart_puthex((uint32_t)rc);
    bsl_uart_puts("\r\n");
}

void boot_log_slot_image(uint8_t slot, const fml_image_info_t *info)
{
    bsl_uart_puts("[boot] slot ");
    bsl_uart_puts(fml_slot_get(slot)->name);
    bsl_uart_puts(": v");
    bsl_uart_putu(info->img_ver);
    bsl_uart_puts(" build=");
    bsl_uart_puthex(info->build_id);
    bsl_uart_puts(" size=");
    bsl_uart_putu(info->size);
    bsl_uart_puts(" crc=");
    bsl_uart_puthex(info->crc32);
    bsl_uart_puts("\r\n");
}

void boot_log_panic(void)
{
    fml_panic_rec_t rec;

    if (fml_panic_load(&rec) != 0) {
        return;
    }

    bsl_uart_puts("[boot] last panic: ");
    bsl_uart_puts(fml_panic_kind_str(rec.kind));
    bsl_uart_puts(" count=");
    bsl_uart_putu(rec.count);
    bsl_uart_puts(" slot=");
    if (rec.slot < FML_SLOT_COUNT) {
        bsl_uart_puts(fml_slot_get(rec.slot)->name);
    } else {
        bsl_uart_puts("?");
    }
    bsl_uart_puts("\r\n[boot]   pc=");
    bsl_uart_puthex(rec.pc);
    bsl_uart_puts(" lr=");
    bsl_uart_puthex(rec.lr);
    bsl_uart_puts(" cfsr=");
    bsl_uart_puthex(rec.cfsr);
    bsl_uart_puts(" hfsr=");
    bsl_uart_puthex(rec.hfsr);
    bsl_uart_puts("\r\n");

    (void)fml_panic_clear();
}

void boot_log_ota_progress(uint32_t done, uint32_t total)
{
    static uint32_t last_printed;

    /* 逐块打印会把 115200 的带宽吃掉，反而拖慢传输，所以 4 KB 一行 */
    if ((done == total) || ((done - last_printed) >= 4096U)) {
        last_printed = done;
        bsl_uart_puts("[ota] ");
        bsl_uart_putu(done);
        bsl_uart_puts("/");
        bsl_uart_putu(total);
        bsl_uart_puts("\r\n");
    }
}

void boot_log_sd_progress(uint32_t done, uint32_t total)
{
    static uint32_t last_printed;

    /* 卡比串口快一个量级，打太密同样会拖慢整体，所以 16 KB 一行 */
    if ((done == total) || ((done - last_printed) >= 16384U)) {
        last_printed = done;
        bsl_uart_puts("[sd] ");
        bsl_uart_putu(done);
        bsl_uart_puts("/");
        bsl_uart_putu(total);
        bsl_uart_puts("\r\n");
    }
}
