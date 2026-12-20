/**
 * @file    boot_ind.h
 * @brief   boot 阶段指示灯语与蜂鸣的统一出口（REQ-LED-001）。
 *
 * 灯语只允许在这里定义颜色与节奏，调用方只说"现在处于哪个阶段"：
 *   传输中 -> 蓝常亮、跳转前 -> 绿常亮、失败驻留 -> 红 1 Hz + 同频蜂鸣、
 *   上电展示 -> 蓝 1 Hz。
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

/** 失败瞬间：全灭 + 红灯常亮（一次性提示，不维持节奏）。 */
void boot_ind_red(void);

/**
 * @brief 进入故障驻留态：红 1 Hz 闪 + 蜂鸣同频（每周期前 100 ms，占空比 10%）。
 *
 * 进入后必须由驻留环反复调用 boot_ind_fault_poll()，灯和声音才动；
 * 现场有人操作（串口有输入）时调 boot_ind_fault_stop() 停止告警。
 */
void boot_ind_fault(void);

/** 故障驻留环里每轮调用一次：按相位摆红灯与蜂鸣（非阻塞）。 */
void boot_ind_fault_poll(void);

/**
 * @brief 静音：红灯继续 1 Hz 闪，蜂鸣不再响。
 *
 * 用在"自动重试已经放弃、只剩等人来处理"的状态（见 fml_recov.h 的重试上限）：
 * 那时还会持续驻留很久，再一直滴就是噪音。故障本身仍然看得见。
 */
void boot_ind_fault_mute(void);

/** 解除告警：静音，红灯转为常亮驻留提示。 */
void boot_ind_fault_stop(void);

#endif /* BOOT_IND_H */
