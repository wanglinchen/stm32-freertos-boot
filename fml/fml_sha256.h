/**
 * @file    fml_sha256.h
 * @brief   SHA-256 与 HMAC-SHA256 流式实现（纯 C，无动态内存）。
 *
 * 为什么是 HMAC 而不是非对称签名：
 *   boot 只有 32 KB 运行区，没有空间放 ECDSA/RSA 的大数与曲线代码；
 *   HMAC-SHA256 约 2 KB 代码即可完成"镜像必须由持有密钥的人生成"这一约束。
 *   代价与边界必须写清楚：密钥在固件里，防的是"未授权第三方刷写/伪造包"，
 *   不防拿到固件后逆向提取密钥。量产必须按批更换密钥。
 */
#ifndef FML_SHA256_H
#define FML_SHA256_H

#include <stdint.h>

#define FML_SHA256_LEN 32U

typedef struct {
    uint32_t h[8];
    uint32_t buflen;
    uint64_t total;
    uint8_t  buf[64];
} fml_sha256_ctx_t;

typedef struct {
    fml_sha256_ctx_t inner;
    uint8_t          opad_key[64];
} fml_hmac_ctx_t;

void fml_sha256_init(fml_sha256_ctx_t *ctx);
void fml_sha256_update(fml_sha256_ctx_t *ctx, const uint8_t *data, uint32_t len);
void fml_sha256_final(fml_sha256_ctx_t *ctx, uint8_t out[FML_SHA256_LEN]);

/** HMAC-SHA256 一段式接口（key 长度任意，内部按 64 B 分组处理）。 */
void fml_hmac_sha256(const uint8_t *key, uint32_t key_len,
                     const uint8_t *data, uint32_t len,
                     uint8_t out[FML_SHA256_LEN]);

void fml_hmac_begin(fml_hmac_ctx_t *ctx, const uint8_t *key, uint32_t key_len);
void fml_hmac_update(fml_hmac_ctx_t *ctx, const uint8_t *data, uint32_t len);
void fml_hmac_end(fml_hmac_ctx_t *ctx, uint8_t out[FML_SHA256_LEN]);

/** 定长比较，耗时与内容无关（避免按字节提前返回泄露信息）。 */
int fml_sha256_equal(const uint8_t *a, const uint8_t *b);

#endif /* FML_SHA256_H */
