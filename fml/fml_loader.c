/* 已停用（A/B 双槽）：staging 区被 Slot B 占用，搬运逻辑由 fml_ota 直接写目标槽取代。\n * 本文件不再参与构建（不在 project/Makefile 的 SRCS 与 scripts/build.ps1 的 $Sources 中），\n * 保留仅为对照单槽时代的实现思路。 */
/**
 * @file    fml_loader.c
 */
#include "fml_loader.h"
#include "fml_image.h"
#include "bsl_flash.h"

#define FML_COPY_CHUNK 4096U

static uint8_t s_chunk[FML_COPY_CHUNK];

int fml_loader_apply(fml_loader_progress_t cb)
{
    fml_image_info_t info;

    if (fml_image_check(FML_STAGING_BASE, FML_STAGING_SIZE, &info) != 0) {
        return -1;
    }

    const uint32_t total = info.size + FML_IMG_HDR_SIZE;
    const uint32_t sectors = FML_APP_SECTOR_LAST - FML_APP_SECTOR_FIRST + 1U;

    bsl_flash_unlock();

    /* 1) 擦除 app 区 */
    for (uint32_t i = 0U; i < sectors; i++) {
        if (cb != 0) {
            cb(0U, total);
        }
        if (bsl_flash_erase_sector(FML_APP_SECTOR_FIRST + i) != 0) {
            bsl_flash_lock();
            return -2;
        }
    }

    /* 2) 逐块搬运 */
    uint32_t done = 0U;
    while (done < total) {
        uint32_t n = total - done;
        if (n > FML_COPY_CHUNK) {
            n = FML_COPY_CHUNK;
        }
        bsl_flash_read(FML_STAGING_BASE + done, s_chunk, n);
        if (bsl_flash_write(FML_APP_BASE + done, s_chunk, n) != 0) {
            bsl_flash_lock();
            return -3;
        }
        done += n;
        if (cb != 0) {
            cb(done, total);
        }
    }

    bsl_flash_lock();

    /* 3) 回读校验（连同向量表合法性一起查） */
    if (fml_image_check(FML_APP_BASE, FML_APP_SIZE, 0) != 0) {
        return -4;
    }

    /* 4) 作废暂存区，避免重复加载 */
    bsl_flash_unlock();
    (void)fml_image_mark_invalid(FML_STAGING_BASE);
    bsl_flash_lock();

    return 0;
}
