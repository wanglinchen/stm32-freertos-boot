/* 已停用（A/B 双槽）：staging 区被 Slot B 占用，搬运逻辑由 fml_ota 直接写目标槽取代。\n * 本文件不再参与构建（不在 project/Makefile 的 SRCS 与 scripts/build.ps1 的 $Sources 中），\n * 保留仅为对照单槽时代的实现思路。 */
/**
 * @file    fml_loader.h
 * @brief   staging 区升级包 -> app 区 的搬运。
 */
#ifndef FML_LOADER_H
#define FML_LOADER_H

#include <stdint.h>

/** 可选进度回调：每擦一个扇区、每拷一块都会调用。当前未用于指示灯（见 R-LED-11），可传 0。 */
typedef void (*fml_loader_progress_t)(uint32_t done, uint32_t total);

/**
 * @brief 把 staging 区的有效镜像写入 app 区。
 *
 * 流程：校验升级包 -> 擦除 app 扇区 4-10 -> 逐块搬运 -> 校验 app 区 CRC
 *      -> 作废 staging 头。
 *
 * @return 0 成功；负值失败（擦除/写入/校验错误，或升级包本身无效）
 */
int fml_loader_apply(fml_loader_progress_t cb);

#endif /* FML_LOADER_H */
