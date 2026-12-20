/**
 * @file    fml_sha256.c
 */
#include "fml_sha256.h"

static const uint32_t k_k[64] = {
    0x428A2F98UL, 0x71374491UL, 0xB5C0FBCFUL, 0xE9B5DBA5UL,
    0x3956C25BUL, 0x59F111F1UL, 0x923F82A4UL, 0xAB1C5ED5UL,
    0xD807AA98UL, 0x12835B01UL, 0x243185BEUL, 0x550C7DC3UL,
    0x72BE5D74UL, 0x80DEB1FEUL, 0x9BDC06A7UL, 0xC19BF174UL,
    0xE49B69C1UL, 0xEFBE4786UL, 0x0FC19DC6UL, 0x240CA1CCUL,
    0x2DE92C6FUL, 0x4A7484AAUL, 0x5CB0A9DCUL, 0x76F988DAUL,
    0x983E5152UL, 0xA831C66DUL, 0xB00327C8UL, 0xBF597FC7UL,
    0xC6E00BF3UL, 0xD5A79147UL, 0x06CA6351UL, 0x14292967UL,
    0x27B70A85UL, 0x2E1B2138UL, 0x4D2C6DFCUL, 0x53380D13UL,
    0x650A7354UL, 0x766A0ABBUL, 0x81C2C92EUL, 0x92722C85UL,
    0xA2BFE8A1UL, 0xA81A664BUL, 0xC24B8B70UL, 0xC76C51A3UL,
    0xD192E819UL, 0xD6990624UL, 0xF40E3585UL, 0x106AA070UL,
    0x19A4C116UL, 0x1E376C08UL, 0x2748774CUL, 0x34B0BCB5UL,
    0x391C0CB3UL, 0x4ED8AA4AUL, 0x5B9CCA4FUL, 0x682E6FF3UL,
    0x748F82EEUL, 0x78A5636FUL, 0x84C87814UL, 0x8CC70208UL,
    0x90BEFFFAUL, 0xA4506CEBUL, 0xBEF9A3F7UL, 0xC67178F2UL
};

static uint32_t rotr(uint32_t v, uint32_t n)
{
    return (v >> n) | (v << (32U - n));
}

static void compress(fml_sha256_ctx_t *ctx, const uint8_t *p)
{
    uint32_t w[64];

    for (uint32_t i = 0U; i < 16U; i++) {
        w[i] = ((uint32_t)p[i * 4U] << 24) | ((uint32_t)p[i * 4U + 1U] << 16) |
               ((uint32_t)p[i * 4U + 2U] << 8) | (uint32_t)p[i * 4U + 3U];
    }
    for (uint32_t i = 16U; i < 64U; i++) {
        const uint32_t s0 = rotr(w[i - 15U], 7U) ^ rotr(w[i - 15U], 18U) ^ (w[i - 15U] >> 3);
        const uint32_t s1 = rotr(w[i - 2U], 17U) ^ rotr(w[i - 2U], 19U) ^ (w[i - 2U] >> 10);
        w[i] = w[i - 16U] + s0 + w[i - 7U] + s1;
    }

    uint32_t a = ctx->h[0];
    uint32_t b = ctx->h[1];
    uint32_t c = ctx->h[2];
    uint32_t d = ctx->h[3];
    uint32_t e = ctx->h[4];
    uint32_t f = ctx->h[5];
    uint32_t g = ctx->h[6];
    uint32_t h = ctx->h[7];

    for (uint32_t i = 0U; i < 64U; i++) {
        const uint32_t s1 = rotr(e, 6U) ^ rotr(e, 11U) ^ rotr(e, 25U);
        const uint32_t ch = (e & f) ^ ((~e) & g);
        const uint32_t t1 = h + s1 + ch + k_k[i] + w[i];
        const uint32_t s0 = rotr(a, 2U) ^ rotr(a, 13U) ^ rotr(a, 22U);
        const uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t t2 = s0 + mj;

        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }

    ctx->h[0] += a;
    ctx->h[1] += b;
    ctx->h[2] += c;
    ctx->h[3] += d;
    ctx->h[4] += e;
    ctx->h[5] += f;
    ctx->h[6] += g;
    ctx->h[7] += h;
}

void fml_sha256_init(fml_sha256_ctx_t *ctx)
{
    ctx->h[0] = 0x6A09E667UL;
    ctx->h[1] = 0xBB67AE85UL;
    ctx->h[2] = 0x3C6EF372UL;
    ctx->h[3] = 0xA54FF53AUL;
    ctx->h[4] = 0x510E527FUL;
    ctx->h[5] = 0x9B05688CUL;
    ctx->h[6] = 0x1F83D9ABUL;
    ctx->h[7] = 0x5BE0CD19UL;
    ctx->buflen = 0U;
    ctx->total  = 0U;
}

void fml_sha256_update(fml_sha256_ctx_t *ctx, const uint8_t *data, uint32_t len)
{
    for (uint32_t i = 0U; i < len; i++) {
        ctx->buf[ctx->buflen++] = data[i];
        if (ctx->buflen == 64U) {
            compress(ctx, ctx->buf);
            ctx->buflen = 0U;
        }
    }
    ctx->total += len;
}

void fml_sha256_final(fml_sha256_ctx_t *ctx, uint8_t out[FML_SHA256_LEN])
{
    const uint64_t bits = ctx->total * 8U;

    /* 0x80 + 补 0 到 56，再放 8 B 大端比特长度 */
    ctx->buf[ctx->buflen++] = 0x80U;
    if (ctx->buflen > 56U) {
        while (ctx->buflen < 64U) {
            ctx->buf[ctx->buflen++] = 0U;
        }
        compress(ctx, ctx->buf);
        ctx->buflen = 0U;
    }
    while (ctx->buflen < 56U) {
        ctx->buf[ctx->buflen++] = 0U;
    }
    for (uint32_t i = 0U; i < 8U; i++) {
        ctx->buf[56U + i] = (uint8_t)(bits >> ((7U - i) * 8U));
    }
    compress(ctx, ctx->buf);

    for (uint32_t i = 0U; i < 8U; i++) {
        out[i * 4U]      = (uint8_t)(ctx->h[i] >> 24);
        out[i * 4U + 1U] = (uint8_t)(ctx->h[i] >> 16);
        out[i * 4U + 2U] = (uint8_t)(ctx->h[i] >> 8);
        out[i * 4U + 3U] = (uint8_t)ctx->h[i];
    }
}

void fml_hmac_begin(fml_hmac_ctx_t *ctx, const uint8_t *key, uint32_t key_len)
{
    uint8_t k[64];

    for (uint32_t i = 0U; i < sizeof(k); i++) {
        k[i] = 0U;
    }
    if (key_len > 64U) {
        fml_sha256_ctx_t tmp;
        fml_sha256_init(&tmp);
        fml_sha256_update(&tmp, key, key_len);
        fml_sha256_final(&tmp, k);        /* 前 32 B 有效，其余保持 0 */
    } else {
        for (uint32_t i = 0U; i < key_len; i++) {
            k[i] = key[i];
        }
    }

    for (uint32_t i = 0U; i < 64U; i++) {
        k[i] ^= 0x36U;
    }
    fml_sha256_init(&ctx->inner);
    fml_sha256_update(&ctx->inner, k, sizeof(k));

    for (uint32_t i = 0U; i < 64U; i++) {
        ctx->opad_key[i] = k[i] ^ (0x36U ^ 0x5cU);   /* 复原成 key 后再异或 opad */
    }
}

void fml_hmac_update(fml_hmac_ctx_t *ctx, const uint8_t *data, uint32_t len)
{
    fml_sha256_update(&ctx->inner, data, len);
}

void fml_hmac_end(fml_hmac_ctx_t *ctx, uint8_t out[FML_SHA256_LEN])
{
    uint8_t inner_digest[FML_SHA256_LEN];
    fml_sha256_ctx_t outer;

    fml_sha256_final(&ctx->inner, inner_digest);
    fml_sha256_init(&outer);
    fml_sha256_update(&outer, ctx->opad_key, sizeof(ctx->opad_key));
    fml_sha256_update(&outer, inner_digest, sizeof(inner_digest));
    fml_sha256_final(&outer, out);
}

void fml_hmac_sha256(const uint8_t *key, uint32_t key_len,
                     const uint8_t *data, uint32_t len,
                     uint8_t out[FML_SHA256_LEN])
{
    fml_hmac_ctx_t ctx;

    fml_hmac_begin(&ctx, key, key_len);
    fml_hmac_update(&ctx, data, len);
    fml_hmac_end(&ctx, out);
}

int fml_sha256_equal(const uint8_t *a, const uint8_t *b)
{
    uint8_t diff = 0U;

    for (uint32_t i = 0U; i < FML_SHA256_LEN; i++) {
        diff |= (uint8_t)(a[i] ^ b[i]);
    }
    return (diff == 0U) ? 1 : 0;
}
