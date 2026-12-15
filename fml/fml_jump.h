/**
 * @file    fml_jump.h
 * @brief   跳转到 app 镜像执行。
 */
#ifndef FML_JUMP_H
#define FML_JUMP_H

#include <stdint.h>

/**
 * @brief 把控制权交给 hdr_base 处的镜像（不返回）。
 *
 * 关中断、关 SysTick、清 NVIC、设 VTOR，然后设 MSP 跳 Reset_Handler。
 * 调用前必须先 fml_image_check() 通过。
 */
void fml_jump_to_image(uint32_t hdr_base) __attribute__((noreturn));

#endif /* FML_JUMP_H */
