#!/usr/bin/env python3
r"""用 OpenOCD + CMSIS-DAP 把镜像烧到板子上（原 flash.ps1）。

    python boot\scripts\flash.py all               # 整片擦除 + 跳板 + boot A/B + app A/B
    python boot\scripts\flash.py migrate           # B -> 跳板 -> A 的老板迁移顺序
    python boot\scripts\flash.py jumper | boota | bootb | a | b
    python boot\scripts\flash.py all --dry-run     # 只打印将要执行的 OpenOCD 命令

注意 all 会先 `stm32f4x mass_erase 0`（把 boot 一起擦掉），只在整片重刷时用。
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


# ------------------------------------------------------------------ flash

FLASH_MODES = ("all", "migrate", "jumper", "boota", "bootb", "a", "b")


def _assert_jumper(path: Path):
    if not path.is_file():
        fail(f"找不到 {path}，先跑 build.py s0")
    b = path.read_bytes()
    base, size = PART["jumper"]
    if len(b) > size:
        fail(f"跳板 {len(b)} B 超过 S0 的 {size} B")
    msp, reset = struct.unpack_from("<II", b, 0)
    if not (0x20000000 <= msp <= 0x20020000):
        fail(f"跳板 MSP 0x{msp:08X} 不在 SRAM 内。这多半是原型形态（jumper-ram.bin），"
             f"跑 build.py s0 重新生成带向量表的正式版")
    if not (base <= reset < base + size):
        fail(f"跳板 Reset 0x{reset:08X} 不在 S0 内（必须链接在 0x{base:08X}）")


def _assert_boot_pkg(path: Path) -> str:
    """整包（128 B 头 + payload）；返回它属于哪个副本（boot_a/boot_b）。"""
    if not path.is_file():
        fail(f"找不到 {path}，先跑 pack.py -t boot -s a|b")
    raw = path.read_bytes()
    if len(raw) <= HDR_SIZE:
        fail(f"{path} 只有 {len(raw)} B，不是整包（副本必须带头）")
    h = parse_header(raw)
    if h["magic"] != MAGIC:
        fail(f"{path} magic=0x{h['magic']:08X} 不是 0x{MAGIC:08X}，不是 boot 包")
    if HDR_SIZE + h["size"] != len(raw):
        fail(f"包头 size={h['size']} 与文件长度 {len(raw)} 不符（截断或多出尾巴）")
    reset = struct.unpack_from("<I", raw, HDR_SIZE + 4)[0]
    for key in ("boot_a", "boot_b"):
        lo, size = PART[key]
        if lo + IMG_HDR <= reset < lo + size:
            return key
    fail(f"payload 复位向量 0x{reset:08X} 不落在任何 boot 副本内")


def _assert_package_slot(pkg: Path, key: str):
    raw = pkg.read_bytes()
    reset = struct.unpack_from("<I", raw, HDR_SIZE + 4)[0]
    lo, size = PART[key]
    if not (lo + IMG_HDR <= reset < lo + size):
        fail(f"{pkg} 的复位向量 0x{reset:08X} 不在 {key}（0x{lo + IMG_HDR:08X}–0x{lo + size:08X}）内，"
             f"疑似拿错槽的包")


def cmd_flash(args) -> int:
    mode = args.mode
    if mode == "boot":
        fail("-Mode boot 已废弃：boot.bin 现在链接在 0x08004080，烧到 0x08000000 会整体错位 128 B。"
             "只烧副本用 boota / bootb，首次迁移用 migrate。")

    jumper = Path(args.jumper_bin) if args.jumper_bin else BUILD / "boot-s0.bin"
    boot_pkg_leaf = "boot_update_b.bin" if mode == "bootb" else "boot_update_a.bin"
    boot_pkg = Path(args.boot_pkg) if args.boot_pkg else BUILD / boot_pkg_leaf
    boot_pkg_b = BUILD / "boot_update_b.bin"
    want_app = "update.bin" if mode == "a" else "update-b.bin"
    update_bin = Path(args.update_bin) if args.update_bin else RUNTIME_BIN_DIR / want_app

    need_jumper = mode in ("all", "migrate", "jumper")
    need_boot_pkg = mode in ("all", "migrate", "boota", "bootb")
    need_app = mode in ("all", "a", "b")

    if need_jumper:
        _assert_jumper(jumper)
    if need_boot_pkg:
        which = _assert_boot_pkg(boot_pkg)
        if mode == "boota" and which != "boot_a":
            fail(f"{boot_pkg} 里是 {which} 的镜像，不能烧进副本 A")
        if mode == "bootb" and which != "boot_b":
            fail(f"{boot_pkg} 里是 {which} 的镜像，不能烧进副本 B")
        if mode == "migrate":
            if which != "boot_a":
                fail(f"{boot_pkg} 里是 {which} 的镜像，migrate 的第一份必须是副本 A 包")
            if not boot_pkg_b.is_file():
                fail(f"迁移要两份 boot 包（先写 B，中途掉电还有能跑的副本）：缺 {boot_pkg_b}，"
                     f"跑 pack.py -t boot -s b")
            if _assert_boot_pkg(boot_pkg_b) != "boot_b":
                fail(f"{boot_pkg_b} 里不是副本 B 的镜像")
    if need_app:
        if not update_bin.is_file():
            fail(f"找不到 {update_bin}，先用 pack.py -b <app.bin> [-s a|b] 打包")
        _assert_package_slot(update_bin, "slot_a" if mode == "a" else "slot_b")

    j_addr = f"0x{PART['jumper'][0]:08X}"
    a_addr = f"0x{PART['boot_a'][0]:08X}"
    b_addr = f"0x{PART['boot_b'][0]:08X}"
    sa_addr = f"0x{PART['slot_a'][0]:08X}"
    sb_addr = f"0x{PART['slot_b'][0]:08X}"

    lines: list[str] = []
    if mode == "jumper":
        lines += [f"program {{{jumper}}} {j_addr} verify", "reset run"]
    elif mode == "boota":
        lines += [f"program {{{boot_pkg}}} {a_addr} verify", "reset run"]
    elif mode == "bootb":
        lines += [f"program {{{boot_pkg}}} {b_addr} verify", "reset run"]
    elif mode in ("a", "b"):
        addr = sa_addr if mode == "a" else sb_addr
        lines += [f"program {{{update_bin}}} {addr} verify", "reset run"]
    elif mode == "migrate":
        # 顺序 B -> 跳板 -> A：每一步掉电都还有能跑的东西。反过来"先写 A 后写跳板"
        # 会把旧 boot 的 S1-S3 盖掉，此时掉电 S0 的头还在、身体烂了——直接砖。
        lines += ["reset halt",
                  f"program {{{boot_pkg_b}}} {b_addr} verify",
                  f"program {{{jumper}}} {j_addr} verify",
                  f"program {{{boot_pkg}}} {a_addr} verify",
                  "reset run"]
    else:  # all
        lines += ["reset halt", "stm32f4x mass_erase 0",
                  f"program {{{jumper}}} {j_addr} verify",
                  f"program {{{boot_pkg}}} {a_addr} verify",
                  f"program {{{update_bin}}} {sb_addr} verify",
                  "reset run"]

    info(f"[flash] mode={mode}")
    _openocd(lines, args.dry_run, "flash")
    if not args.dry_run:
        info("[flash] ok")
    return 0

def main(argv: "list[str] | None" = None) -> int:
    ap = argparse.ArgumentParser(
        prog="flash.py",
        description="OpenOCD 烧写（跳板 / boot 副本 / app 槽）",
        epilog="例：python boot\\scripts\\flash.py all --dry-run",
    )
    ap.add_argument("mode", nargs="?", default="all", choices=list(FLASH_MODES) + ["boot"])
    ap.add_argument("--jumper-bin")
    ap.add_argument("--boot-pkg")
    ap.add_argument("--update-bin")
    ap.add_argument("--dry-run", action="store_true")
    return cmd_flash(ap.parse_args(argv))


if __name__ == "__main__":
    sys.exit(main())
