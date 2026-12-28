/**
 * @file    fml_image.c
 */
#include "fml_image.h"
#include "bsl_flash.h"
#include "fml_sign.h"

/* CRC32 半字节查表（反射多项式 0xEDB88320），与 zlib.crc32 等价 */
static const uint32_t k_crc_nibble[16] = {
    0x00000000UL, 0x1DB71064UL, 0x3B6E20C8UL, 0x26D930ACUL,
    0x76DC4190UL, 0x6B6B51F4UL, 0x4DB26158UL, 0x5005713CUL,
    0xEDB88320UL, 0xF00F9344UL, 0xD6D6A3E8UL, 0xCB61B38CUL,
    0x9B64C2B0UL, 0x86D3D2D4UL, 0xA00AE278UL, 0xBDBDF21CUL
};

uint32_t fml_image_crc32(const uint8_t *data, uint32_t len)
{
    return fml_image_crc32_end(fml_image_crc32_feed(fml_image_crc32_begin(), data, len));
}

uint32_t fml_image_crc32_begin(void)
{
    return 0xFFFFFFFFUL;
}

uint32_t fml_image_crc32_feed(uint32_t crc, const uint8_t *data, uint32_t len)
{
    uint32_t acc = crc;

    for (uint32_t i = 0U; i < len; i++) {
        acc ^= data[i];
        acc = (acc >> 4) ^ k_crc_nibble[acc & 0x0FUL];
        acc = (acc >> 4) ^ k_crc_nibble[acc & 0x0FUL];
    }
    return acc;
}

uint32_t fml_image_crc32_end(uint32_t crc)
{
    return crc ^ 0xFFFFFFFFUL;
}

uint32_t fml_image_payload(uint32_t base)
{
    return base + FML_IMG_HDR_SIZE;
}

int fml_image_check_vec(uint32_t base, uint32_t region_size, fml_image_info_t *info,
                        uint32_t vec_lo, uint32_t vec_hi)
{
    const fml_image_hdr_t *hdr = (const fml_image_hdr_t *)base;

    if (hdr->magic != FML_IMG_MAGIC) {
        return -1;
    }
    if (hdr->hdr_ver != FML_IMG_HDR_VER) {
        return -2;
    }
    /* 用减法而不是 hdr->size + FML_IMG_HDR_SIZE > region_size：
     * 擦到一半的 Flash 或卡上的坏头很容易读出 0xFFFFFFxx，加法一回绕就变成
     * "装得下"，接着 CRC32 会在 4 GB 地址空间里跑一遍——表现为上电后长时间
     * 无输出，最后撞默认异常处理复位，比直接报 bad size 难查得多。 */
    if (region_size <= FML_IMG_HDR_SIZE) {
        return -3;
    }
    if ((hdr->size < 8U) || (hdr->size > (region_size - FML_IMG_HDR_SIZE))) {
        return -3;
    }

    const uint32_t payload = fml_image_payload(base);
    const uint32_t msp = *(const volatile uint32_t *)payload;
    const uint32_t reset = *(const volatile uint32_t *)(payload + 4U);

    if (msp < FML_RAM_BASE || msp > FML_RAM_END) {
        return -4;
    }
    if ((reset & 1UL) == 0U) {                       /* Thumb 位必须为 1 */
        return -5;
    }
    /* Reset 必须落在允许的向量范围内，而不是"Flash 里任意位置"：
     * 只查 Flash 范围时，一个损坏或构造的头能让 app 的 Reset 指回 boot 自己，
     * 表现为无限自我重启，比直接报错更难查。 */
    if ((reset & ~1UL) < vec_lo || (reset & ~1UL) >= vec_hi) {
        return -6;
    }

    const uint32_t crc = fml_image_crc32((const uint8_t *)payload, hdr->size);
    if (crc != hdr->crc32) {
        return -7;
    }

    /* 签名最后验：CRC 都不对的镜像没必要再跑一遍 SHA-256。
     * 未签名时：FML_SIGN_REQUIRE=1 直接拒（-8），=0 才允许放行。 */
    if (hdr->sig_alg == FML_SIG_ALG_NONE) {
#if FML_SIGN_REQUIRE
        return -8;
#else
        /* 编译期放开验签的构建：仍要能看出这是未签名镜像 */
#endif
    } else {
        const int src = fml_sign_verify(base, hdr->size);
        if (src != 0) {
            return (src == -1) ? -8 : -9;
        }
    }

    if (info != 0) {
        info->img_ver = hdr->img_ver;
        info->size = hdr->size;
        info->crc32 = hdr->crc32;
        info->build_id = hdr->build_id;
        info->signed_ok = (hdr->sig_alg == FML_SIG_ALG_HMAC_SHA256) ? 1U : 0U;
    }
    return 0;
}

int fml_image_check(uint32_t base, uint32_t region_size, fml_image_info_t *info)
{
    return fml_image_check_vec(base, region_size, info,
                               fml_image_payload(base), base + region_size);
}

const char *fml_image_strerror(int rc)
{
    switch (rc) {
    case 0:   return "ok";
    case -1:  return "no magic";
    case -2:  return "bad hdr_ver";
    case -3:  return "bad size";
    case -4:  return "bad MSP";
    case -5:  return "bad reset (thumb bit)";
    case -6:  return "reset out of range";
    case -7:  return "crc32 mismatch";
    case -8:  return "unsigned image";
    case -9:  return "signature mismatch";
    default:  return "unknown";
    }
}

int fml_image_mark_invalid(uint32_t base)
{
    const uint32_t zero = 0U;
    return bsl_flash_write(base, (const uint8_t *)&zero, sizeof(zero));
}

/* 槽表：boot 选槽、擦写、日志都从这里取地址，避免同一个数字散落在多处。 */
static const fml_slot_t s_slots[FML_SLOT_COUNT] = {
    { FML_SLOT_A_BASE, FML_SLOT_A_SIZE, FML_SLOT_A_SECTOR_FIRST, FML_SLOT_A_SECTOR_LAST, "A" },
    { FML_SLOT_B_BASE, FML_SLOT_B_SIZE, FML_SLOT_B_SECTOR_FIRST, FML_SLOT_B_SECTOR_LAST, "B" },
};

const fml_slot_t *fml_slot_get(uint8_t slot)
{
    if (slot >= FML_SLOT_COUNT) {
        return 0;
    }
    return &s_slots[slot];
}

/* boot 副本表：和槽表同理，地址只写一遍。跳板里那份是独立抄写的（跳板不能依赖 boot 代码），
 * 两边的数字由 scripts/check_parity.py 的一致性断言锁住。 */
static const fml_boot_copy_t s_boot_copies[FML_BOOT_COUNT] = {
    { FML_BOOT_A_BASE, FML_BOOT_A_SIZE, FML_BOOT_A_SECTOR_FIRST, FML_BOOT_A_SECTOR_LAST, "A" },
    { FML_BOOT_B_BASE, FML_BOOT_B_SIZE, FML_BOOT_B_SECTOR_FIRST, FML_BOOT_B_SECTOR_LAST, "B" },
};

const fml_boot_copy_t *fml_boot_copy_get(uint8_t slot)
{
    if (slot >= FML_BOOT_COUNT) {
        return 0;
    }
    return &s_boot_copies[slot];
}
