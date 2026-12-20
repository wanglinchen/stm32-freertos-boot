/**
 * @file    fml_sign.h
 * @brief   镜像签名校验（HMAC-SHA256，密钥见 fml_sign_key.h）。
 *
 * 覆盖范围：`sig[32] 清零后的 128 B 头 + payload`，
 * 即 img_ver / size / crc32 / build_id 都在签名保护内——改任何一位都会失败。
 *
 * 为什么不是"对 payload 签名"就够：
 *   只签 payload 的话，攻击者把 A 槽的合法 payload 配上一个 img_ver=99、
 *   或指向别处的 entry，照样能过验签。头必须一起签。
 */
#ifndef FML_SIGN_H
#define FML_SIGN_H

#include <stdint.h>
#include "fml_image.h"

/**
 * @brief 校验 base 处镜像的签名。
 * @param base         头部地址
 * @param payload_size payload 字节数（已由头部确认过范围）
 * @return 0 通过；-1 未签名；-2 算法不支持；-3 验签失败；-4 读失败
 */
int fml_sign_verify(uint32_t base, uint32_t payload_size);

/** 按当前密钥算一遍 base 处镜像的签名（给 CLI/自检用，不比较）。 */
int fml_sign_compute(uint32_t base, uint32_t payload_size, uint8_t out[FML_SIG_MAX_LEN]);

#endif /* FML_SIGN_H */
