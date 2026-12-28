/**
 * @file    fml_sign_key.h
 * @brief   镜像签名预共享密钥（HMAC-SHA256，32 字节）。
 *
 * ⚠ 这是**开发用**示例密钥，仓库里可见即等于公开。
 *   量产必须换成按产品/批次分发的密钥，并且与 scripts/boot.py pack 的取密钥方式保持一致：
 *   boot.py pack 直接解析本文件里的 `0xNN` 字节序列，不做第二份密钥副本——
 *   单一来源可以避免"固件用 A 密钥、打包用 B 密钥、刷进去全部验签失败"这种事故。
 *
 * 换密钥只改这里，然后重新 pack；已出厂设备需要用新密钥重新签名整包，
 * 否则新包在旧设备上会被拒（这是防降级的一部分，不是 bug）。
 */
#ifndef FML_SIGN_KEY_H
#define FML_SIGN_KEY_H

#include <stdint.h>

#define FML_SIGN_KEY_LEN 32U

static const uint8_t k_fml_sign_key[FML_SIGN_KEY_LEN] = {
    0x6B, 0x1F, 0x9A, 0x3C, 0x57, 0xD2, 0x08, 0xE4,
    0xB1, 0x4D, 0x77, 0x2A, 0xC9, 0x35, 0x6E, 0x90,
    0x0F, 0xA8, 0x52, 0xDC, 0x13, 0x7B, 0xE6, 0x44,
    0x29, 0xBD, 0x68, 0xF0, 0x95, 0x3E, 0xC2, 0x0A
};

#endif /* FML_SIGN_KEY_H */
