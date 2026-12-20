/**
 * @file    bsl_eeprom.h
 * @brief   AT24C02（I2C1：SCL=PB6 / SDA=PB7）读写。
 *
 * 为什么是软件位操作 I2C 而不是硬件 I2C 外设：
 *   boot 跑在 HSI 16 MHz、不带 HAL，硬件 I2C 的时序/错误恢复（总线卡死、
 *   BUSY 位不复位）代码量比位操作还大；这里只有 ~256 B 的小数据量，
 *   100 kHz 位操作足够，且任何一步失败都能立刻返回错误、不阻塞启动。
 *
 * 器件挂了（没焊、总线没上拉）时所有函数返回负值，boot 必须能继续启动——
 * 元数据只是"锦上添花"，不能成为启动的必要条件。
 */
#ifndef BSL_EEPROM_H
#define BSL_EEPROM_H

#include <stdint.h>

/** 初始化 SCL/SDA 为开漏输出并释放总线（发 9 个时钟解卡）。 */
void bsl_eeprom_init(void);

/** 探测器件是否应答（0 = 在，负值 = 不在）。 */
int bsl_eeprom_present(void);

/**
 * @brief 从 addr 起读 len 字节。
 * @return 0 成功；-1 起始条件失败；-2 器件无应答；-3 越界
 */
int bsl_eeprom_read(uint8_t addr, uint8_t *buf, uint16_t len);

/**
 * @brief 从 addr 起写 len 字节（自动按 8 B 页拆分，每页等 5 ms 写周期）。
 * @return 0 成功；负值同上
 */
int bsl_eeprom_write(uint8_t addr, const uint8_t *buf, uint16_t len);

#endif /* BSL_EEPROM_H */
