/**
 * @file    boot_recovery.c
 * @brief   恢复模式驻留环：命令行 + 故障灯语 + 看门狗收尾。
 *
 * 故障指示（REQ-LED-001 v1.5，2026-12-20 定稿）：
 *   fault=1：**红灯 1 Hz 闪**，蜂鸣器与灯同频"滴"（每 1 s 只响前 100 ms，占空比 10%），
 *            一直响到 IWDG 到点（BSL_WDT_FAULT_MS = 6 s）复位收尾；
 *            宽限 BSL_WDT_GRACE_MS 内若有串口输入，说明现场有人在操作，
 *            立刻静音（灯转常亮驻留）且**不**启动 IWDG（否则恢复 shell 6 s 后就被打断）；
 *   fault=0：主动按 R 进来自检/操作，红灯常亮、只"嘀"一声确认，之后静音；
 *   fault=2：故障路径自测，立刻武装且输入不可取消，用来验证"红闪+滴滴到看门狗复位"。
 *
 * 重试上限（fml_recov.h）：fault=1 每次进这里都会把 EEPROM 里的恢复计数 +1，
 *   超过 FML_RECOV_MAX 次就不再武装 IWDG、蜂鸣静音（红灯继续 1 Hz 闪），
 *   停在 shell 等人处理；fault=2 不受限（它会立刻武装，本身就是测试手段）。
 *   计数在"跳转 runtime 前"清零，所以只有连续进不来才会累积。
 *
 * boot 副本健康窗口（REQ-BOOT-015，v1.13）：跳板每次跳转前把 boot 槽记录的 btry
 *   加一，"能跑到决策点"才算这一份副本跑完了。决策点有两处——跳转 runtime 前、
 *   进恢复模式时（本函数），两处都清 btry。所以 boot 副本如果初始化到一半崩、
 *   或在选槽/写元数据时挂，计数会留着，连跳 3 次跳板就换另一份副本；
 *   与 runtime 的 10 s 健康窗口是同一套思路，只是判据换成"走到决策点"。
 *
 * 蜂鸣器约定（REQ-SAFE-001 R-SAFE-8）：任何情况下都不得长鸣。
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
#include "fml_bootslot.h"
#include "fml_image.h"
#include "fml_recov.h"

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
    /* 走到这里说明这份 boot 副本已经跑完初始化、做完选槽判断（或人按了 R）：
     * 清掉跳板记的 btry，别让"救砖模式"被当成副本反复崩。
     * 只写 EEPROM，失败不影响驻留。 */
    (void)fml_bootslot_clear_btry();

    if (fault != 0) {
        boot_ind_fault();          /* 红 1 Hz + 同频蜂鸣 */
    } else {
        boot_ind_red();            /* 主动进来：红常亮，不告警 */
    }
    /* 这里不写"两槽都坏"：'R' 主动进来时两槽可能是好的，逐槽结论前面已经打过 */
    bsl_uart_puts("[boot] recovery mode\r\n");
    boot_cli_begin(BOOT_VERSION_STR);

    if (fault == 0) {
        bsl_buzzer_set(1);
        bsl_time_delay_ms(100U);
        bsl_buzzer_set(0);
    }

    const uint32_t alarm_start = bsl_time_ms();
    int alarming = (fault != 0);
    int wdt_armed = 0;
    const int hard = (fault >= 2);         /* faulttest：不等宽限，立刻武装 */
    int auto_retry = 1;                    /* 0 = 连续失败次数已超上限，只等人 */

    if (fault != 0) {
        /* 跨复位的重试计数：两槽都坏时每次复位都会再进这里。
         * 超过 FML_RECOV_MAX 次就不再武装 IWDG——否则没人处理的设备会整夜
         * "闪灯 + 滴滴 + 6 s 复位"空转，既吵又看不出它其实在等人工。 */
        uint8_t rcnt = 0U;
        (void)fml_recov_bump(&rcnt);
        if ((hard == 0) && (rcnt > FML_RECOV_MAX)) {
            auto_retry = 0;
            boot_ind_fault_mute();
            bsl_uart_puts("[boot] give up auto-retry (");
            bsl_uart_putu(rcnt);
            bsl_uart_puts("/");
            bsl_uart_putu(FML_RECOV_MAX);
            bsl_uart_puts("), red led keeps blinking, waiting for manual recovery\r\n");
        } else {
            bsl_uart_puts("[boot] recovery attempt ");
            bsl_uart_putu(rcnt);
            bsl_uart_puts("/");
            bsl_uart_putu(FML_RECOV_MAX);
            bsl_uart_puts("\r\n");
        }
    }

    if (hard != 0) {
        bsl_uart_puts("[boot] fault test: red 1 Hz + beep, until watchdog reset (6 s)\r\n");
        bsl_wdt_start_fault();
        wdt_armed = 1;
    }

    for (;;) {
        if (alarming != 0) {
            boot_ind_fault_poll();         /* 红灯 1 Hz、蜂鸣同频同相（每周期 100 ms） */
            if ((wdt_armed == 0) && (auto_retry != 0) &&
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
        if ((alarming != 0) && (hard == 0)) {   /* 有输入就闭嘴；硬故障测试不可取消 */
            boot_ind_fault_stop();
            alarming = 0;
        }
        /* 'Y' 是给 scripts/transfer.py ota 用的快捷触发，不进命令行缓冲 */
        if ((c == (int)'Y') || (c == (int)'y')) {
            boot_update_slot_uart_auto();
        }
        if (dispatch_cli(boot_cli_feed(c)) != 0) {
            boot_cli_begin(BOOT_VERSION_STR);   /* 通道返回后重开 shell 提示 */
        }
    }
}
