/**
 * @file    boot_log.h
 * @brief   boot 启动日志的统一格式：槽位摘要、panic 现场、升级进度、错误码。
 *
 * 只做"把已有字段按固定格式打出来"，不判断任何业务含义——判断留在 boot_main
 * 与 boot_update，日志才不会反过来影响控制流。
 */
#ifndef BOOT_LOG_H
#define BOOT_LOG_H

#include <stdint.h>

#include "fml_image.h"

/** 打印 "前缀=0x<rc>"，用于所有失败分支。 */
void boot_log_err(const char *what, int rc);

/** 打印单个槽的镜像摘要（版本/构建号/长度/CRC）。 */
void boot_log_slot_image(uint8_t slot, const fml_image_info_t *info);

/** 打印上次 runtime 崩溃现场，打印后清除（同一条崩溃只报一次）。 */
void boot_log_panic(void);

/** YMODEM 接收进度：每 4 KB 一行。 */
void boot_log_ota_progress(uint32_t done, uint32_t total);

/** SD 卡升级进度：每 16 KB 一行。 */
void boot_log_sd_progress(uint32_t done, uint32_t total);

#endif /* BOOT_LOG_H */
