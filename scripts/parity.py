#!/usr/bin/env python3
r"""boot 与 runtime 的布局一致性检查（原 check_parity.py）。

    python boot\scripts\parity.py            # 从脚本位置推仓库根
    python boot\scripts\parity.py D:\path\to\repo

锚点放在 common.py 上：PART 表、SD_LBA_DEFAULT 都从那里读回，再和
fml_image.h / fml_panic.h / fml_meta.h / fml_floor.h / fml_bootslot.h 逐项对比。
改分区只改 common.py 一处，这里负责立刻报不一致。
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


# ------------------------------------------------------------------ parity

PANIC_KINDS = ["HARDFAULT", "MEMMANAGE", "BUSFAULT", "USAGEFAULT",
               "ASSERT", "PANIC", "IRQ", "STACK", "HEAP"]


def _parse_defines(path: Path) -> dict:
    out = {}
    text = path.read_text(encoding="utf-8", errors="replace")
    for m in re.finditer(r"^#define\s+([A-Z_][A-Z0-9_]*)\s+([^/\n]+)", text, re.M):
        name, value = m.group(1), m.group(2).strip()
        if "(" in name:
            continue
        out[name] = value.rstrip()
    return out


def _norm(value: str) -> str:
    v = value.strip().rstrip("uUlL")
    try:
        return str(int(v, 0))
    except ValueError:
        return v


def _int(d: dict, key: str) -> int:
    try:
        return int(_norm(d.get(key, "0")), 0)
    except ValueError:
        return 0


def _parse_part_table(text: str) -> dict:
    """从本文件的 PART 表里读回五段分区（单一真源，parity 用它核对头文件与扇区表）。"""
    out = {}
    for m in re.finditer(r'^\s*"(\w+)":\s*\((0x[0-9A-Fa-f]+),\s*(0x[0-9A-Fa-f]+)\),', text, re.M):
        out[m.group(1)] = (int(m.group(2), 0), int(m.group(3), 0))
    return out


def cmd_parity(args) -> int:
    root = Path(args.root).resolve() if args.root else HERE.parents[1]
    bad = 0
    cache: dict[str, dict] = {}

    def defines(rel: str) -> dict:
        if rel not in cache:
            cache[rel] = _parse_defines(root / rel)
        return cache[rel]

    checks = [
        ("panic magic", "boot/fml/fml_panic.h", "FML_PANIC_MAGIC", "runtime/bsl/bsl_panic.h", "BSL_PANIC_MAGIC"),
        ("panic 地址", "boot/fml/fml_panic.h", "FML_PANIC_ADDR", "runtime/bsl/bsl_panic.h", "BSL_PANIC_ADDR"),
        ("panic 记录长度", "boot/fml/fml_panic.h", "FML_PANIC_REC_SIZE", "runtime/bsl/bsl_panic.h", "BSL_PANIC_REC_SIZE"),
        ("panic CRC 覆盖", "boot/fml/fml_panic.h", "FML_PANIC_CRC_SPAN", "runtime/bsl/bsl_panic.h", "BSL_PANIC_CRC_SPAN"),
        ("meta magic", "boot/fml/fml_meta.h", "FML_META_MAGIC", "runtime/bsl/bsl_ota.c", "META_MAGIC"),
        ("meta 副本 0", "boot/fml/fml_meta.h", "FML_META_COPY0", "runtime/bsl/bsl_ota.c", "META_COPY0"),
        ("meta 副本 1", "boot/fml/fml_meta.h", "FML_META_COPY1", "runtime/bsl/bsl_ota.c", "META_COPY1"),
        ("meta 记录长度", "boot/fml/fml_meta.h", "FML_META_REC_SIZE", "runtime/bsl/bsl_ota.c", "META_REC_SIZE"),
    ]
    for label, bfile, bname, rfile, rname in checks:
        bv = defines(bfile).get(bname)
        rv = defines(rfile).get(rname)
        if bv is None or rv is None:
            print(f"[FAIL] {label}: 宏缺失（{bname}={bv} / {rname}={rv}）")
            bad += 1
            continue
        if _norm(bv) != _norm(rv):
            print(f"[FAIL] {label}: boot {bname}={bv} != runtime {rname}={rv}")
            bad += 1

    bd = defines("boot/fml/fml_panic.h")
    rd = defines("runtime/bsl/bsl_panic.h")
    for k in PANIC_KINDS:
        bv, rv = bd.get(f"FML_PANIC_KIND_{k}"), rd.get(f"BSL_PANIC_KIND_{k}")
        if bv is None or rv is None:
            print(f"[FAIL] panic kind {k}: 宏缺失")
            bad += 1
        elif _norm(bv) != _norm(rv):
            print(f"[FAIL] panic kind {k}: boot={bv} runtime={rv}")
            bad += 1

    # EEPROM 四块记录不能互相重叠，且都必须落在 AT24C02 的 256 B 内
    pm, psz = _int(bd, "FML_PANIC_ADDR"), _int(bd, "FML_PANIC_REC_SIZE")
    md = defines("boot/fml/fml_meta.h")
    c0, c1 = _int(md, "FML_META_COPY0"), _int(md, "FML_META_COPY1")
    msz = _int(md, "FML_META_REC_SIZE")
    fd = defines("boot/fml/fml_floor.h")
    faddr, fsz = _int(fd, "FML_FLOOR_ADDR"), _int(fd, "FML_FLOOR_REC_SIZE")
    botd = defines("boot/fml/fml_bootslot.h")
    bs0, bs1 = _int(botd, "FML_BOOTSLOT_COPY0"), _int(botd, "FML_BOOTSLOT_COPY1")
    bsz = _int(botd, "FML_BOOTSLOT_SIZE")

    spans = [(c0, c0 + msz, "meta#0"), (c1, c1 + msz, "meta#1"), (pm, pm + psz, "panic"),
             (faddr, faddr + fsz, "floor"), (bs0, bs0 + bsz, "boot-slot#0"),
             (bs1, bs1 + bsz, "boot-slot#1")]
    for i in range(len(spans)):
        for j in range(i + 1, len(spans)):
            a0, a1, an = spans[i]
            b0, b1, bn = spans[j]
            if a0 < b1 and b0 < a1:
                print(f"[FAIL] 区域重叠：{an} 0x{a0:X}-0x{a1 - 1:X} 与 {bn} 0x{b0:X}-0x{b1 - 1:X}")
                bad += 1
    for start, end, name in spans:
        if end > 256:
            print(f"[FAIL] {name} 越过 AT24C02 容量：结束地址 0x{end:X}")
            bad += 1

    if fsz and _int(fd, "FML_FLOOR_CRC_SPAN") > fsz:
        print("[FAIL] floor: CRC 覆盖范围大于记录长度")
        bad += 1
    if bsz and _int(botd, "FML_BOOTSLOT_CRC_SPAN") > bsz:
        print("[FAIL] boot-slot: CRC 覆盖范围大于记录长度")
        bad += 1
    if bsz and bsz != 12:
        print(f"[FAIL] boot-slot: 记录长度 {bsz} != 12（结构体与 EEPROM 布局会错位）")
        bad += 1
    if bsz and (bs0 % 8) != 0:
        print(f"[FAIL] boot-slot#0 地址 0x{bs0:X} 未按 8 B 页对齐")
        bad += 1
    if bsz and (bs1 % 8) != 0:
        print(f"[FAIL] boot-slot#1 地址 0x{bs1:X} 未按 8 B 页对齐")
        bad += 1

    # 五段分区：头文件与 common.py 的 PART 表必须一致，且首尾相接、扇区表自洽
    im = defines("boot/fml/fml_image.h")
    hdr_size = _int(im, "FML_IMG_HDR_SIZE")
    want = {
        "jumper": (_int(im, "FML_JUMPER_BASE"), _int(im, "FML_JUMPER_SIZE"),
                   "FML_JUMPER_SECTOR_FIRST", "FML_JUMPER_SECTOR_LAST", "跳板"),
        "boot_a": (_int(im, "FML_BOOT_A_BASE"), _int(im, "FML_BOOT_A_SIZE"),
                   "FML_BOOT_A_SECTOR_FIRST", "FML_BOOT_A_SECTOR_LAST", "boot A"),
        "boot_b": (_int(im, "FML_BOOT_B_BASE"), _int(im, "FML_BOOT_B_SIZE"),
                   "FML_BOOT_B_SECTOR_FIRST", "FML_BOOT_B_SECTOR_LAST", "boot B"),
        "slot_a": (_int(im, "FML_SLOT_A_BASE"), _int(im, "FML_SLOT_A_SIZE"),
                   "FML_SLOT_A_SECTOR_FIRST", "FML_SLOT_A_SECTOR_LAST", "A 槽"),
        "slot_b": (_int(im, "FML_SLOT_B_BASE"), _int(im, "FML_SLOT_B_SIZE"),
                   "FML_SLOT_B_SECTOR_FIRST", "FML_SLOT_B_SECTOR_LAST", "B 槽"),
    }
    part = _parse_part_table((HERE / "common.py").read_text(encoding="utf-8", errors="replace"))
    if len(part) != 5:
        print(f"[FAIL] common.py 的 PART 表只读出 {len(part)} 段（应为 5 段）")
        bad += 1
    for key, (base, size, *_rest) in want.items():
        got = part.get(key)
        if got is None:
            print(f"[FAIL] common.py 的 PART 表缺 {key}")
            bad += 1
        elif got != (base, size):
            print(f"[FAIL] {key}：common.py 写的是 0x{got[0]:X}+0x{got[1]:X}，"
                  f"fml_image.h 是 0x{base:X}+0x{size:X}")
            bad += 1

    chain = [("跳板", *want["jumper"][:2]), ("boot A", *want["boot_a"][:2]),
             ("boot B", *want["boot_b"][:2]), ("A 槽", *want["slot_a"][:2]),
             ("B 槽", *want["slot_b"][:2])]
    if want["jumper"][0] != 0x08000000:
        print(f"[FAIL] 分区：跳板必须从 0x08000000 起（复位向量所在），实际 0x{want['jumper'][0]:X}")
        bad += 1
    for (n0, a0, s0), (n1, a1, _s1) in zip(chain, chain[1:]):
        if a0 + s0 != a1:
            print(f"[FAIL] 分区：{n0} 0x{a0:X}+0x{s0:X} 与 {n1} 0x{a1:X} 之间有空隙或重叠")
            bad += 1
    if want["slot_b"][0] + want["slot_b"][1] > 0x08100000:
        print("[FAIL] 分区：B 槽越过 1 MB Flash 末尾")
        bad += 1
    if want["boot_a"][1] != 0x0000C000:
        print(f"[FAIL] 分区：boot A 必须正好 48 KB（S1-S3 独占），实际 0x{want['boot_a'][1]:X}")
        bad += 1
    if want["boot_b"][1] != 0x00010000:
        print(f"[FAIL] 分区：boot B 必须正好 64 KB（S4 独占），实际 0x{want['boot_b'][1]:X}")
        bad += 1
    for _base, size, _fk, _lk, label in want.values():
        if size <= hdr_size:
            print(f"[FAIL] 分区：{label} 大小 0x{size:X} 装不下 {hdr_size} B 镜像头")
            bad += 1

    def _f4_sec_size(idx: int) -> int:
        if idx <= 3:
            return 0x4000
        if idx == 4:
            return 0x10000
        return 0x20000

    for key, (base, size, first_key, last_key, label) in want.items():
        f, l = _int(im, first_key), _int(im, last_key)
        span = sum(_f4_sec_size(i) for i in range(f, l + 1))
        if span != size:
            print(f"[FAIL] 分区：{label} 扇区 S{f}-S{l} 合计 0x{span:X} 与声明的大小 0x{size:X} 不一致")
            bad += 1
        start = 0x08000000 + sum(_f4_sec_size(i) for i in range(0, f))
        if start != base:
            print(f"[FAIL] 分区：{label} 起始扇区 S{f} 的地址 0x{start:X} 与声明基址 0x{base:X} 不一致")
            bad += 1

    lds = root / "boot/hal/stm32f429.ld"
    if not lds.is_file():
        print("[FAIL] 缺少共用链接脚本 hal/stm32f429.ld")
        bad += 1
    elif not re.search(r"ORIGIN\s*=\s*__FLASH_ORIGIN\s*,\s*LENGTH\s*=\s*__FLASH_LEN",
                       lds.read_text(encoding="utf-8", errors="replace")):
        print("[FAIL] hal/stm32f429.ld 的 FLASH 不是 ORIGIN=__FLASH_ORIGIN / LENGTH=__FLASH_LEN")
        bad += 1

    # 镜像头：本文件的常量与 fml_image.h 同值（打包端与固件端靠这两个数对齐）
    if hdr_size != IMG_HDR or IMG_HDR != HDR_SIZE:
        print(f"[FAIL] 镜像头长度不一致：fml_image.h={hdr_size} / common.py IMG_HDR={IMG_HDR} / HDR_SIZE={HDR_SIZE}")
        bad += 1
    if SIG_OFF != 32:
        print(f"[FAIL] common.py 的 SIG_OFF={SIG_OFF}，与 fml_image_hdr_t 的 sig@32 不一致")
        bad += 1

    # SD 裸块落点：三处同源 —— defconfig（真源）/ 头文件 #ifndef 默认 / 本脚本的默认值
    defcfg = root / "boot/project/boot_defconfig"
    sd_hdr = root / "boot/fml/fml_sdupdate.h"
    cfg_lba = None
    if not defcfg.is_file():
        print("[FAIL] 缺少 boot/project/boot_defconfig（功能宏真源）")
        bad += 1
    else:
        m = re.search(r"^FML_SD_PKG_LBA=(\d+)\s*$", defcfg.read_text(encoding="utf-8", errors="replace"), re.M)
        if not m:
            print("[FAIL] boot_defconfig 里没有 FML_SD_PKG_LBA")
            bad += 1
        else:
            cfg_lba = int(m.group(1))
    if sd_hdr.is_file():
        hm = re.search(r"#ifndef\s+FML_SD_PKG_LBA\s*\n\s*#define\s+FML_SD_PKG_LBA\s+(\d+)",
                       sd_hdr.read_text(encoding="utf-8", errors="replace"))
        if not hm:
            print("[FAIL] fml_sdupdate.h 的 FML_SD_PKG_LBA 没写成 #ifndef 默认值形式")
            bad += 1
        elif cfg_lba is not None and int(hm.group(1)) != cfg_lba:
            print(f"[FAIL] SD 落点：boot_defconfig={cfg_lba} 与 fml_sdupdate.h 的默认 {hm.group(1)} 不一致"
                  f"（host 单测会用头里的默认值）")
            bad += 1
    else:
        print("[FAIL] 缺少 fml/fml_sdupdate.h")
        bad += 1
    if SD_LBA_DEFAULT != 0:
        print(f"[FAIL] common.py 的 SD_LBA_DEFAULT={SD_LBA_DEFAULT}，应为 0（从 defconfig 读取）")
        bad += 1

    if bad:
        print(f"parity: {bad} 项不一致")
        return 1
    print("parity: ok（panic / OTA 元数据 / floor / boot 槽记录布局一致，区域不重叠，"
          "跳板-bootA-bootB-A槽-B槽 首尾相接，PART 表与 fml_image.h 同值，SD 落点三处同源）")
    return 0

def main(argv: "list[str] | None" = None) -> int:
    ap = argparse.ArgumentParser(
        prog="parity.py",
        description="boot/runtime 布局一致性检查",
        epilog="例：python boot\\scripts\\parity.py",
    )
    ap.add_argument("root", nargs="?", help="仓库根（默认按本文件位置推）")
    return cmd_parity(ap.parse_args(argv))


if __name__ == "__main__":
    sys.exit(main())
