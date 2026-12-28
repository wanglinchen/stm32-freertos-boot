#!/usr/bin/env python3
r"""打升级包 / 校验升级包（原 pack.ps1 + mkupdate.py）。

    python boot\scripts\pack.py -t boot -s a -v 23              # boot 副本 A 的升级包
    python boot\scripts\pack.py -t app -s b -b <runtime-b.bin>  # app B 槽包
    python boot\scripts\pack.py dump build\boot_update_a.bin    # 解析并校验已有包

包头 128 B：magic/size/crc32/version/... 与 HMAC-SHA256 签名（密钥取自
boot/fml/fml_sign_key.h，不存第二份）。打包后会立刻自检一遍再落盘。
"""

from __future__ import annotations

import argparse
import ctypes
import hashlib
import hmac
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import zlib
from pathlib import Path

# 公共层：路径/五段分区/镜像头/签名/串口/OpenOCD 都在 common.py
from common import *  # noqa: F403,F401

# ------------------------------------------------------------------ 实现


def dump_package(path: Path, key: "bytes | None") -> int:
    """解析 + 校验已有升级包（等同原 mkupdate.py --dump）。"""
    raw = path.read_bytes()
    h = parse_header(raw)
    payload = raw[HDR_SIZE:]
    bad = 0

    def ok(label, cond, detail=""):
        nonlocal bad
        if not cond:
            bad += 1
        print(f"{label:<24}: {detail}{'OK' if cond else 'FAIL'}")

    ok("magic", h["magic"] == MAGIC, f"0x{h['magic']:08X} ")
    ok("hdr_ver", h["hdr_ver"] == HDR_VER, f"{h['hdr_ver']} ")
    print(f"{'img_ver':<24}: {h['img_ver']}")
    ok("size", h["size"] == len(payload), f"{h['size']} (实际 {len(payload)}) ")
    calc = zlib.crc32(payload) & 0xFFFFFFFF
    ok("crc32", h["crc32"] == calc, f"0x{h['crc32']:08X} (重算 0x{calc:08X}) ")
    print(f"{'entry_off':<24}: {h['entry_off']}")
    print(f"{'build_id':<24}: {h['build_id']}")
    print(f"{'sig_alg':<24}: {h['sig_alg']} ({'HMAC-SHA256' if h['sig_alg'] == SIG_ALG_HMAC else 'none'})")
    if h["sig_alg"] == SIG_ALG_HMAC:
        if key is None:
            ok("sig", False, "(没有密钥，跳过) ")
        else:
            ok("sig", compute_sig(key, raw[:HDR_SIZE], payload) == h["sig"], "")
    else:
        print(f"{'sig':<24}: (未签名)")
    print(f"{'结果':<20}: {'通过' if not bad else f'{bad} 项失败'}")
    return 0 if not bad else 1


def check_target_region(kind: str, payload: bytes) -> list[str]:
    """包的复位向量必须落在目标区内：拦下"A 槽 bin 打成 B 槽包 / app 打进 boot 区"。"""
    notes: list[str] = []
    if len(payload) < 8:
        return ["payload 不足 8 B，读不到向量表"]
    msp, reset = struct.unpack_from("<II", payload, 0)
    if not (0x20000000 <= msp <= 0x20020000):
        notes.append(f"MSP 0x{msp:08X} 不在 SRAM 范围")
    lo, alen = PART["boot_a"]
    lo2, blen = PART["boot_b"]
    if kind == "boot":
        if not ((lo + IMG_HDR <= reset < lo + alen) or (lo2 + IMG_HDR <= reset < lo2 + blen)):
            notes.append(f"Reset 0x{reset:08X} 不在任何 boot 副本内 "
                         f"(A 0x{lo + IMG_HDR:08X}-0x{lo + alen:08X}, "
                         f"B 0x{lo2 + IMG_HDR:08X}-0x{lo2 + blen:08X})")
    else:
        alo, asz = PART["slot_a"]
        blo, bsz = PART["slot_b"]
        if not ((alo + IMG_HDR <= reset < alo + asz) or (blo + IMG_HDR <= reset < blo + bsz)):
            notes.append(f"Reset 0x{reset:08X} 不在 A/B 槽范围 "
                         f"(A 0x{alo + IMG_HDR:08X}-0x{alo + asz:08X}, "
                         f"B 0x{blo + IMG_HDR:08X}-0x{blo + bsz:08X})")
    return notes


# ------------------------------------------------------------------ pack / dump


# 每个目标槽/副本的默认输入 bin 与默认输出包名。A 槽镜像必须链接在 0x08020000、
# B 槽在 0x08080000；副本 A 的 payload 在 0x08004080、副本 B 在 0x08010080。
PACK_TARGETS = {
    ("app", "a"): dict(part="slot_a", bin="runtime.bin", out="update.bin", card="RUNTIME.BIN", label="槽 A"),
    ("app", "b"): dict(part="slot_b", bin="runtime-b.bin", out="update-b.bin", card="RUNTIME.BIN", label="槽 B"),
    ("boot", "a"): dict(part="boot_a", bin="boot-a.bin", out="boot_update_a.bin", card="BOOT.BIN", label="boot 副本 A"),
    ("boot", "b"): dict(part="boot_b", bin="boot-b.bin", out="boot_update_b.bin", card="BOOT.BIN", label="boot 副本 B"),
}


def cmd_pack(args) -> int:
    target, slot = args.target, args.slot
    spec = PACK_TARGETS[(target, slot)]
    base, size = PART[spec["part"]]

    bin_path = Path(args.bin) if args.bin else (
        BUILD / spec["bin"] if target == "boot" else RUNTIME_BIN_DIR / spec["bin"]
    )
    if not bin_path.is_file():
        hint = (f"先跑 build.py {slot}" if target == "boot"
                else f"先跑 runtime\\scripts\\build.py build -s {slot}，或用 -b 指定")
        fail(f"默认输入不存在：{bin_path}（{hint}）")
    bin_path = bin_path.resolve()

    # 复位向量必须落在目标区内，拦下"A 槽 bin 打进 B 槽 / app 打进 boot 区"
    head = bin_path.read_bytes()[:8]
    sp, reset = struct.unpack_from("<II", head, 0)
    lo, hi = base + IMG_HDR, base + size
    if not (lo <= reset < hi):
        fail(f"复位向量 0x{reset:08X} 不在{spec['label']}（0x{lo:08X}–0x{hi:08X}）内，疑似打错目标的镜像")
    info(f"[pack] {spec['label']}: reset=0x{reset:08X} sp=0x{sp:08X} 校验通过")

    if args.out:
        out = Path(args.out)
        if not out.is_absolute():
            out = (Path.cwd() / out)
    elif target == "boot":
        out = BUILD / spec["out"]
        BUILD.mkdir(parents=True, exist_ok=True)
    else:
        if not RUNTIME_BIN_DIR.is_dir():
            fail(f"找不到 {RUNTIME_BIN_DIR}（先构建 runtime，或用 -o 指定输出）")
        out = RUNTIME_BIN_DIR / spec["out"]

    # 硬约束：boot\build 只放 boot 自己的产物；app 包哪怕 -o 显式指进来也拒绝。
    out = out.resolve()
    if target != "boot" and str(out).lower().startswith(str(BUILD.resolve()).lower() + os.sep):
        fail(f"拒绝把 app 包写进 boot\\build（{out}）：那个目录只放 boot 自己的产物，请换 -o")

    build_id = args.build_id or int(time.time())
    key = None if args.unsigned else load_sign_key()
    payload = bin_path.read_bytes()
    problems = check_target_region(target, payload)
    if problems and not args.allow_vec_mismatch:
        print("包与目标区不符，拒绝打包：", file=sys.stderr)
        for p in problems:
            print("  -", p, file=sys.stderr)
        fail("确实要打这个包就加 --allow-vec-mismatch")

    out.write_bytes(build_header(payload, args.ver, build_id, key) + payload)
    info(f"{bin_path.name} ({len(payload)} B) -> {out.name} ({out.stat().st_size} B)")
    info(f"kind={target} img_ver={args.ver} crc32=0x{zlib.crc32(payload) & 0xFFFFFFFF:08X} "
         f"sig={'HMAC-SHA256' if key else 'none'}")

    info("[pack] 校验（含验签）:")
    if dump_package(out, key) != 0:
        fail("打包结果自检失败")

    if target == "boot":
        info(f"[pack] 输出 {out}（副本 {slot.upper()}）")
        info("[pack] 串口升级: transfer.py ota COM5 -t boot（写非活动副本）")
        info(f"[pack] 卡上升级: 改名 {spec['card']} 拷到 FAT32 卡根目录，板上敲 sdupdate boot")
        info("[pack]   板上会自动按包内 Reset 选副本；若它正好是当前运行的副本会被拒绝，那就换另一份")
    else:
        info(f"[pack] 输出 {out} ；写入槽 {slot.upper()} : flash.py {slot}")
        info(f"[pack] 卡上文件名: {spec['card']}（拷到 FAT32 卡根目录，板上敲 sdupdate {slot}）")

    if args.to_card:
        drive = args.to_card.rstrip("\\/")
        if re.fullmatch(r"[A-Za-z]:", drive):
            drive += "\\"
        dst_root = Path(drive)
        if not dst_root.exists():
            fail(f"找不到盘符：{args.to_card}（先确认卡已挂载，如 E:\\）")
        dest = dst_root / spec["card"]
        shutil.copyfile(out, dest)
        info(f"[pack] 已拷到 {dest}（{dest.stat().st_size} B）——拔卡插板，复位后敲 sd 确认")
    return 0


def cmd_dump(args) -> int:
    pkg = require(Path(args.package), "先跑 pack.py")
    key = None if args.unsigned else load_sign_key()
    return dump_package(pkg, key)

def main(argv: "list[str] | None" = None) -> int:
    argv = list(sys.argv[1:] if argv is None else argv)
    if argv and argv[0] == "dump":
        ap = argparse.ArgumentParser(prog="pack.py dump", description="解析并校验一个升级包")
        ap.add_argument("package")
        ap.add_argument("--unsigned", action="store_true", help="不校验签名")
        return cmd_dump(ap.parse_args(argv[1:]))

    ap = argparse.ArgumentParser(
        prog="pack.py",
        description="打升级包（128 B 头 + HMAC-SHA256）",
        epilog="例：python boot\\scripts\\pack.py -t boot -s a -v 23",
    )
    ap.add_argument("-b", "--bin", help="输入 bin（默认按 -t/-s 取标准路径）")
    ap.add_argument("-o", "--out", help="输出包路径")
    ap.add_argument("-s", "--slot", default="a", choices=["a", "b"])
    ap.add_argument("-t", "--target", default="app", choices=["app", "boot"])
    ap.add_argument("-v", "--ver", type=int, default=1, help="镜像版本号（默认 1）")
    ap.add_argument("--build-id", type=int, default=0, help="构建序号（默认取当前时间）")
    ap.add_argument("--to-card", help="打包后直接拷到 <盘符> 根目录（如 E:\\）")
    ap.add_argument("--unsigned", action="store_true", help="不签名（仅调试；固件会拒绝）")
    ap.add_argument("--allow-vec-mismatch", action="store_true", help="忽略向量表与目标区不符")
    return cmd_pack(ap.parse_args(argv))


if __name__ == "__main__":
    sys.exit(main())
