/**
 * @file    boot_main.c
 * @brief   Bootloader 主流程（应用层状态机）。
 *
 * 指示灯约定（REQ-LED-001 v1.2）：
 *   - 蓝灯 1 Hz 闪烁     bootloader 正常运行（启动后进入运行态，展示窗口 FML_BOOT_BLINK_MS）
 *   - 蓝灯常亮 3 s       发现有效升级包后的加载前提示（FML_PRELOAD_HOLD_MS）
 *   - 蓝灯常亮           擦写搬运全程（延续加载前提示的常亮，不做闪烁）
 *   - 绿灯常亮 300 ms    加载完成 / 即将跳转 runtime
 *   - 蓝灯 5 Hz 快闪     出错（无可用镜像或搬运失败），停在 boot 不跳转
 */
#include "bsl_board.h"
#include "bsl_led.h"
#include "bsl_time.h"
#include "bsl_uart.h"
#include "fml_image.h"
#include "fml_loader.h"
#include "fml_jump.h"

#define FML_BOOT_BLINK_MS   1000U  /* boot 运行态：1 Hz 闪烁的最小展示窗口，设 0 则最快速跳转 */
#define FML_BLINK_HALF_MS   500U   /* 半周期 500 ms -> 1 Hz */
#define FML_PRELOAD_HOLD_MS 3000U  /* 加载前蓝灯常亮 3 s，之后再开始擦写搬运 */
#define FML_ERROR_HALF_MS   100U   /* 半周期 100 ms -> 5 Hz */
#define FML_GREEN_SHOW_MS   300U   /* 跳转前让绿灯亮一下，肉眼可见 */

#define BOOT_VERSION_STR    "1.0"

static uint32_t s_last_toggle;

/* 蓝灯 1 Hz 翻转一次；由下面的窗口函数反复调用来维持节奏 */
static void blink_poll(void)
{
    const uint32_t now = bsl_time_ms();
    if ((uint32_t)(now - s_last_toggle) >= FML_BLINK_HALF_MS) {
        s_last_toggle = now;
        bsl_led_toggle(BSL_LED_BLUE);
    }
}

/* 在 ms 毫秒内保持蓝灯 1 Hz 闪烁 */
static void blink_window(uint32_t ms)
{
    const uint32_t start = bsl_time_ms();
    s_last_toggle = start;
    while ((uint32_t)(bsl_time_ms() - start) < ms) {
        blink_poll();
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

    /* 1) bootloader 起来了：蓝灯 1 Hz 闪烁 */
    bsl_led_set(BSL_LED_BLUE, 1);
    bsl_uart_puts("\r\n===== stm32f429 bootloader v");
    bsl_uart_puts(BOOT_VERSION_STR);
    bsl_uart_puts(" =====\r\n");
    bsl_uart_puts("[boot] run\r\n");
    blink_window(FML_BOOT_BLINK_MS);

    /* 2) 暂存区有升级包：蓝灯先常亮 3 s 作为加载前提示，再搬进 app 区 */
    if (fml_image_check(FML_STAGING_BASE, FML_STAGING_SIZE, 0) == 0) {
        bsl_led_set(BSL_LED_BLUE, 1);
        bsl_uart_puts("[boot] staged image found, hold before loading...\r\n");
        bsl_time_delay_ms(FML_PRELOAD_HOLD_MS);

        bsl_uart_puts("[boot] loading into app...\r\n");
        const int rc = fml_loader_apply(0);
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
