#!/usr/bin/env python3
r"""boot 工具的公共层：路径、五段分区、镜像头/签名、defconfig、串口、OpenOCD 调用。

这里是唯一一份真源：PART 表、IMG_HDR、SIG_OFF、DEFCONFIG_KEYS、签名密钥读取、
Win32 串口、OpenOCD 命令行拼装都在本文件里，其余功能脚本从这里取用。

    common.py     公共层（不被单独调用）
    build.py      编译 boot 副本 A/B 与 S0 跳板
    pack.py       打升级包 / 校验升级包
    flash.py      OpenOCD 烧写
    transfer.py   下发通道：YMODEM 串口 / SD 裸块
    secure.py     选项字节：WRP 写保护 / RDP 产线收尾
    parity.py     boot 与 runtime 的布局一致性检查

约定：本层不写 Flash、不写磁盘、不动选项字节，只有纯计算与命令行拼装。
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

# ------------------------------------------------------------------ 实现
HERE = Path(__file__).resolve().parent          # boot/scripts
BOOT = HERE.parent                              # boot
REPO = BOOT.parent                              # 仓库根（boot 与 runtime 的父目录）
BUILD = BOOT / "build"

IMG_HDR = 0x80                                  # 129 -> 128 字节镜像头，payload 从 +0x80 起
MAGIC = 0x544F4F42                              # 'BOOT' 小端
HDR_VER = 2
HDR_SIZE = 0x80
SIG_ALG_NONE = 0
SIG_ALG_HMAC = 1
SIG_LEN = 32
SIG_OFF = 32                                    # sig 在头里的偏移
SIG_END = SIG_OFF + SIG_LEN
KEY_HEADER = BOOT / "fml" / "fml_sign_key.h"

# 五段 Flash 分区（唯一真源；链接脚本的 --defsym、pack 的向量校验、flash 的落点、
# check_parity 的断言全从这里派生）。基址与大小必须与 fml/fml_image.h 一致。
PART = {
    "jumper": (0x08000000, 0x00004000),   # S0      跳板，永不擦（WRP 冻结）
    "boot_a": (0x08004000, 0x0000C000),   # S1-S3   boot 副本 A（48 KB）
    "boot_b": (0x08010000, 0x00010000),   # S4      boot 副本 B（64 KB）
    "slot_a": (0x08020000, 0x00060000),   # S5-S7   app 槽 A（384 KB）
    "slot_b": (0x08080000, 0x00080000),   # S8-S11  app 槽 B（512 KB）
}

# SD 卡裸块落点默认值：0 = 取 project/boot_defconfig 的 FML_SD_PKG_LBA（单一真源），
# check_parity 会断言它必须为 0。显式给非 0 且与 defconfig 不同就直接拒绝。
SD_LBA_DEFAULT = 0

OPENOCD = os.environ.get("OPENOCD_BIN") or r"D:\ExPrograms\DevelopTool\Openocd\bin\openocd.exe"
OCD_SCRIPTS = os.environ.get("OPENOCD_SCRIPTS") or r"D:\ExPrograms\DevelopTool\Openocd\openocd\scripts"
TOOLCHAIN_DIR = r"D:\ExPrograms\DevelopTool\gcc-arm\bin"

# runtime 的产物目录（app 槽包的来源 bin 固定在这里，与 runtime 构建输出一致）
RUNTIME_BIN_DIR = REPO / "runtime" / "build" / "userdebug" / "objects" / "target" / "bin"

BLOCK = 512

# 功能宏白名单：project/boot_defconfig 里的每一项都必须在这里有说明，
# 头文件那边一律写成 #ifndef 默认值，所以 defconfig 是唯一入口。
DEFCONFIG_KEYS = {
    "BSL_LED_ACTIVE_HIGH": "LED 极性：0 低电平点亮 / 1 高电平点亮",
    "BSL_BUZZER_ACTIVE_HIGH": "蜂鸣器极性：1 = 高电平鸣叫",
    "BSL_LOG_BAUD": "控制台/日志口（USART1）波特率",
    "BSL_UP_BAUD": "升级数据口（USART3）波特率",
    "BSL_BUZZER_ALARM_MAX_MS": "故障报警最长鸣叫时间（ms），不得长鸣",
    "FML_TRY_MAX": "同一槽允许的连续启动尝试次数",
    "FML_RECOV_MAX": "连续进恢复模式上限，到了不再自动复位",
    "FML_YMD_DATA_MAX": "YMODEM 数据段长度（1024 = 1K 包）",
    "FML_YMD_RETRY_MAX": "YMODEM 单块重传上限",
    "FML_SD_PKG_LBA": "SD 卡升级包裸块起始 LBA（512 B/块）",
    "FML_SIGN_REQUIRE": "1 = 必须验 HMAC-SHA256 签名",
}


# ------------------------------------------------------------------ 输出小工具

def fail(msg: str, code: int = 1):
    print(f"ERROR: {msg}", file=sys.stderr)
    sys.exit(code)


def info(msg: str):
    print(msg)


def warn(msg: str):
    print(f"WARN: {msg}")


def require(path: Path, hint: str = "") -> Path:
    if not path.is_file():
        fail(f"找不到 {path}{('：' + hint) if hint else ''}")
    return path


def run(cmd: list[str], quiet: bool = False) -> int:
    """跑一条外部命令；返回退出码（不抛异常，调用方各自判断）。"""
    if not quiet:
        info("  $ " + " ".join(cmd))
    try:
        return subprocess.run(cmd).returncode
    except FileNotFoundError:
        fail(f"命令不存在：{cmd[0]}")


# ------------------------------------------------------------------ 功能宏配置

def read_defconfig() -> "dict[str, str]":
    """读 project/boot_defconfig 并做三重校验：格式、白名单、缺项。

    三项任一不合规都直接停：拼错的宏名会让默认值偷偷生效，缺项也是同理。
    """
    path = BOOT / "project" / "boot_defconfig"
    if not path.is_file():
        fail(f"缺 {path}：功能宏配置是编译必需项（git 里有，被删就从仓里恢复）")
    defs: dict[str, str] = {}
    for n, raw in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        m = re.fullmatch(r"([A-Z][A-Z0-9_]*)=(\d+)", line)
        if not m:
            fail(f"boot_defconfig 第 {n} 行格式不对（要 NAME=VALUE，值为非负整数）：{line}")
        k, v = m.group(1), m.group(2)
        if k not in DEFCONFIG_KEYS:
            fail(f"boot_defconfig 第 {n} 行：未知宏 {k}（拼错了吗？可用的见文件头注释）")
        if k in defs:
            fail(f"boot_defconfig 第 {n} 行：{k} 重复定义")
        defs[k] = v
    for k, desc in DEFCONFIG_KEYS.items():
        if k not in defs:
            fail(f"boot_defconfig 缺 {k}（{desc}）——缺项会让默认值偷偷生效，必须写全")
    return defs


def read_defconfig_lba() -> int:
    return int(read_defconfig()["FML_SD_PKG_LBA"])


# ------------------------------------------------------------------ 镜像头与签名

def load_sign_key(path: Path = KEY_HEADER) -> bytes:
    """从 C 头文件里抠出 k_fml_sign_key[32] 的字节，保证固件端与打包端同一份密钥。"""
    if not path.is_file():
        fail(f"找不到密钥头文件 {path}")
    text = path.read_text(encoding="utf-8", errors="replace")
    m = re.search(r"k_fml_sign_key\[[^\]]*\]\s*=\s*\{(.*?)\}", text, re.S)
    if not m:
        fail(f"{path} 里找不到 k_fml_sign_key[] 的初始化列表")
    body = re.sub(r"/\*.*?\*/", "", m.group(1), flags=re.S).replace("//", " ")
    raw = bytes(int(x, 0) & 0xFF for x in re.findall(r"0[xX][0-9A-Fa-f]+|\b\d+\b", body))
    if len(raw) < SIG_LEN:
        fail(f"{path} 的 k_fml_sign_key 只有 {len(raw)} B，不足 {SIG_LEN} B")
    return raw[:SIG_LEN]


def compute_sig(key: bytes, hdr: bytes, payload: bytes) -> bytes:
    h = bytearray(hdr)
    h[SIG_OFF:SIG_END] = b"\x00" * SIG_LEN
    return hmac.new(key, bytes(h) + payload, hashlib.sha256).digest()


def build_header(payload: bytes, img_ver: int, build_id: int, key: "bytes | None") -> bytes:
    body = struct.pack(
        "<IHHIIIII",
        MAGIC, HDR_VER, img_ver & 0xFFFF, len(payload),
        zlib.crc32(payload) & 0xFFFFFFFF, 0, build_id & 0xFFFFFFFF,
        SIG_ALG_HMAC if key else SIG_ALG_NONE,
    ) + struct.pack("<I", SIG_LEN if key else 0)
    hdr = bytearray(body + b"\x00" * (HDR_SIZE - len(body)))
    if key:
        hdr[SIG_OFF:SIG_END] = compute_sig(key, bytes(hdr), payload)
    return bytes(hdr)


def parse_header(raw: bytes) -> dict:
    if len(raw) < HDR_SIZE:
        fail(f"文件只有 {len(raw)} B，连 {HDR_SIZE} B 头都不够")
    (magic, hdr_ver, img_ver, size, crc, entry_off, build_id, sig_alg) = struct.unpack_from("<IHHIIIII", raw, 0)
    sig_len = struct.unpack_from("<I", raw, 28)[0]
    return dict(magic=magic, hdr_ver=hdr_ver, img_ver=img_ver, size=size, crc32=crc,
                entry_off=entry_off, build_id=build_id, sig_alg=sig_alg, sig_len=sig_len,
                sig=raw[SIG_OFF:SIG_END] if len(raw) >= SIG_END else b"")


# ------------------------------------------------------------------ 串口（纯 ctypes）

class WinSerial:
    """最小可用的 Win32 串口封装：8N1、无流控、DTR/RTS 拉低。

    为什么不用 pyserial：本机没装，而工具要能在一台干净的 Windows 上直接跑。
    YMODEM 只用到"按超时读一个字节 / 整块写"，Win32 的 CreateFile+SetCommTimeouts
    就够了，代价是下面这一小段 ctypes 结构体。
    """

    GENERIC_READ = 0x80000000
    GENERIC_WRITE = 0x40000000
    OPEN_EXISTING = 3
    PURGE_RXCLEAR = 0x0008
    PURGE_TXCLEAR = 0x0004

    class DCB(ctypes.Structure):
        _fields_ = [
            ("DCBlength", ctypes.c_uint32),
            ("BaudRate", ctypes.c_uint32),
            ("flags", ctypes.c_uint32),
            ("wReserved", ctypes.c_uint16),
            ("XonLim", ctypes.c_uint16),
            ("XoffLim", ctypes.c_uint16),
            ("ByteSize", ctypes.c_uint8),
            ("Parity", ctypes.c_uint8),
            ("StopBits", ctypes.c_uint8),
            ("XonChar", ctypes.c_char),
            ("XoffChar", ctypes.c_char),
            ("ErrorChar", ctypes.c_char),
            ("EofChar", ctypes.c_char),
            ("EvtChar", ctypes.c_char),
            ("wReserved1", ctypes.c_uint16),
        ]

    class TIMEOUTS(ctypes.Structure):
        _fields_ = [
            ("ReadIntervalTimeout", ctypes.c_uint32),
            ("ReadTotalTimeoutMultiplier", ctypes.c_uint32),
            ("ReadTotalTimeoutConstant", ctypes.c_uint32),
            ("WriteTotalTimeoutMultiplier", ctypes.c_uint32),
            ("WriteTotalTimeoutConstant", ctypes.c_uint32),
        ]

    def __init__(self, port: str, baud: int = 115200):
        self.port = port if port.upper().startswith("\\\\.\\") else f"\\\\.\\{port}"
        self.baud = baud
        self.h = None
        self._k32 = ctypes.WinDLL("kernel32", use_last_error=True)

    def open(self):
        self._k32.CreateFileW.restype = ctypes.c_void_p
        handle = self._k32.CreateFileW(
            ctypes.c_wchar_p(self.port),
            self.GENERIC_READ | self.GENERIC_WRITE,
            0, None, self.OPEN_EXISTING, 0, None,
        )
        if handle in (None, ctypes.c_void_p(-1).value, 0xFFFFFFFFFFFFFFFF):
            raise OSError(f"打不开串口 {self.port}（被占用或不存在？）")
        self.h = ctypes.c_void_p(handle)

        self._k32.SetupComm(self.h, 4096, 4096)
        dcb = self.DCB()
        dcb.DCBlength = ctypes.sizeof(self.DCB)
        if not self._k32.GetCommState(self.h, ctypes.byref(dcb)):
            raise OSError(f"GetCommState 失败：{self.port}")
        dcb.BaudRate = self.baud
        dcb.ByteSize = 8
        dcb.Parity = 0          # NOPARITY
        dcb.StopBits = 0        # ONESTOPBIT
        flags = 0x1             # fBinary
        flags |= (0 << 4)       # fDtrControl = DTR_CONTROL_DISABLE
        flags |= (0 << 12)      # fRtsControl = RTS_CONTROL_DISABLE
        dcb.flags = flags
        if not self._k32.SetCommState(self.h, ctypes.byref(dcb)):
            raise OSError(f"SetCommState 失败（波特率 {self.baud}）：{self.port}")
        self.purge()
        return self

    def purge(self):
        self._k32.PurgeComm(self.h, self.PURGE_RXCLEAR | self.PURGE_TXCLEAR)

    def set_timeout(self, ms: int):
        t = self.TIMEOUTS(0, 0, max(1, int(ms)), 0, 3000)
        self._k32.SetCommTimeouts(self.h, ctypes.byref(t))

    def read_byte(self, ms: int = 200) -> int:
        """读 1 字节；超时返回 -1（与 PowerShell 版 ReadByte 超时语义一致）。"""
        self.set_timeout(ms)
        buf = ctypes.create_string_buffer(1)
        got = ctypes.c_uint32(0)
        if not self._k32.ReadFile(self.h, buf, 1, ctypes.byref(got), None):
            return -1
        return buf.raw[0] if got.value == 1 else -1

    def write(self, data: bytes):
        off = 0
        while off < len(data):
            chunk = data[off:]
            buf = ctypes.create_string_buffer(chunk, len(chunk))
            wrote = ctypes.c_uint32(0)
            if not self._k32.WriteFile(self.h, buf, len(chunk), ctypes.byref(wrote), None):
                raise OSError("串口写失败")
            if wrote.value == 0:
                raise OSError("串口写超时（0 字节）")
            off += wrote.value

    @property
    def is_open(self) -> bool:
        return self.h is not None

    def close(self):
        if self.h is not None:
            self._k32.CloseHandle(self.h)
            self.h = None


def _openocd(args_lines: list[str], dry_run: bool, title: str) -> int:
    if not Path(OPENOCD).is_file():
        fail(f"找不到 OpenOCD: {OPENOCD}（或用环境变量 OPENOCD_BIN 指定）")
    cmd = [OPENOCD, "-s", OCD_SCRIPTS,
           "-f", "interface/cmsis-dap.cfg", "-f", "target/stm32f4x.cfg"]
    for line in args_lines:
        cmd += ["-c", line]
    cmd += ["-c", "shutdown"]
    if dry_run:
        info(f"[{title}] dry run，将执行：")
        info('  "' + '" "'.join(cmd) + '"')
        return 0
    rc = run(cmd)
    if rc != 0:
        fail(f"OpenOCD 失败（exit {rc}）。常见原因：板子未上电、SWDIO/SWCLK/GND 未接、芯片被复位拉住。")
    return 0


__all__ = [
    "HERE",
    "BOOT",
    "REPO",
    "BUILD",
    "IMG_HDR",
    "MAGIC",
    "HDR_VER",
    "HDR_SIZE",
    "SIG_ALG_NONE",
    "SIG_ALG_HMAC",
    "SIG_LEN",
    "SIG_OFF",
    "SIG_END",
    "KEY_HEADER",
    "PART",
    "SD_LBA_DEFAULT",
    "OPENOCD",
    "OCD_SCRIPTS",
    "TOOLCHAIN_DIR",
    "RUNTIME_BIN_DIR",
    "BLOCK",
    "DEFCONFIG_KEYS",
    "fail",
    "info",
    "warn",
    "require",
    "run",
    "read_defconfig",
    "read_defconfig_lba",
    "load_sign_key",
    "compute_sig",
    "build_header",
    "parse_header",
    "WinSerial",
    "_openocd",
]
