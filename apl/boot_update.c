/**
 * @file    boot_update.c
 * @brief   四条升级通道的驻留段实现。
 *
 * 共同骨架：亮"传输中"灯语 -> 收包 -> 成功则切元数据 + 复位；
 * 失败先看原槽还能不能跑，能跑就跳回去，两槽都救不了才进恢复模式。
 * 通道之间唯一的差别是"字节从哪来"和"要不要先起 USB/关 PLL48"。
 */
#include "boot_update.h"

#include "boot_ind.h"
#include "boot_log.h"
#include "boot_recovery.h"
#include "boot_version.h"

#include "bsl_board.h"
#include "bsl_reset.h"
#include "bsl_sd.h"
#include "bsl_time.h"
#include "bsl_uart.h"
#include "bsl_usb.h"
#include "fml_bootota.h"
#include "fml_image.h"
#include "fml_jump.h"
#include "fml_meta.h"
#include "fml_ota.h"
#include "fml_sdupdate.h"

#define UPD_GREEN_SHOW_MS   300U   /* 跳转/复位前让绿灯亮一下 */
#define UPD_USB_ENUM_MS     8000U  /* 等主机配置完成的上限 */

/** 指定槽的镜像当前是否可启动（magic/尺寸/MSP/Reset/CRC/验签全过）。 */
static int slot_image_ok(uint8_t slot)
{
    const fml_slot_t *s = fml_slot_get(slot);
    return (fml_image_check(s->base, s->size, 0) == 0) ? 1 : 0;
}

/** 跳到能跑的那一槽；调用方保证 slot_image_ok(slot) 已成立。 */
static void jump_to_slot(uint8_t slot)
{
    bsl_uart_puts("[boot] fallback to slot ");
    bsl_uart_puts(fml_slot_get(slot)->name);
    bsl_uart_puts("\r\n");
    boot_ind_green(UPD_GREEN_SHOW_MS);
    bsl_board_release_all();
    fml_jump_to_image(fml_slot_get(slot)->base);
}

uint8_t boot_update_target_slot(void)
{
    fml_meta_t m;
    const uint8_t cur = (fml_meta_load(&m) == 0) ? m.slot : FML_SLOT_A;

    return (slot_image_ok(cur) != 0) ? (uint8_t)(1U - cur) : cur;
}

/* ------------------------------------------------------------------ boot 包
 * 收整包到**非活动副本**，写完切记录就生效，复位后由跳板跳过去。
 * 不碰正在执行的这份，所以不存在"擦掉脚下代码"的问题（v1.12）。
 */
static void boot_package_hold(void)
{
    boot_ind_transfer();
    bsl_uart_puts("[boot] boot-upgrade: receiving boot package into inactive copy\r\n");
    bsl_uart_puts("[boot] boot-upgrade: run scripts/ota-send.ps1 -Port COM5 -Target boot\r\n");

    const int rc = fml_bootota_receive(boot_log_ota_progress);
    if (rc == 0) {
        bsl_uart_puts("[boot] boot-upgrade: new copy committed, rebooting to apply\r\n");
        boot_ind_green(UPD_GREEN_SHOW_MS);
        bsl_reset_system();
    }

    boot_log_err("[boot] boot-upgrade failed", rc);
    bsl_uart_puts("[boot] boot-upgrade: active copy untouched, still on v" BOOT_VERSION_STR "\r\n");
    boot_ind_red();
}

/* ------------------------------------------------------------------ app 包 */
static void app_package_hold(uint8_t slot) __attribute__((noreturn));

static void app_package_hold(uint8_t slot)
{
    fml_meta_t m;
    const uint8_t cur = (fml_meta_load(&m) == 0) ? m.slot : FML_SLOT_A;

    boot_ind_transfer();              /* 传输期间蓝灯常亮 */
    bsl_uart_puts("[boot] upgrade mode, target slot ");
    bsl_uart_puts(fml_slot_get(slot)->name);
    bsl_uart_puts("\r\n");
    bsl_uart_puts((fml_ota_link() == FML_OTA_LINK_USB)
                      ? "[boot] send the package to the usb COM port\r\n"
                      : "[boot] run scripts/ota-send.ps1 -Port COMx to start\r\n");

    const int rc = fml_ota_receive_slot(slot, boot_log_ota_progress);

    if (rc == 0) {
        const int mrc = fml_meta_switch_slot(slot);
        if (mrc != 0) {
            boot_log_err("[boot] warn: switch slot failed", mrc);
        }
        bsl_uart_puts("[boot] upgrade ok, rebooting\r\n");
        boot_ind_green(UPD_GREEN_SHOW_MS);
        bsl_reset_system();           /* 复位后 boot 按新元数据跳到目标槽 */
    }

    boot_log_err("[boot] upgrade failed", rc);
    fml_ota_set_link(FML_OTA_LINK_UART);   /* 链路收回归还，别让后续串口升级发不出字 */
    bsl_usb_stop();
    if (slot_image_ok(cur) != 0) {
        jump_to_slot(cur);
    }
    boot_recovery_enter(1);
}

/* ------------------------------------------------------------------ USB 通道
 * USB 只提供字节通道；起设备会改 PLL 源（HSE 25 MHz -> 48 MHz 给 OTG_HS 片内全速 PHY），
 * 而 SD 通道的 PLL48 是 HSI 推的——同一组 PLL 寄存器，两者不能同时开。
 */
static int usb_begin(void)
{
    bsl_uart_puts("[usb] starting cdc device (48 mhz from hse) ...\r\n");

    const int rc = bsl_usb_start(UPD_USB_ENUM_MS);
    if (rc == 0) {
        bsl_uart_puts("[usb] enumerated: host shows a new COM port\r\n");
        return 0;
    }

    if (rc == -1) {
        bsl_uart_puts("[usb] no 48 mhz clock: HSE missing or not ready\r\n");
    } else if (rc == -2) {
        bsl_uart_puts("[usb] no host: plug micro-usb (J83) into the pc first\r\n");
    } else {
        bsl_uart_puts("[usb] otg core did not come up\r\n");
    }
    bsl_uart_puts("[usb] state=");
    bsl_uart_puts(bsl_usb_state_text());
    bsl_uart_puts("\r\n");
    return -1;
}

void boot_update_slot_uart(uint8_t slot)
{
    app_package_hold(slot);
}

void boot_update_slot_uart_auto(void)
{
    app_package_hold(boot_update_target_slot());
}

void boot_update_slot_usb(uint8_t slot)
{
    if (usb_begin() != 0) {
        bsl_usb_stop();               /* 枚举不上就别把 D+ 上拉挂着 */
        boot_recovery_enter(0);
    }
    fml_ota_set_link(FML_OTA_LINK_USB);
    app_package_hold(slot);
}

void boot_update_boot_uart(void)
{
    boot_package_hold();
}

void boot_update_boot_usb(void)
{
    if (usb_begin() != 0) {
        bsl_usb_stop();
        boot_recovery_enter(0);
    }
    fml_ota_set_link(FML_OTA_LINK_USB);
    boot_package_hold();
    fml_ota_set_link(FML_OTA_LINK_UART);   /* 只有失败才会走到这里 */
    bsl_usb_stop();
}

/* ------------------------------------------------------------------ SD 通道
 * 写目标槽后切元数据并复位，不就地跳转：新镜像要按"boot 记 btry、runtime 清零"
 * 的正常路径再验证一次。
 */
void boot_update_slot_sd(uint8_t slot)
{
    boot_ind_transfer();              /* 擦写期间蓝灯常亮，与串口升级同一灯语 */

    const int rc = fml_sd_update_slot(slot, boot_log_sd_progress);
    if (rc == FML_SD_OK) {
        if (fml_meta_switch_slot(slot) != 0) {
            bsl_uart_puts("[sd] warn: meta switch failed (EEPROM absent?)\r\n");
        }
        bsl_uart_puts("[sd] done, rebooting into slot ");
        bsl_uart_puts(fml_slot_get(slot)->name);
        bsl_uart_puts("\r\n");
        boot_ind_green(UPD_GREEN_SHOW_MS);
        bsl_reset_system();
    }

    /* 失败：目标槽可能只剩半个镜像，但另一槽没动过，回落到能跑的那一槽 */
    boot_log_err("[sd] failed", rc);
    for (uint8_t s = 0U; s < FML_SLOT_COUNT; s++) {
        if ((s != slot) && (slot_image_ok(s) != 0)) {
            jump_to_slot(s);
        }
    }
    boot_recovery_enter(1);
}

void boot_update_boot_sd(void)
{
    boot_ind_transfer();

    /* fml_sd_update_boot 内部写非活动副本并在校验通过后切记录，
     * 返回 OK 就代表"下次复位跳的是新副本"，这里不需要再置任何标记。 */
    const int rc = fml_sd_update_boot(boot_log_sd_progress);
    if (rc == FML_SD_OK) {
        fml_image_info_t info;
        if (fml_bootota_copy_check((uint8_t)fml_bootota_active_slot(), &info) == 0) {
            bsl_uart_puts("[sd] boot copy v");
            bsl_uart_putu(info.img_ver);
        } else {
            bsl_uart_puts("[sd] boot copy");
        }
        bsl_uart_puts(" written to inactive copy, rebooting to apply\r\n");
        boot_ind_green(UPD_GREEN_SHOW_MS);
        bsl_reset_system();
    }

    boot_log_err("[sd] boot package failed", rc);
    bsl_uart_puts("[sd] active boot copy untouched, still on v" BOOT_VERSION_STR "\r\n");
    boot_ind_red();
    boot_recovery_enter(1);
}
