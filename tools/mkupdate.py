#!/usr/bin/env python3
"""把 app 的 .bin 打包成 bootloader 能识别的升级包（128 字节头 + payload）。

头格式（小端）与 boot/fml/fml_image.h 的 fml_image_hdr_t 一致：
    magic       u32   0x544F4F42 ('BOOT')
    hdr_ver     u16   1
    img_ver     u16   镜像版本
    size        u32   payload 字节数
    crc32       u32   payload 的 zlib CRC32
    entry_off   u32   入口相对 payload 偏移（正常 0）
    build_id    u32   构建序号/时间戳，仅追溯
    reserved    26*u32

用法：
    python mkupdate.py app.bin -o update.bin --ver 3
    python mkupdate.py update.bin --dump        # 解析并校验已有升级包
"""
import argparse
import struct
import sys
import zlib
from pathlib import Path

MAGIC = 0x544F4F42
HDR_VER = 1
HDR_SIZE = 0x80


def build_header(payload: bytes, img_ver: int, build_id: int) -> bytes:
    body = struct.pack(
        '<IHHIIII',
        MAGIC,
        HDR_VER,
        img_ver & 0xFFFF,
        len(payload),
        zlib.crc32(payload) & 0xFFFFFFFF,
        0,
        build_id & 0xFFFFFFFF,
    )
    return body + b'\x00' * (HDR_SIZE - len(body))


def parse(path: Path) -> int:
    raw = path.read_bytes()
    if len(raw) < HDR_SIZE:
        print('文件比头部还短，不是合法升级包')
        return 1
    magic, hdr_ver, img_ver, size, crc, entry_off, build_id = struct.unpack('<IHHIIII', raw[:24])
    payload = raw[HDR_SIZE:]
    print(f'magic      : 0x{magic:08X} {"OK" if magic == MAGIC else "不一致"}')
    print(f'hdr_ver    : {hdr_ver}')
    print(f'img_ver    : {img_ver}')
    print(f'size       : {size} (实际 {len(payload)})')
    print(f'crc32      : 0x{crc:08X} (重算 0x{zlib.crc32(payload) & 0xFFFFFFFF:08X})')
    print(f'entry_off  : {entry_off}')
    print(f'build_id   : {build_id}')
    ok = magic == MAGIC and hdr_ver == HDR_VER and size == len(payload) and \
        (zlib.crc32(payload) & 0xFFFFFFFF) == crc
    print('结果        :', '通过' if ok else '失败')
    return 0 if ok else 1


def main() -> int:
    ap = argparse.ArgumentParser(description='生成 STM32 bootloader 升级包')
    ap.add_argument('input', type=Path, help='输入文件（.bin 或已有升级包）')
    ap.add_argument('-o', '--output', type=Path, help='输出升级包路径')
    ap.add_argument('--ver', type=int, default=1, help='镜像版本号，默认 1')
    ap.add_argument('--build-id', type=int, default=0, help='构建序号，默认 0')
    ap.add_argument('--dump', action='store_true', help='解析并校验已有升级包')
    args = ap.parse_args()

    if not args.input.is_file():
        print(f'找不到 {args.input}')
        return 1
    if args.dump:
        return parse(args.input)

    payload = args.input.read_bytes()
    if not payload:
        print('输入文件为空')
        return 1
    out = args.output or args.input.with_name(args.input.stem + '_update.bin')
    out.write_bytes(build_header(payload, args.ver, args.build_id) + payload)
    print(f'{args.input.name} ({len(payload)} B) -> {out.name} ({out.stat().st_size} B)')
    print(f'img_ver={args.ver} crc32=0x{zlib.crc32(payload) & 0xFFFFFFFF:08X}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
