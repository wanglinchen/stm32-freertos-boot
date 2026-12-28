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
 * @brief 查 boot 自身所在区（S0-S4 = 跳板 + 两个副本）是否已被写保护。
 * @return 1 = 五扇区全部受保护，0 = 未保护或部分保护
 * @note  只读 OPTCR，不修改选项字节：boot 若自己去写选项字节，一旦写错就会
 *        把自己永久锁成只读。真正的加固由 scripts/secure.py protect 经调试口执行。
 *
 * v1.12 起 S0-S4 的语义是"跳板 S0 + boot A S1-S3 + boot B S4"。
 * boot 自更新只写非活动副本，所以"全保护"必然收不了包——
 * 判断粒度选最严的五扇区全保护，宁可让用户先显式放开，也不要在半保护状态下写。
 */
int bsl_flash_wrp_boot_region(void);

/**
 * @brief  boot 区五个扇区的原始 nWRP[4:0]（位为 0 = 该扇区已写保护）。
 *
 * 只给日志分类用：0x00 全保护、0x1E "跳板冻结 + 副本可写"（量产推荐）、
 * 0x1F 全可写（开发期）。拿原始值而不是布尔，是为了让这三种状态在串口日志里分得开。
 */
uint32_t bsl_flash_wrp_boot_nwrp(void);

#endif /* BSL_FLASH_H */
