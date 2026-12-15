/**
 * @file    boot_main.c
 * @brief   Bootloader 主流程（应用层状态机）。
 *
 * 指示灯约定：
 *   - 蓝灯常亮          bootloader 正常运行，无升级包
 *   - 蓝灯 1 Hz 闪烁    正在把 runtime 镜像写入 app 区
 *   - 绿灯常亮          加载完成 / 即将跳转 runtime
 *   - 蓝灯 5 Hz 快闪    出错（无可用镜像或搬运失败），停在 boot 不跳转
 */
#include "bsl_board.h"
#include "bsl_led.h"
#include "bsl_time.h"
#include "bsl_uart.h"
#include "fml_image.h"
#include "fml_loader.h"
#include "fml_jump.h"

#define FML_BLINK_HALF_MS   500U   /* 半周期 500 ms -> 1 Hz */
#define FML_ERROR_HALF_MS   100U   /* 半周期 100 ms -> 5 Hz */
#define FML_GREEN_SHOW_MS   300U   /* 跳转前让绿灯亮一下，肉眼可见 */

#define BOOT_VERSION_STR    "1.0"

static uint32_t s_last_toggle;

/* 加载过程中的 1 Hz 心跳：由 loader 的进度回调驱动，天然跟擦写进度同步 */
static void blink_loading(uint32_t done, uint32_t total)
{
    (void)done;
    (void)total;
    const uint32_t now = bsl_time_ms();
    if ((uint32_t)(now - s_last_toggle) >= FML_BLINK_HALF_MS) {
        s_last_toggle = now;
        bsl_led_toggle(BSL_LED_BLUE);
    }
}

static void log_err(const char *what, int rc)
{
    bsl_uart_puts(what);
    bsl_uart_putc('=');
    bsl_uart_puthex((uint32_t)rc);
    bsl_uart_puts("\r\n");
}

/* 错误状态：蓝灯快闪，永不跳转，方便接串口看原因 */
static void error_hold(void) __attribute__((noreturn));
static void error_hold(void)
{
    uint32_t last = bsl_time_ms();
    while (1) {
        const uint32_t now = bsl_time_ms();
        if ((uint32_t)(now - last) >= FML_ERROR_HALF_MS) {
            last = now;
            bsl_led_toggle(BSL_LED_BLUE);
        }
    }
}

int main(void)
{
    bsl_board_init();
    bsl_led_all_off();

    /* 1) bootloader 起来了：蓝灯常亮 */
    bsl_led_set(BSL_LED_BLUE, 1);
    bsl_uart_puts("\r\n===== stm32f429 bootloader v");
    bsl_uart_puts(BOOT_VERSION_STR);
    bsl_uart_puts(" =====\r\n");
    bsl_uart_puts("[boot] run\r\n");

    /* 2) 暂存区有升级包就搬进 app 区，过程中蓝灯 1 Hz 闪 */
    if (fml_image_check(FML_STAGING_BASE, FML_STAGING_SIZE, 0) == 0) {
        bsl_uart_puts("[boot] staged image found, loading into app...\r\n");
        s_last_toggle = bsl_time_ms();

        const int rc = fml_loader_apply(blink_loading);
        if (rc != 0) {
            log_err("[boot] load failed", rc);
            error_hold();
        }
        bsl_uart_puts("[boot] load done, crc ok\r\n");
    } else {
        bsl_uart_puts("[boot] no staged image\r\n");
    }

    /* 3) app 区必须可用，否则停住 */
    if (fml_image_check(FML_APP_BASE, FML_APP_SIZE, 0) != 0) {
        bsl_uart_puts("[boot] app image invalid, halt\r\n");
        error_hold();
    }

    /* 4) 加载完成：蓝灯灭、绿灯亮 */
    bsl_led_set(BSL_LED_BLUE, 0);
    bsl_led_set(BSL_LED_GREEN, 1);
    bsl_uart_puts("[boot] app image valid, jumping\r\n");
    bsl_time_delay_ms(FML_GREEN_SHOW_MS);

    fml_jump_to_image(FML_APP_BASE);
}
