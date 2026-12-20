/**
 * @file    boot_cli.h
 * @brief   恢复模式的串口命令行。
 *
 * 为什么要有它：
 *   恢复模式下只有"等 Y 进 YMODEM"一条路，出了问题（比如包打错槽、元数据
 *   指向坏槽）现场没有任何手段排查。给几条只读/低危命令，能把"板子到底
 *   以为什么"和"Flash 里到底是什么"直接打出来，比重新烧一次快得多。
 *
 * 设计成逐字符喂入的状态机，而不是阻塞式的 readline：
 *   恢复模式要同时维持红灯常亮 + 蜂鸣每秒一声（REQ-LED-001），
 *   所以循环体每个 tick 只做"取一个字符"，节奏交给调用方。
 */
#ifndef BOOT_CLI_H
#define BOOT_CLI_H

#include <stdint.h>

/** feed 的返回值：告诉调用方要不要离开 CLI。 */
#define BOOT_CLI_ACT_NONE    0
#define BOOT_CLI_ACT_UPGRADE 1   /* 用户要求进串口升级（app 整包） */
#define BOOT_CLI_ACT_BOOTUP  2   /* 用户要求收 boot 自身整包到非活动副本 */
#define BOOT_CLI_ACT_SD_A    3   /* 用户要求从 SD 卡升级到 A 槽 */
#define BOOT_CLI_ACT_SD_B    4   /* 用户要求从 SD 卡升级到 B 槽 */
#define BOOT_CLI_ACT_SD_BOOT 5   /* 用户要求从 SD 卡升级 boot（按包自动选副本） */
#define BOOT_CLI_ACT_USB_A   6   /* 用户要求从 USB 虚拟串口升级到 A 槽 */
#define BOOT_CLI_ACT_USB_B   7   /* 用户要求从 USB 虚拟串口升级到 B 槽 */
#define BOOT_CLI_ACT_USB_BOOT 8  /* 用户要求从 USB 虚拟串口升级 boot 到非活动副本 */
#define BOOT_CLI_ACT_FAULT_TEST 9 /* 自检：强制进入 fault 驻留环（验证蜂鸣到 WDT 复位） */

/**
 * @brief 进入 CLI：打一行头信息并显示提示符。
 * @param version boot 版本串，如 "1.4"
 */
void boot_cli_begin(const char *version);

/** 重打提示符（每行执行完调用）。 */
void boot_cli_prompt(void);

/**
 * @brief 喂一个收到字符；行尾（CR/LF）时执行命令。
 * @return BOOT_CLI_ACT_NONE 继续；BOOT_CLI_ACT_UPGRADE 请调用方进升级流程
 * @note  `reboot` 命令会直接软复位，不返回。
 */
int boot_cli_feed(int c);

#endif /* BOOT_CLI_H */
