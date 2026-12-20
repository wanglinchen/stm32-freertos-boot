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
 * @return 0 成功；-1 等 BSY 超时；-2 Flash 报错（写保护/PGSERR 等）；-3 电压低于 PVD 阈值
 */
int bsl_flash_erase_sector(uint32_t snb);

/**
 * @brief 擦除 [first, last] 闭区间内的扇区。
 */
int bsl_flash_erase_sectors(uint32_t first, uint32_t last);

/**
 * @brief 从 addr 开始写入 len 个字节。
 * @note  目标区域必须已擦除；不做跨扇区判断。
 * @note  每 256 字节复查一次 PVD，掉电时立即返回 -3 而不是继续写半个镜像。
 */
int bsl_flash_write(uint32_t addr, const uint8_t *src, uint32_t len);

/** 从 Flash 读一段数据（普通内存访问）。 */
void bsl_flash_read(uint32_t addr, uint8_t *dst, uint32_t len);

/**
 * @brief 查 boot 自身所在区（S0-S4 = 运行区 + 暂存区）是否已被写保护。
 * @return 1 = 五扇区全部受保护，0 = 未保护或部分保护
 * @note  只读 OPTCR，不修改选项字节：boot 若自己去写选项字节，一旦写错就会
 *        把自己永久锁成只读。真正的加固由 scripts/protect.ps1 经调试口执行。
 */
int bsl_flash_wrp_s0_s3(void);

/**
 * @brief 查 boot 运行区（S0-S3，64 KB）是否被写保护。
 * @return 1 = S0-S3 全受保护（boot 自更新必然失败）；0 = 至少一个可写
 * @note  boot 自更新要把新镜像搬进 S0-S3，所以判断粒度必须是这四个扇区，
 *        用 bsl_flash_wrp_s0_s3 会漏掉"只保护了暂存区 S4"这种配置。
 */
int bsl_flash_wrp_run_area(void);

/**
 * @brief 查 boot 暂存区（S4，64 KB）是否被写保护。
 * @return 1 = S4 受保护（boot 自更新收包必然失败）；0 = 可写
 */
int bsl_flash_wrp_stage_area(void);

#endif /* BSL_FLASH_H */
