/**
 * @file    fml_image.c
 */
#include "fml_image.h"
#include "bsl_flash.h"

/* CRC32 半字节查表（反射多项式 0xEDB88320），与 zlib.crc32 等价 */
static const uint32_t k_crc_nibble[16] = {
    0x00000000UL, 0x1DB71064UL, 0x3B6E20C8UL, 0x26D930ACUL,
    0x76DC4190UL, 0x6B6B51F4UL, 0x4DB26158UL, 0x5005713CUL,
    0xEDB88320UL, 0xF00F9344UL, 0xD6D6A3E8UL, 0xCB61B38CUL,
    0x9B64C2B0UL, 0x86D3D2D4UL, 0xA00AE278UL, 0xBDBDF21CUL
};

uint32_t fml_image_crc32(const uint8_t *data, uint32_t len)
{
    uint32_t crc = 0xFFFFFFFFUL;

    for (uint32_t i = 0U; i < len; i++) {
        crc ^= data[i];
        crc = (crc >> 4) ^ k_crc_nibble[crc & 0x0FUL];
        crc = (crc >> 4) ^ k_crc_nibble[crc & 0x0FUL];
    }
    return crc ^ 0xFFFFFFFFUL;
}

uint32_t fml_image_payload(uint32_t base)
{
    return base + FML_IMG_HDR_SIZE;
}

int fml_image_check(uint32_t base, uint32_t region_size, fml_image_info_t *info)
{
    const fml_image_hdr_t *hdr = (const fml_image_hdr_t *)base;

    if (hdr->magic != FML_IMG_MAGIC) {
        return -1;
    }
    if (hdr->hdr_ver != FML_IMG_HDR_VER) {
        return -2;
    }
    if (hdr->size == 0U || (hdr->size + FML_IMG_HDR_SIZE) > region_size) {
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
    if ((reset & ~1UL) < FML_FLASH_BASE || (reset & ~1UL) >= FML_FLASH_END) {
        return -6;
    }

    const uint32_t crc = fml_image_crc32((const uint8_t *)payload, hdr->size);
    if (crc != hdr->crc32) {
        return -7;
    }

    if (info != 0) {
        info->img_ver = hdr->img_ver;
        info->size = hdr->size;
        info->crc32 = hdr->crc32;
        info->build_id = hdr->build_id;
    }
    return 0;
}

int fml_image_mark_invalid(uint32_t base)
{
    const uint32_t zero = 0U;
    return bsl_flash_write(base, (const uint8_t *)&zero, sizeof(zero));
}
