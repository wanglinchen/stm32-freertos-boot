/**
 * @file    boot_recovery.c
 * @brief   恢复模式驻留环：命令行 + 蜂鸣告警 + 看门狗收尾。
 *
 * 蜂鸣器约定（REQ-SAFE-001 R-SAFE-8，v1.10 定稿）：任何情况下都不得长鸣。
 *   fault=1：每秒 1 声，一直响，由 IWDG 到点（BSL_WDT_FAULT_MS = 6 s）复位收尾；
 *            宽限 BSL_WDT_GRACE_MS 内若有串口输入，说明现场有人在操作，
 *            立刻静音且**不**启动 IWDG（否则恢复 shell 6 s 后就被打断）；
 *   fault=0：主动按 R 进来自检/操作，只"嘀"一声确认，之后静音；
 *   fault=2：故障路径自测，立刻武装且输入不可取消，用来验证"响到看门狗复位"。
 */
#include "boot_recovery.h"

#include "boot_ind.h"
#include "boot_update.h"
#include "boot_version.h"

#include "boot_cli.h"
#include "bsl_buzzer.h"
#include "bsl_time.h"
#include "bsl_uart.h"
#include "bsl_wdt.h"
#include "fml_image.h"

/** 命令行动作 -> 对应通道；返回 1 表示"通道处理完已回到 shell"。 */
static int dispatch_cli(int act)
{
    switch (act) {
    case BOOT_CLI_ACT_UPGRADE:
        boot_update_slot_uart_auto();      /* 不返回 */
        return 0;
    case BOOT_CLI_ACT_BOOTUP:
        boot_update_boot_uart();
        return 1;
    case BOOT_CLI_ACT_SD_A:
        boot_update_slot_sd(FML_SLOT_A);   /* 不返回 */
        return 0;
    case BOOT_CLI_ACT_SD_B:
        boot_update_slot_sd(FML_SLOT_B);
        return 0;
    case BOOT_CLI_ACT_SD_BOOT:
        boot_update_boot_sd();
        return 0;
    case BOOT_CLI_ACT_USB_A:
        boot_update_slot_usb(FML_SLOT_A);
        return 0;
    case BOOT_CLI_ACT_USB_B:
        boot_update_slot_usb(FML_SLOT_B);
        return 0;
    case BOOT_CLI_ACT_USB_BOOT:
        boot_update_boot_usb();
        return 1;
    case BOOT_CLI_ACT_FAULT_TEST:
        boot_recovery_enter(2);            /* 不返回：滴滴滴到 IWDG 复位 */
        return 0;
    default:
        return 0;
    }
}

void boot_recovery_enter(int fault)
{
    boot_ind_red();
    /* 这里不写"两槽都坏"：'R' 主动进来时两槽可能是好的，逐槽结论前面已经打过 */
    bsl_uart_puts("[boot] recovery mode\r\n");
    boot_cli_begin(BOOT_VERSION_STR);

    if (fault == 0) {
        bsl_buzzer_set(1);
        bsl_time_delay_ms(100U);
        bsl_buzzer_set(0);
    }

    const uint32_t alarm_start = bsl_time_ms();
    int beeping  = (fault != 0);
    int wdt_armed = 0;
    const int hard = (fault >= 2);         /* faulttest：不等宽限，立刻武装 */

    if (hard != 0) {
        bsl_uart_puts("[boot] fault test: beeping until watchdog reset (6 s)\r\n");
        bsl_wdt_start_fault();
        wdt_armed = 1;
    }

    for (;;) {
        if (beeping != 0) {
            bsl_buzzer_alert_poll();       /* 每秒 1 声，100 ms */
            if ((wdt_armed == 0) &&
                ((uint32_t)(bsl_time_ms() - alarm_start) >= BSL_WDT_GRACE_MS)) {
                bsl_uart_puts("[boot] fault: beeping until watchdog reset\r\n");
                bsl_wdt_start_fault();     /* 之后不再喂狗，到点复位 */
                wdt_armed = 1;
            }
        }

        const int c = bsl_uart_getc(50U);
        if (c < 0) {
            continue;
        }
        if ((beeping != 0) && (hard == 0)) {   /* 有输入就闭嘴；硬故障测试不可取消 */
            bsl_buzzer_set(0);
            beeping = 0;
        }
        /* 'Y' 是给 scripts/ota-send.ps1 用的快捷触发，不进命令行缓冲 */
        if ((c == (int)'Y') || (c == (int)'y')) {
            boot_update_slot_uart_auto();
        }
        if (dispatch_cli(boot_cli_feed(c)) != 0) {
            boot_cli_begin(BOOT_VERSION_STR);   /* 通道返回后重开 shell 提示 */
        }
    }
}
