/**
 * @file    boot_ind.h
 * @brief   boot 阶段指示灯语与蜂鸣的统一出口（REQ-LED-001）。
 *
 * 灯语只允许在这里定义颜色与节奏，调用方只说"现在处于哪个阶段"：
 *   传输中 -> 蓝常亮、跳转前 -> 绿闪、失败 -> 红常亮、上电展示 -> 蓝 1 Hz。
 * 这样改灯序只动一个文件，不会出现"某条通道忘了灭红灯"这种半成功观感。
 */
#ifndef BOOT_IND_H
#define BOOT_IND_H

#include <stdint.h>

/** 蓝灯 1 Hz 闪烁并维持 ms 毫秒（阻塞）。 */
void boot_ind_blink(uint32_t ms);

/** 全灭：任何阶段切换前的统一起点。 */
void boot_ind_off(void);

/** 传输/擦写期间：全灭 + 蓝灯常亮。 */
void boot_ind_transfer(void);

/** 校验通过即将跳转：全灭 + 绿灯常亮，保持 ms 毫秒让肉眼可见（不自动熄灭）。 */
void boot_ind_green(uint32_t ms);

/** 失败驻留：全灭 + 红灯常亮。 */
void boot_ind_red(void);

#endif /* BOOT_IND_H */
