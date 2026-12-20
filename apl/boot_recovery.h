/**
 * @file    boot_recovery.h
 * @brief   恢复模式驻留环：红灯 + 蜂鸣告警 + 串口命令行，不返回。
 */
#ifndef BOOT_RECOVERY_H
#define BOOT_RECOVERY_H

/**
 * @brief 进入恢复模式，永不返回。
 * @param fault 0 = 用户主动（'R'）进来自检，只"嘀"一声；
 *              1 = 真故障（无可用镜像 / 升级失败），1 Hz 鸣叫并由 IWDG 6 s 后复位；
 *              2 = faulttest（故障路径自测），立刻武装 IWDG 且输入不可取消。
 */
void boot_recovery_enter(int fault) __attribute__((noreturn));

#endif /* BOOT_RECOVERY_H */
