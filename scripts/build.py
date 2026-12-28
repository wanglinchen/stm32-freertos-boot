#!/usr/bin/env python3
r"""编译 boot：副本 A / 副本 B / 两者 / S0 跳板（原 build.ps1）。

    python boot\scripts\build.py            # 副本 A 与 B
    python boot\scripts\build.py b          # 只编副本 B
    python boot\scripts\build.py s0         # 只编 S0 跳板（裸向量表，首 8 字节 = MSP + Reset）

产物只写 boot\build\：boot-a.bin / boot-b.bin / boot-s0.bin 及其 elf/hex/map；
app 包一律留在 runtime 的 build 目录。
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


# ------------------------------------------------------------------ build

SOURCES = [
    "apl/boot_main.c", "apl/boot_ind.c", "apl/boot_log.c", "apl/boot_update.c",
    "apl/boot_recovery.c", "apl/boot_cli.c",
    "bsl/bsl_board.c", "bsl/bsl_led.c", "bsl/bsl_time.c", "bsl/bsl_uart.c",
    "bsl/bsl_flash.c", "bsl/bsl_buzzer.c", "bsl/bsl_reset.c", "bsl/bsl_wdt.c",
    "bsl/bsl_eeprom.c", "bsl/bsl_pvd.c", "bsl/bsl_sd.c", "bsl/bsl_usb.c",
    "fml/fml_panic.c", "fml/fml_recov.c", "fml/fml_image.c", "fml/fml_meta.c",
    "fml/fml_ota.c", "fml/fml_ymodem.c", "fml/fml_jump.c", "fml/fml_sha256.c",
    "fml/fml_sign.c", "fml/fml_floor.c", "fml/fml_bootota.c", "fml/fml_bootslot.c",
    "fml/fml_sdupdate.c", "fml/fml_fat32.c",
    "hal/startup_stm32f429xx.s",
]

LD_SCRIPT = BOOT / "hal" / "stm32f429.ld"


def resolve_tool(name: str) -> str:
    found = shutil.which(name)
    if found:
        return found
    local = Path(TOOLCHAIN_DIR) / f"{name}.exe"
    if local.is_file():
        return str(local)
    fail(f"找不到 {name}，请把 arm-none-eabi 工具链加进 PATH 或改 common.py 里的 TOOLCHAIN_DIR")


def _cflags(defs: "list[str]") -> list[str]:
    return [
        "-mcpu=cortex-m4", "-mthumb", "-mfloat-abi=soft",
        "-std=c11", "-Os", "-g3", "-Wall", "-Wextra",
        "-ffunction-sections", "-fdata-sections",
        f"-I{BOOT / 'apl'}", f"-I{BOOT / 'bsl'}", f"-I{BOOT / 'fml'}", f"-I{BOOT / 'hal'}",
    ] + defs


LDFLAGS = [
    "-mcpu=cortex-m4", "-mthumb", "-mfloat-abi=soft",
    "-nostartfiles", "-Wl,--gc-sections",
    "-specs=nano.specs", "-specs=nosys.specs",
    "-Wl,--no-warn-rwx-segments",
]


def build_copy(copy: str, defs: "list[str]") -> Path:
    """按各自的基址链一遍：A 在 0x08004080、B 在 0x08010080（向量表里全是绝对地址）。"""
    key = f"boot_{copy}"
    base, size = PART[key]
    origin = base + IMG_HDR
    max_len = size - IMG_HDR
    elf = BUILD / f"boot-{copy}.elf"
    bin_ = BUILD / f"boot-{copy}.bin"
    mapf = BUILD / f"boot-{copy}.map"

    gcc = resolve_tool("arm-none-eabi-gcc")
    info(f"[build] compiling {len(SOURCES)} sources for copy {copy} ...")
    rc = run([gcc, *_cflags(defs), *[str(BOOT / s) for s in SOURCES], *LDFLAGS,
              f"-Wl,--defsym,__FLASH_ORIGIN=0x{origin:08X}",
              f"-Wl,--defsym,__FLASH_LEN={max_len}",
              f"-T{LD_SCRIPT}", f"-Wl,-Map={mapf}", "-o", str(elf)], quiet=True)
    if rc != 0:
        fail(f"编译失败（copy {copy}, exit {rc}）")

    objcopy = resolve_tool("arm-none-eabi-objcopy")
    run([objcopy, "-O", "binary", str(elf), str(bin_)], quiet=True)
    run([objcopy, "-O", "ihex", str(elf), str(BUILD / f"boot-{copy}.hex")], quiet=True)
    run([resolve_tool("arm-none-eabi-size"), str(elf)], quiet=False)

    n = bin_.stat().st_size
    info(f"[build] boot-{copy}.bin = {n} bytes / {max_len} B 上限（{n / max_len * 100:.1f}%，副本 {copy.upper()}）")
    if n > max_len:
        fail(f"boot-{copy}.bin 超过副本容量，收包会被判 TOOBIG")
    return bin_


def build_s0() -> Path:
    """跳板：不 include boot 任何头/源，裸寄存器 + 单独链接，入口 reset_handler。"""
    elf = BUILD / "boot-s0.elf"
    bin_ = BUILD / "boot-s0.bin"
    mapf = BUILD / "boot-s0.map"
    gcc = resolve_tool("arm-none-eabi-gcc")
    base, size = PART["jumper"]
    cflags = [
        "-mcpu=cortex-m4", "-mthumb", "-mfloat-abi=soft",
        "-std=c11", "-Os", "-g3", "-Wall", "-Wextra", "-Werror",
        "-ffreestanding", "-fno-builtin", "-fno-common",
        "-ffunction-sections", "-fdata-sections",
        "-DJUMPER_PROTO=0", "-DJUMPER_JUMP=1",
    ]
    info("[build] compiling S0 (jumper) ...")
    rc = run([gcc, *cflags, str(BOOT / "apl" / "main.c"),
              "-nostdlib", "-nostartfiles", "-Wl,--gc-sections", "-Wl,--no-warn-rwx-segments",
              f"-Wl,--defsym,__FLASH_ORIGIN=0x{base:08X}", f"-Wl,--defsym,__FLASH_LEN={size}",
              "-Wl,-e,reset_handler", f"-T{LD_SCRIPT}", f"-Wl,-Map={mapf}",
              "-lgcc", "-o", str(elf)], quiet=True)
    if rc != 0:
        fail(f"编译失败（S0, exit {rc}）")
    run([resolve_tool("arm-none-eabi-objcopy"), "-O", "binary", str(elf), str(bin_)], quiet=True)
    run([resolve_tool("arm-none-eabi-size"), str(elf)])

    b = bin_.read_bytes()
    msp, reset = struct.unpack_from("<II", b, 0)
    if not (0x20000000 <= msp <= 0x20020000):
        fail(f"S0 首字 0x{msp:08X} 不是 SRAM 栈顶——向量表没放进来（查 .isr_vector 段）")
    if not (base <= reset < base + size) or (reset & 1) == 0:
        fail(f"S0 Reset 0x{reset:08X} 不在 S0 内或不是 Thumb 地址")
    info(f"[build] boot-s0.bin = {len(b)} bytes（S0 {size} B 的 {len(b) / size * 100:.1f}%），"
         f"向量表 ok: MSP=0x{msp:08X} Reset=0x{reset:08X}")
    return bin_


def check_stale_packages(built: "dict[str, Path]"):
    """build 里的 boot 升级包如果是上一轮打的，会静默刷回旧固件——这里对一下。"""
    for copy, bin_path in built.items():
        pkg = BUILD / f"boot_update_{copy}.bin"
        if not pkg.is_file():
            continue
        raw = pkg.read_bytes()
        h = parse_header(raw)
        payload = raw[HDR_SIZE:]
        cur = bin_path.read_bytes()
        pl_crc = zlib.crc32(payload) & 0xFFFFFFFF
        cur_crc = zlib.crc32(cur) & 0xFFFFFFFF
        if h["crc32"] != pl_crc:
            print(f"[build] ERROR: build/{pkg.name} 自身损坏")
            print(f"        包头 crc=0x{h['crc32']:08X}，payload 实测 0x{pl_crc:08X}"
                  f"（重打：pack.py -t boot -s {copy}）")
        elif h["size"] != len(cur) or h["crc32"] != cur_crc:
            print(f"[build] WARN: build/{pkg.name} 已过期")
            print(f"        包内 v{h['img_ver']} size={h['size']} crc=0x{h['crc32']:08X}，"
                  f"当前 boot-{copy}.bin size={len(cur)} crc=0x{cur_crc:08X}"
                  f" -> 重打：pack.py -t boot -s {copy} -v <n>")
        else:
            print(f"[build] 升级包 {pkg.name} 与 boot-{copy}.bin 一致（v{h['img_ver']}, crc=0x{h['crc32']:08X}）")


def cmd_build(args) -> int:
    BUILD.mkdir(parents=True, exist_ok=True)
    cfg = read_defconfig()
    defs = [f"-D{k}={v}" for k, v in cfg.items()]
    info(f"[build] defconfig: project/boot_defconfig（{len(cfg)} 项）" + " ".join(f"{k}={v}" for k, v in cfg.items()))
    require(LD_SCRIPT, "三份镜像共用的链接脚本")

    built: dict[str, Path] = {}
    if args.slot in ("a", "both"):
        built["a"] = build_copy("a", defs)
    if args.slot in ("b", "both"):
        built["b"] = build_copy("b", defs)
    if args.slot == "s0":
        build_s0()
        info(f"[build] ok -> {BUILD / 'boot-s0.elf'}")
        return 0

    info(f"[build] ok -> {BUILD / 'boot-a.elf'} / {BUILD / 'boot-b.elf'}")
    check_stale_packages(built)
    return 0

def main(argv: "list[str] | None" = None) -> int:
    ap = argparse.ArgumentParser(
        prog="build.py",
        description="编译 boot 副本 A/B 或 S0 跳板",
        epilog="例：python boot\\scripts\\build.py both",
    )
    ap.add_argument("slot", nargs="?", default="both", choices=["a", "b", "both", "s0"])
    return cmd_build(ap.parse_args(argv))


if __name__ == "__main__":
    sys.exit(main())
