/**
 * @file    boot_update.h
 * @brief   boot 的四条升级通道（串口 / USB / SD 卡 / boot 自更新）的驻留段。
 *
 * 分工：
 *   - fml_* 负责"包怎么收、怎么校验、写到哪"；
 *   - 本模块负责"选哪个槽、失败后往哪退、灯怎么亮、什么时候复位"；
 *   - 具体颜色与节奏一律走 boot_ind，日志一律走 boot_log。
 * 所有 *_slot_* 结尾的函数在失败且无路可退时进恢复模式，只有明确标了"可返回"
 * 的才回到调用方继续启动流程。
 */
#ifndef BOOT_UPDATE_H
#define BOOT_UPDATE_H

#include <stdint.h>

/**
 * @brief 自动选槽：当前槽能跑就写另一个（留可回滚镜像），当前槽本来就坏就原地重写。
 * @note  串口 / USB / SD 三条应用升级通道共用这一条规则。
 */
uint8_t boot_update_target_slot(void);

/** 串口 / USB 链路接收 app 包到指定槽；成功复位，失败回退或进恢复模式。 */
void boot_update_slot_uart(uint8_t slot) __attribute__((noreturn));
void boot_update_slot_usb(uint8_t slot) __attribute__((noreturn));

/** 串口接收 app 包，目标槽自动选。 */
void boot_update_slot_uart_auto(void) __attribute__((noreturn));

/** 串口 / USB 链路接收 boot 包到非活动副本；成功后切记录并复位，失败则返回。 */
void boot_update_boot_uart(void);
void boot_update_boot_usb(void);

/** SD 卡通道：写指定槽 / 升级 boot 自身。 */
void boot_update_slot_sd(uint8_t slot) __attribute__((noreturn));
void boot_update_boot_sd(void) __attribute__((noreturn));

#endif /* BOOT_UPDATE_H */
