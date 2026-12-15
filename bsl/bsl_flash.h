/**
 * @file    bsl_flash.h
 * @brief   内部 Flash 擦写（STM32F4，字节编程，无需 VPP）。
 *
 * 只提供 bootloader 需要的三个动作：解锁/加锁、按扇区擦除、按字节写入。
 */
#ifndef BSL_FLASH_H
#define BSL_FLASH_H

#include <stdint.h>

/** 解锁 Flash 控制寄存器。 */
void bsl_flash_unlock(void);

/** 重新加锁。 */
void bsl_flash_lock(void);

/**
 * @brief 擦除单个扇区。
 * @param snb 扇区号（F429IGT6：0-3 为 16 KB，4 为 64 KB，5-11 为 128 KB）
 * @return 0 成功，负值失败
 */
int bsl_flash_erase_sector(uint32_t snb);

/**
 * @brief 擦除 [first, last] 闭区间内的扇区。
 */
int bsl_flash_erase_sectors(uint32_t first, uint32_t last);

/**
 * @brief 从 addr 开始写入 len 个字节。
 * @note  目标区域必须已擦除；不做跨扇区判断。
 */
int bsl_flash_write(uint32_t addr, const uint8_t *src, uint32_t len);

/** 从 Flash 读一段数据（普通内存访问）。 */
void bsl_flash_read(uint32_t addr, uint8_t *dst, uint32_t len);

#endif /* BSL_FLASH_H */
