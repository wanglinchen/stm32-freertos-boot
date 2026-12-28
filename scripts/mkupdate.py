#!/usr/bin/env python3
"""把 .bin 打包成 bootloader 能识别的升级包（128 字节头 + payload + HMAC-SHA256 签名）。

头格式（小端）与 boot/fml/fml_image.h 的 fml_image_hdr_t 严格一致：
    magic       u32 @0    0x544F4F42 ('BOOT')
    hdr_ver     u16 @4    2
    img_ver     u16 @6    镜像版本
    size        u32 @8    payload 字节数
    crc32       u32 @12   payload 的 zlib CRC32
    entry_off   u32 @16   入口相对 payload 偏移（正常 0）
    build_id    u32 @20   构建序号/时间戳，仅追溯
    sig_alg     u32 @24   0 = 未签名，1 = HMAC-SHA256
    sig_len     u32 @28   签名长度（32）
    sig         32B @32   签名
    reserved    16*u32 @64

签名覆盖范围：sig 字段清零后的 128 B 头 + payload。
密钥唯一来源是 boot/fml/fml_sign_key.h 里的 k_fml_sign_key（解析 0xNN 字节），
避免"固件一套密钥、打包另一套密钥"这种必然导致全部验签失败的错配。

用法：
    python mkupdate.py app.bin -o update.bin --ver 3
    python mkupdate.py boot.bin -o boot_update.bin --ver 5 --kind boot
    python mkupdate.py update.bin --dump          # 解析 + 验签
    python mkupdate.py app.bin --unsigned         # 只在调试签名流程时用
"""
import argparse
import hashlib
import hmac
import re
import struct
import sys
import zlib
from pathlib import Path

MAGIC = 0x544F4F42
HDR_VER = 2
HDR_SIZE = 0x80

SIG_ALG_NONE = 0
SIG_ALG_HMAC_SHA256 = 1
SIG_LEN = 32

SIG_OFF = 32           # sig 在头里的偏移
SIG_END = SIG_OFF + SIG_LEN

# v1.12 分区（与 boot/fml/fml_image.h 一致），用来做"这个包该刷到哪"的粗检：
#   S0      0x08000000  16 KB  跳板（不打成包，由 SWD 直烧）
#   S1-S3   0x08004000  48 KB  boot 副本 A（payload 从 +0x80 起）
#   S4      0x08010000  64 KB  boot 副本 B
#   S5-S7   0x08020000 384 KB  app 槽 A
#   S8-S11  0x08080000 512 KB  app 槽 B
BOOT_A_BASE = 0x08004000
BOOT_A_END = 0x08010000
BOOT_B_BASE = 0x08010000
BOOT_B_END = 0x08020000
SLOT_A_BASE = 0x08020000
SLOT_A_END = 0x08080000
SLOT_B_BASE = 0x08080000
SLOT_B_END = 0x08100000

HERE = Path(__file__).resolve().parent
KEY_HEADER = HERE.parent / 'fml' / 'fml_sign_key.h'


def load_key(path: Path = KEY_HEADER) -> bytes:
    """从 C 头文件里取出密钥字节，保证打包端和固件端同一份密钥。"""
    if not path.is_file():
        raise SystemExit(f'找不到密钥头文件 {path}')
    text = path.read_text(encoding='utf-8', errors='replace')
    m = re.search(r'k_fml_sign_key\[[^\]]*\]\s*=\s*\{(.*?)\}', text, re.S)
    if not m:
        raise SystemExit(f'{path} 里没找到 k_fml_sign_key 数组')
    raw = bytes(int(x, 16) for x in re.findall(r'0x([0-9A-Fa-f]{2})', m.group(1)))
    if len(raw) != 32:
        raise SystemExit(f'密钥长度应为 32 B，实际 {len(raw)} B')
    return raw


def sign(key: bytes, hdr: bytes, payload: bytes) -> bytes:
    """HMAC over (sig 清零后的头) || payload。"""
    h = bytearray(hdr)
    h[SIG_OFF:SIG_END] = b'\x00' * SIG_LEN
    mac = hmac.new(key, bytes(h) + payload, hashlib.sha256).digest()
    return mac


def build_header(payload: bytes, img_ver: int, build_id: int, key: bytes | None) -> bytes:
    body = struct.pack(
        '<IHHIIIIII',
        MAGIC,
        HDR_VER,
        img_ver & 0xFFFF,
        len(payload),
        zlib.crc32(payload) & 0xFFFFFFFF,
        0,
        build_id & 0xFFFFFFFF,
        SIG_ALG_HMAC_SHA256 if key else SIG_ALG_NONE,
        SIG_LEN if key else 0,
    )
    hdr = bytearray(body + b'\x00' * (HDR_SIZE - len(body)))
    if key:
        hdr[SIG_OFF:SIG_END] = sign(key, bytes(hdr), payload)
    return bytes(hdr)


def _vec(payload: bytes) -> tuple[int, int]:
    if len(payload) < 8:
        return (0, 0)
    return struct.unpack('<II', payload[:8])


def check_target(kind: str, payload: bytes) -> list[str]:
    """按向量表判断这个包是否落在它声称的目标区，避免刷错区变砖。"""
    msp, reset = _vec(payload)
    vec = reset & ~1
    notes = []
    if not (0x20000000 <= msp <= 0x20020000):
        notes.append(f'MSP 0x{msp:08X} 不在 SRAM 范围')
    if kind == 'boot':
        # boot 包分两份镜像（同一源码按两个基址各链一遍），Reset 必须落在副本的 payload 段：
        # A 0x08004080-0x0800FFFF、B 0x08010080-0x0801FFFF，不能越到对方的副本里。
        if not ((BOOT_A_BASE + HDR_SIZE <= vec < BOOT_A_END) or
                (BOOT_B_BASE + HDR_SIZE <= vec < BOOT_B_END)):
            notes.append(f'Reset 0x{vec:08X} 不在任何 boot 副本内 '
                         f'(A 0x{BOOT_A_BASE + HDR_SIZE:08X}-0x{BOOT_A_END:08X}, '
                         f'B 0x{BOOT_B_BASE + HDR_SIZE:08X}-0x{BOOT_B_END:08X})')
    else:
        if not (SLOT_A_BASE <= vec < SLOT_B_END):
            notes.append(f'Reset 0x{vec:08X} 不在 A/B 槽范围')
    return notes


def parse(path: Path, key: bytes | None) -> int:
    raw = path.read_bytes()
    if len(raw) < HDR_SIZE:
        print('文件比头部还短，不是合法升级包')
        return 1
    (magic, hdr_ver, img_ver, size, crc, entry_off, build_id,
     sig_alg, sig_len) = struct.unpack('<IHHIIIIII', raw[:32])
    stored_sig = raw[SIG_OFF:SIG_END]
    payload = raw[HDR_SIZE:]

    print(f'magic      : 0x{magic:08X} {"OK" if magic == MAGIC else "不一致"}')
    print(f'hdr_ver    : {hdr_ver} {"OK" if hdr_ver == HDR_VER else "不一致"}')
    print(f'img_ver    : {img_ver}')
    print(f'size       : {size} (实际 {len(payload)})')
    print(f'crc32      : 0x{crc:08X} (重算 0x{zlib.crc32(payload) & 0xFFFFFFFF:08X})')
    print(f'entry_off  : {entry_off}')
    print(f'build_id   : {build_id}')
    print(f'sig_alg    : {sig_alg} ({ "none" if sig_alg == SIG_ALG_NONE else "HMAC-SHA256" })')

    sig_ok = True
    if sig_alg == SIG_ALG_HMAC_SHA256:
        if key is None:
            print('sig        : 无法校验（没有密钥）')
            sig_ok = False
        else:
            calc = sign(key, raw[:HDR_SIZE], payload)
            sig_ok = hmac.compare_digest(calc, stored_sig)
            print(f'sig        : {"OK" if sig_ok else "不匹配"}')
    elif sig_alg == SIG_ALG_NONE:
        print('sig        : 未签名')

    ok = (magic == MAGIC and hdr_ver == HDR_VER and size == len(payload)
          and (zlib.crc32(payload) & 0xFFFFFFFF) == crc and sig_ok)
    print('结果        :', '通过' if ok else '失败')
    return 0 if ok else 1


def main() -> int:
    ap = argparse.ArgumentParser(description='生成 STM32 bootloader 升级包（含 HMAC 签名）')
    ap.add_argument('input', type=Path, help='输入文件（.bin 或已有升级包）')
    ap.add_argument('-o', '--output', type=Path, help='输出升级包路径')
    ap.add_argument('--ver', type=int, default=1, help='镜像版本号，默认 1')
    ap.add_argument('--build-id', type=int, default=0, help='构建序号，默认 0')
    ap.add_argument('--kind', choices=['app', 'boot'], default='app',
                    help='包的目标：app 槽（默认）或 boot 运行区')
    ap.add_argument('--key-header', type=Path, default=KEY_HEADER,
                    help='取密钥的 C 头文件（默认 boot/fml/fml_sign_key.h）')
    ap.add_argument('--unsigned', action='store_true',
                    help='不签名（仅调试用；默认固件会拒绝未签名包）')
    ap.add_argument('--dump', action='store_true', help='解析并校验已有升级包')
    ap.add_argument('--allow-vec-mismatch', action='store_true',
                    help='忽略向量表与目标区不符的警告')
    args = ap.parse_args()

    if not args.input.is_file():
        print(f'找不到 {args.input}')
        return 1

    key = None if args.unsigned else load_key(args.key_header)

    if args.dump:
        return parse(args.input, key)

    payload = args.input.read_bytes()
    if not payload:
        print('输入文件为空')
        return 1

    problems = check_target(args.kind, payload)
    if problems and not args.allow_vec_mismatch:
        print('包与目标区不符，拒绝打包：')
        for p in problems:
            print('  -', p)
        print('（确实要打这个包就加 --allow-vec-mismatch）')
        return 1

    out = args.output or args.input.with_name(args.input.stem + '_update.bin')
    hdr = build_header(payload, args.ver, args.build_id, key)
    out.write_bytes(hdr + payload)
    print(f'{args.input.name} ({len(payload)} B) -> {out.name} ({out.stat().st_size} B)')
    print(f'kind={args.kind} img_ver={args.ver} crc32=0x{zlib.crc32(payload) & 0xFFFFFFFF:08X} '
          f'sig={"HMAC-SHA256" if key else "none"}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
