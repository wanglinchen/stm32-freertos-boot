/**
 * @file    fml_sign.c
 */
#include "fml_sign.h"
#include "bsl_flash.h"
#include "fml_sha256.h"
#include "fml_sign_key.h"

#define SIG_CHUNK 512U

/** 头里 sig 字段相对头起点的偏移（32）与长度（32），改动时与 fml_image_hdr_t 同步。 */
#define SIG_HDR_OFF 32U

static uint8_t s_hdr[FML_IMG_HDR_SIZE];
static uint8_t s_chunk[SIG_CHUNK];

int fml_sign_compute(uint32_t base, uint32_t payload_size, uint8_t out[FML_SIG_MAX_LEN])
{
    const fml_image_hdr_t *hdr = (const fml_image_hdr_t *)base;
    fml_hmac_ctx_t ctx;
    uint32_t off;

    if ((hdr->sig_alg != FML_SIG_ALG_HMAC_SHA256) ||
        (hdr->sig_len != FML_SHA256_LEN)) {
        return -2;
    }

    /* 头按原样读出来、只把 sig 段清零后参与运算：
     * 直接对 Flash 里的头做 HMAC 会把"签名本身"也算进去，永远对不上。 */
    bsl_flash_read(base, s_hdr, FML_IMG_HDR_SIZE);
    for (uint32_t i = 0U; i < FML_SIG_MAX_LEN; i++) {
        s_hdr[SIG_HDR_OFF + i] = 0U;
    }

    fml_hmac_begin(&ctx, k_fml_sign_key, FML_SIGN_KEY_LEN);
    fml_hmac_update(&ctx, s_hdr, FML_IMG_HDR_SIZE);

    const uint32_t payload = fml_image_payload(base);
    for (off = 0U; off < payload_size; ) {
        const uint32_t n = ((payload_size - off) < SIG_CHUNK)
                               ? (payload_size - off) : SIG_CHUNK;
        bsl_flash_read(payload + off, s_chunk, n);
        fml_hmac_update(&ctx, s_chunk, n);
        off += n;
    }

    fml_hmac_end(&ctx, out);
    return 0;
}

int fml_sign_verify(uint32_t base, uint32_t payload_size)
{
    const fml_image_hdr_t *hdr = (const fml_image_hdr_t *)base;
    uint8_t calc[FML_SIG_MAX_LEN];

    if (hdr->sig_alg == FML_SIG_ALG_NONE) {
        return -1;
    }
    if (fml_sign_compute(base, payload_size, calc) != 0) {
        return -2;
    }
    if (fml_sha256_equal(calc, hdr->sig) == 0) {
        return -3;
    }
    return 0;
}
