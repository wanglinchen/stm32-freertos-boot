#!/usr/bin/env python3
"""boot 工程的一站式工具（Python 3.10+ / 仅标准库，Windows 与 Linux 都能跑）。

取代原先 seven 个 PowerShell 脚本 + 两个 Python 脚本，一条命令一个子命令：

    python boot\\scripts\\boot.py build  [a|b|both|s0]      编译 boot 副本 / 跳板
    python boot\\scripts\\boot.py pack   [-s a|b] [-t app|boot] [...]  打升级包（128 B 头 + HMAC）
    python boot\\scripts\\boot.py dump   <pkg>               解析并校验一个升级包
    python boot\\scripts\\boot.py flash  [mode] [--dry-run]    OpenOCD 烧录
    python boot\\scripts\\boot.py ota    COM5 [选项]           YMODEM 串口升级
    python boot\\scripts\\boot.py sdcard [--list|-d N] [选项]  把整包写到 SD 卡固定 LBA
    python boot\\scripts\\boot.py protect [query|enable|jumper|disable]   boot 区 WRP
    python boot\\scripts\\boot.py provision [--wrp run|enable|none] [-y] 产线 RDP
    python boot\\scripts\\boot.py parity                      boot/runtime 布局一致性检查

为什么合成一个文件：
    这些动作共享同一套板级常量（五段分区、128 B 包头、签名密钥、defconfig），
    以前散在七个 ps1 里，改分区要改七处、还靠 check_parity 事后抓。现在只有
    一份 PART 表、一份 IMG_HDR、一份 defconfig 校验，别的子命令都从它们派生。

三条不可动摇的约定：
    1) 烧写/擦除不可逆：所有会写 Flash、写物理磁盘、写选项字节的动作，默认只校验
       不落笔（pack/sdcard/flash/protect/provision 各自的 dry-run 或 -y 开关）。
    2) boot\\build 只放 boot 自己的产物；app 包跟它的来源 bin 一起留在 runtime 的 build。
    3) 签名密钥唯一来源是 fml/fml_sign_key.h，这里用正则抠字节，不存第二份。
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
import time
import zlib
from pathlib import Path

# ------------------------------------------------------------------ 路径与常量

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
    fail(f"找不到 {name}，请把 arm-none-eabi 工具链加进 PATH 或改 boot.py 里的 TOOLCHAIN_DIR")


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
                  f"（重打：boot.py pack -t boot -s {copy}）")
        elif h["size"] != len(cur) or h["crc32"] != cur_crc:
            print(f"[build] WARN: build/{pkg.name} 已过期")
            print(f"        包内 v{h['img_ver']} size={h['size']} crc=0x{h['crc32']:08X}，"
                  f"当前 boot-{copy}.bin size={len(cur)} crc=0x{cur_crc:08X}"
                  f" -> 重打：boot.py pack -t boot -s {copy} -v <n>")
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


# ------------------------------------------------------------------ pack / dump

RUNTIME_BIN_DIR = REPO / "runtime" / "build" / "userdebug" / "objects" / "target" / "bin"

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
        hint = (f"先跑 boot.py build {slot}" if target == "boot"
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
        info("[pack] 串口升级: boot.py ota COM5 -t boot（写非活动副本）")
        info(f"[pack] 卡上升级: 改名 {spec['card']} 拷到 FAT32 卡根目录，板上敲 sdupdate boot")
        info("[pack]   板上会自动按包内 Reset 选副本；若它正好是当前运行的副本会被拒绝，那就换另一份")
    else:
        info(f"[pack] 输出 {out} ；写入槽 {slot.upper()} : boot.py flash {slot}")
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
    pkg = require(Path(args.package), "先跑 boot.py pack")
    key = None if args.unsigned else load_sign_key()
    return dump_package(pkg, key)


# ------------------------------------------------------------------ flash

FLASH_MODES = ("all", "migrate", "jumper", "boota", "bootb", "a", "b")


def _assert_jumper(path: Path):
    if not path.is_file():
        fail(f"找不到 {path}，先跑 boot.py build s0")
    b = path.read_bytes()
    base, size = PART["jumper"]
    if len(b) > size:
        fail(f"跳板 {len(b)} B 超过 S0 的 {size} B")
    msp, reset = struct.unpack_from("<II", b, 0)
    if not (0x20000000 <= msp <= 0x20020000):
        fail(f"跳板 MSP 0x{msp:08X} 不在 SRAM 内。这多半是原型形态（jumper-ram.bin），"
             f"跑 boot.py build s0 重新生成带向量表的正式版")
    if not (base <= reset < base + size):
        fail(f"跳板 Reset 0x{reset:08X} 不在 S0 内（必须链接在 0x{base:08X}）")


def _assert_boot_pkg(path: Path) -> str:
    """整包（128 B 头 + payload）；返回它属于哪个副本（boot_a/boot_b）。"""
    if not path.is_file():
        fail(f"找不到 {path}，先跑 boot.py pack -t boot -s a|b")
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
                     f"跑 boot.py pack -t boot -s b")
            if _assert_boot_pkg(boot_pkg_b) != "boot_b":
                fail(f"{boot_pkg_b} 里不是副本 B 的镜像")
    if need_app:
        if not update_bin.is_file():
            fail(f"找不到 {update_bin}，先用 boot.py pack -b <app.bin> [-s a|b] 打包")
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


# ------------------------------------------------------------------ ota（YMODEM-1K）

SOH, STX, EOT, ACK, NAK, CAN, CRCCH = 0x01, 0x02, 0x04, 0x06, 0x15, 0x18, 0x43


def _crc16_table() -> list[int]:
    tbl = []
    for i in range(256):
        c = (i << 8) & 0xFFFF
        for _ in range(8):
            c = ((c << 1) ^ 0x1021) & 0xFFFF if (c & 0x8000) else (c << 1) & 0xFFFF
        tbl.append(c)
    return tbl


CRC16_TABLE = _crc16_table()


def crc16(data: bytes) -> int:
    crc = 0
    for by in data:
        crc = ((crc << 8) & 0xFFFF) ^ CRC16_TABLE[((crc >> 8) ^ by) & 0xFF]
    return crc


class Sender:
    """与 boot 侧 fml_ota.c 严格配对的 YMODEM-1K 发送端。"""

    def __init__(self, ser: WinSerial, con: "WinSerial | None", timeout_ms: int):
        self.ser = ser
        self.con = con
        self.timeout_ms = timeout_ms
        self.devlog: list[str] = []
        self._con_line = ""

    # ---- 日志口 ------------------------------------------------------
    def write_dev(self, text: str):
        text = text.rstrip("\r\n")
        if not text:
            return
        self.devlog.append(text)
        info(f"[dev] {text}")

    def pump_con(self):
        """把 USART1 上的整行日志搬进屏幕（数据口只看握手字节）。"""
        if self.con is None:
            return
        while True:
            b = self.con.read_byte(1)
            if b < 0:
                return
            if b == 10:
                if self._con_line:
                    self.write_dev(self._con_line)
                    self._con_line = ""
            elif b == 13:
                continue
            elif 32 <= b < 127:
                self._con_line += chr(b)

    def flush_con_line(self):
        if self._con_line:
            self.write_dev(self._con_line)
            self._con_line = ""

    # ---- 控制字节 ----------------------------------------------------
    def wait_ctrl(self, ms: int) -> int:
        """等 ACK/NAK/CAN/'C'；夹在中间的 ASCII 日志顺带回显。"""
        deadline = time.monotonic() + ms / 1000.0
        buf = ""
        while time.monotonic() < deadline:
            self.pump_con()
            b = self.ser.read_byte(200)
            if b < 0:
                continue
            if b in (ACK, NAK, CAN, CRCCH):
                if buf:
                    self.write_dev(buf)
                return b
            if b == 10:
                if buf:
                    self.write_dev(buf)
                    buf = ""
            elif 32 <= b < 127:
                buf += chr(b)
        if buf:
            self.write_dev(buf)
        return -1

    # ---- 帧 ----------------------------------------------------------
    @staticmethod
    def frame(seq: int, data: bytes, length: int) -> bytes:
        body = data[:length]
        c = crc16(body)
        return bytes([STX, seq & 0xFF, (0xFF - seq) & 0xFF]) + body + bytes([(c >> 8) & 0xFF, c & 0xFF])

    def send_block(self, seq: int, data: bytes, length: int) -> bool:
        frm = self.frame(seq, data, length)
        for attempt in range(1, 11):
            self.ser.write(frm)
            # 设备在等块 0 期间会周期性发 'C'，那些 'C' 只表示"还没收到"，不能算失败；
            # 只有超时(-1)或 NAK 才重发。
            skips = 0
            while True:
                r = self.wait_ctrl(self.timeout_ms)
                if r == ACK:
                    return True
                if r == CAN:
                    raise RuntimeError("设备取消传输（0x18）")
                if r == CRCCH and skips < 20:
                    skips += 1
                    continue
                break
            if r == -1 and seq > 0:
                warn(f"[send] block {seq} 等 ACK 超时（设备可能正在擦除），重发")
            else:
                warn(f"[send] block {seq} retry {attempt} (reply={r if r >= 0 else 'timeout'})")
        return False


def _openocd_reset():
    ocd = os.environ.get("OPENOCD_BIN") or "openocd"
    cmd = []
    if os.environ.get("OPENOCD_SCRIPTS"):
        cmd += ["-s", os.environ["OPENOCD_SCRIPTS"]]
    cmd += ["-f", "interface/cmsis-dap.cfg", "-f", "target/stm32f4x.cfg",
            "-c", "adapter speed 1000", "-c", "init", "-c", "reset run", "-c", "shutdown"]
    info("[send] resetting target via OpenOCD ...")
    subprocess.run([ocd, *cmd], capture_output=True)


def cmd_ota(args) -> int:
    target = args.target
    bin_path = Path(args.bin) if args.bin else (
        BUILD / "boot_update_a.bin" if target == "boot" else RUNTIME_BIN_DIR / "update.bin"
    )
    if not bin_path.is_file():
        fail(f"默认包不存在：{bin_path}（先跑 boot.py pack -t {target}）")
    bin_path = bin_path.resolve()
    payload = bin_path.read_bytes()
    name = bin_path.name

    # 权威版本在包自己的 128 B 头里：块 0 只是"声明"，设备拿它判 floor，
    # 两边不一致会让设备误拒或误放，所以这里直接读包头。
    hdr_ver = hdr_build = 0
    if len(payload) >= HDR_SIZE and struct.unpack_from("<I", payload, 0)[0] == MAGIC:
        h = parse_header(payload)
        hdr_ver, hdr_build = h["img_ver"], h["build_id"]
    if hdr_ver == 0:
        warn("[send] 包里没有合法的镜像头，按裸包发送（设备会拒）")
    ver = args.ver
    if ver == 0:
        ver = hdr_ver if hdr_ver > 0 else 1
    elif hdr_ver > 0 and ver != hdr_ver:
        warn(f"[send] -v {ver} 与包头 img_ver {hdr_ver} 不一致，设备按 {ver} 判 floor")
    build_id = args.build_id or hdr_build or int(time.time())

    info(f"[send] {name}: {len(payload)} bytes, ver={ver}, build={build_id}"
         f"{' force=1' if args.force else ''}")

    try:
        ser = WinSerial(args.port, args.baud).open()
    except OSError as e:
        fail(str(e))
    ser.purge()

    con = None
    if args.con_port:
        try:
            con = WinSerial(args.con_port, args.baud).open()
            info(f"[send] log port {args.con_port} attached (USART1)")
        except OSError as e:
            warn(f"[send] log port {args.con_port} 打不开，只传数据：{e}")
            con = None

    # 串口先开好，再用调试器复位：这样 400 ms 窗口里的触发字节一定被本进程收到。
    if args.reset_via == "openocd":
        _openocd_reset()
        time.sleep(0.15)

    snd = Sender(ser, con, args.timeout_ms)
    trigger = 0x42 if target == "boot" else 0x59   # 'B' / 'Y'
    rc = 1
    try:
        c = -1
        if not args.no_trigger:
            info("[send] sending trigger for 3 s (press RESET now if the board is already running)...")
            for _ in range(10):
                ser.write(bytes([trigger]))
                c = snd.wait_ctrl(300)
                if c == CRCCH:
                    break
                if c == CAN:
                    raise RuntimeError("设备取消传输")
        if c != CRCCH:
            info("[send] waiting for 'C' ...")
            c = snd.wait_ctrl(60000)
        if c == -1:
            fail("没等到 boot 的 C：确认 -p 接的是升级口 USART3（PC10/PC11，板上 FTDI = COM5），"
                 "日志口 USART1 不承载升级数据；波特率 115200、板子刚复位")
        if c != CRCCH:
            fail(f"期望 'C'(0x43)，收到 0x{c:02X}")

        # 块 0：文件名 + 参数。设备收到后先判 floor、再擦除（1~4 s），才回 ACK。
        hdr_text = f"{name}\x00{len(payload)} {ver} {build_id} {1 if args.force else 0}\x00"
        block0 = hdr_text.encode("ascii", "replace")[:1024].ljust(1024, b"\x00")
        try:
            if not snd.send_block(0, block0, 1024):
                raise RuntimeError("块 0 未被确认")
        except RuntimeError as e:
            fail(f"块 0 被设备拒绝：{e}（若上方有 [ota] reject，说明包版本低于 floor；"
                 f"真降级需在恢复模式执行 floor <n>）")

        snd.wait_ctrl(300)   # 块 0 ACK 后设备不再发 'C'，这里只收打印

        total, sent, seq = len(payload), 0, 1
        while sent < total:
            n = min(1024, total - sent)
            chunk = payload[sent:sent + n].ljust(1024, b"\x1a")   # 末块填 0x1A
            if not snd.send_block(seq, chunk, 1024):
                fail(f"块 {seq} 十次重发仍失败")
            sent += n
            seq = (seq + 1) & 0xFF
            if sent % 8192 == 0 or sent == total:
                info(f"[send] {sent}/{total} ({sent / total * 100:.1f}%)")

        # EOT 握手：第一次期望 NAK，第二次期望 ACK，再等一个 'C'
        ser.write(bytes([EOT]))
        r = snd.wait_ctrl(5000)
        if r != NAK:
            warn(f"[send] first EOT reply 0x{r:02X} (期望 0x15，继续)")
        ser.write(bytes([EOT]))
        r = snd.wait_ctrl(5000)
        if r != ACK:
            fail(f"第二次 EOT 未收到 ACK（收到 0x{r:02X}）")
        c = snd.wait_ctrl(5000)
        if c != CRCCH:
            warn(f"[send] 结束阶段未收到 'C'（0x{c:02X}），仍发空块")

        # 空块 0 收尾
        ser.write(Sender.frame(0, b"\x00" * 1024, 1024))
        r = snd.wait_ctrl(10000)
        if r != ACK:
            warn(f"[send] 空块未 ACK（0x{r:02X}）")

        # 等设备打印校验结果：只有设备自己说"校验通过"才算成功
        info("[send] transfer done, waiting for device verify ...")
        deadline = time.monotonic() + 12
        while time.monotonic() < deadline:
            snd.pump_con()
            ser.read_byte(100)
        snd.pump_con()
        snd.flush_con_line()
        text = "\n".join(snd.devlog)
        if "[ota] done:" in text or "sig=ok" in text:
            info("[send] ok（设备已确认校验通过）")
            rc = 0
        elif re.search(r"failed|reject|mismatch", text):
            print("[send] failed: 设备拒绝了包（见上方 [ota] 行）", file=sys.stderr)
            rc = 1
        else:
            print("[send] 未确认：设备没有回校验结果（大概率没进升级模式，检查复位/触发口）", file=sys.stderr)
            rc = 1
    except (RuntimeError, OSError) as e:
        print(f"[send] failed: {e}", file=sys.stderr)
        try:
            ser.write(bytes([CAN, CAN]))
        except OSError:
            pass
        # 失败时把设备日志尾部再打一遍：CAN 之后的拒绝原因往往比握手字节晚到
        time.sleep(0.6)
        try:
            snd.pump_con()
            snd.flush_con_line()
        except OSError:
            pass
        if snd.devlog:
            print("--- 设备日志尾部 ---", file=sys.stderr)
            for line in snd.devlog[-10:]:
                if line.strip():
                    print(f"[dev] {line}", file=sys.stderr)
        rc = 1
    finally:
        # 设备在 CAN 之后还会补打一行拒绝原因，串口日志比 YMODEM 慢半拍
        time.sleep(0.8)
        if ser.is_open:
            ser.close()
        if con is not None and con.is_open:
            con.close()
    return rc


# ------------------------------------------------------------------ sdcard（裸块写卡）

def _ps_json(script: str):
    """向 PowerShell 要一份 JSON（盘/分区元数据）。写盘本身仍是纯 Python 文件 IO。"""
    try:
        out = subprocess.run(
            ["powershell", "-NoProfile", "-NonInteractive", "-Command", script],
            capture_output=True, text=True, encoding="utf-8", errors="replace",
        )
    except FileNotFoundError:
        fail("找不到 powershell，无法查询磁盘列表")
    if out.returncode != 0:
        fail(f"PowerShell 查询失败：{(out.stderr or '').strip()[:300]}")
    txt = (out.stdout or "").strip()
    if not txt:
        return []
    data = json.loads(txt)
    return data if isinstance(data, list) else [data]


def _disks() -> list[dict]:
    return _ps_json("Get-Disk | Select-Object Number,FriendlyName,Size,BusType,PartitionStyle,"
                    "IsBoot,IsSystem | ConvertTo-Json -Compress")


def _partitions(disk: int) -> list[dict]:
    return _ps_json(f"Get-Partition -DiskNumber {disk} | Select-Object PartitionNumber,Offset,Size "
                    f"| ConvertTo-Json -Compress")


def _is_admin() -> bool:
    try:
        return bool(ctypes.windll.shell32.IsUserAnAdmin())
    except Exception:
        return False


def cmd_sdcard(args) -> int:
    if args.list:
        disks = _disks()
        print(f"{'Number':>6}  {'FriendlyName':<28} {'SizeGB':>8}  {'BusType':<10} "
              f"{'PartitionStyle':<14} {'Boot':<5} {'System':<6}")
        for d in disks:
            print(f"{d.get('Number', 0):>6}  {str(d.get('FriendlyName', ''))[:28]:<28} "
                  f"{d.get('Size', 0) / 1024 ** 3:>8.2f}  {str(d.get('BusType', '')):<10} "
                  f"{str(d.get('PartitionStyle', '')):<14} {str(bool(d.get('IsBoot'))):<5} "
                  f"{str(bool(d.get('IsSystem'))):<6}")
        print("[sdcard] 选好盘号后用 -d <Number>；不确定就拔掉卡再 --list 对比一次")
        return 0

    if args.disk is None or args.disk < 0:
        fail("缺少 -d <盘号>（先用 --list 查盘号）")

    # 落点 LBA 与固件同源：固件里读的就是 defconfig 的 FML_SD_PKG_LBA（build 转 -D 编进去）。
    cfg_lba = read_defconfig_lba()
    lba = args.lba
    if lba == SD_LBA_DEFAULT:
        lba = cfg_lba
    elif lba != cfg_lba:
        fail(f"-lba {lba} 与 boot_defconfig 的 FML_SD_PKG_LBA={cfg_lba} 不一致："
             f"固件只从 {cfg_lba} 起的块读包，写别处它永远找不到。要换落点请改 defconfig 并重编 boot")
    if lba < 1:
        fail(f"-lba 必须 >= 1（分区表占 0~2047），当前 {lba}")

    bin_path = Path(args.bin) if args.bin else RUNTIME_BIN_DIR / "update.bin"
    if not bin_path.is_file():
        fail(f"找不到包：{bin_path}（先跑 boot.py pack）")
    bin_path = bin_path.resolve()
    raw = bin_path.read_bytes()
    if len(raw) < HDR_SIZE:
        fail(f"包太小（{len(raw)} B），不是整包：{bin_path}")
    h = parse_header(raw)
    if h["magic"] != MAGIC:
        fail(f"包头 magic = 0x{h['magic']:08X}，不是整包（要先跑 pack）")
    if h["hdr_ver"] != HDR_VER:
        fail(f"hdr_ver = {h['hdr_ver']}，当前只认 v{HDR_VER}（旧包请重新 pack）")
    if h["size"] == 0:
        fail("包头 size = 0")
    if h["size"] + HDR_SIZE > len(raw):
        fail(f"包头 size={h['size']} 比文件（{len(raw)} B）还大")
    if h["size"] + HDR_SIZE != len(raw):
        warn(f"文件 {len(raw)} B，头里 size={h['size']}（尾部多 {len(raw) - h['size'] - HDR_SIZE} B 会被忽略）")
    img_size = HDR_SIZE + h["size"]
    need = (img_size + BLOCK - 1) // BLOCK * BLOCK
    info(f"[sdcard] 包：v{h['img_ver']} payload={h['size']} B 总计={img_size} B "
         f"crc32=0x{h['crc32']:08X} sig={'HMAC-SHA256' if h['sig_alg'] == SIG_ALG_HMAC else 'NONE'}")

    disks = {d.get("Number"): d for d in _disks()}
    d = disks.get(args.disk)
    if d is None:
        fail(f"没有盘号 {args.disk}（用 --list 看现有盘号）")
    if d.get("IsBoot") or d.get("IsSystem"):
        fail(f"磁盘 {args.disk} 是系统盘（{d.get('FriendlyName')}），拒绝写入")
    offset = lba * BLOCK
    end = offset + need
    info(f"[sdcard] 目标：Disk {args.disk} {d.get('FriendlyName')} {d.get('Size', 0) / 1024 ** 3:.2f} GB "
         f"{d.get('PartitionStyle')}")
    info(f"[sdcard] 写入区间：[{offset}, {end}) = LBA {lba}（boot_defconfig 的 FML_SD_PKG_LBA），"
         f"共 {need // BLOCK} 块")
    if end > d.get("Size", 0):
        fail(f"包比磁盘空间大（需要 {need} B，盘只有 {d.get('Size', 0) - offset} B 可用）")
    for pt in _partitions(args.disk):
        po, psz = pt.get("Offset", 0), pt.get("Size", 0)
        if po < end and po + psz > offset:
            fail(f"落点 LBA {lba} 撞到分区 {pt.get('PartitionNumber')}（分区起始 LBA {po // BLOCK}）："
                 f"继续写会覆盖文件系统，已拒绝。改用文件方式（把 RUNTIME.BIN 拷进根目录）或换落点")

    if args.dry_run:
        info("[sdcard] --dry-run：只检查，不写盘")
        return 0
    if not args.yes:
        info("[sdcard] 未加 -y，不写盘。确认盘号无误后重跑并加 -y")
        return 2
    if not _is_admin():
        fail("写物理磁盘需要管理员权限：请以管理员身份运行终端")

    dev = rf"\\.\PhysicalDrive{args.disk}"
    t0 = time.monotonic()
    with open(dev, "r+b", buffering=0) as fs:
        fs.seek(offset)
        fs.write(raw[:img_size])
        pad = need - img_size
        if pad > 0:
            fs.write(b"\x00" * pad)
        os.fsync(fs.fileno())
    info(f"[sdcard] 写完，用时 {time.monotonic() - t0:.2f} s")

    with open(dev, "rb", buffering=0) as fs:
        fs.seek(offset)
        got = fs.read(img_size)
    if len(got) != img_size:
        fail(f"回读只拿到 {len(got)} / {img_size} B")
    h1 = hashlib.sha256(raw[:img_size]).hexdigest()
    h2 = hashlib.sha256(got).hexdigest()
    if h1 != h2:
        fail(f"回读校验失败：{h1} != {h2}（换卡或换读卡器再试）")
    info(f"[sdcard] 回读校验通过 sha256={h1[:20]}...")
    info("[sdcard] 卡已就绪：插到板上，恢复模式敲 sd 看是否认到，再 sdupdate a|b")
    return 0


# ------------------------------------------------------------------ protect / provision

def _write_tcl(name: str, text: str) -> Path:
    """临时 Tcl 放系统临时目录，不往 boot\\build 里丢非产物文件。"""
    path = Path(tempfile.gettempdir()) / f"boot-{name}"
    path.write_bytes(text.replace("\r\n", "\n").encode("utf-8"))
    return path


PROTECT_TCL_HEAD = """\
init
proc rd32 {addr} {
    lassign [split [mdw $addr] " "] _ hexv
    return [expr {"0x$hexv"}]
}
set optcr [rd32 0x40023C14]
set rdp   [expr {($optcr >> 8) & 0xFF}]
set nwrp  [expr {($optcr >> 16) & 0x1F}]
echo [format "OPTCR      = 0x%08X" $optcr]
echo [format "RDP        = 0x%02X  (%s)" $rdp [expr {$rdp == 0xAA ? "level 0, 调试口可用" : "level>=1, 调试口受限"}]]
echo [format "nWRP\\[4:0\\]  = 0x%02X  (跳板 S0 %s, 副本 A S1-S3 %s, 副本 B S4 %s)" $nwrp [expr {($nwrp & 0x01) == 0 ? "已保护" : "可写"}] [expr {($nwrp & 0x0E) == 0 ? "已保护" : "可写"}] [expr {($nwrp & 0x10) == 0 ? "已保护" : "可写"}]]
"""

PROTECT_TCL_WRITE = """
reset halt
if {$rdp != 0xAA} {
    echo "ABORT: RDP 不是 level 0，拒绝修改选项字节（会把调试口锁死）"
    shutdown
    return
}
set new [expr {($optcr & ~0x001F0000) | __SETBITS__}]
if {$new == $optcr} {
    echo "already in requested state, nothing to do"
    reset
    shutdown
    return
}
mww 0x40023C0C 0xF3
mww 0x40023C08 0x08192A3B
mww 0x40023C08 0x4C5D6E7F
echo [format "unlocked OPTCR = 0x%08X (LOCK=%d)" [rd32 0x40023C14] [expr {[rd32 0x40023C14] & 0x1}]]
# OPTLOCK(bit0) 必须为 0 才允许编程：不清它，写进去的只是寄存器镜像，复位后从 flash 重载就变回去了
mww 0x40023C14 [expr {$new & ~0x1}]
echo [format "write OPTCR = 0x%08X" $new]
mww 0x40023C14 [expr {($new & ~0x1) | 0x2}]
sleep 500
set sr [rd32 0x40023C0C]
if {$sr & 0x10} {
    echo [format "ERROR: WRPERR set, SR=0x%08X —— 选项字节没写进去" $sr]
}
set after [rd32 0x40023C14]
echo [format "result OPTCR = 0x%08X  (nWRP\\[4:0\\]=0x%02X)" $after [expr {($after >> 16) & 0x1F}]]
set want [expr {($new >> 16) & 0x1F}]
if {(($after >> 16) & 0x1F) != $want} {
    echo [format "ERROR: nWRP 仍是 0x%02X，期望 0x%02X" [expr {($after >> 16) & 0x1F}] $want]
}
reset
shutdown
"""

# nWRP[4:0] = OPTCR bit16..20，位为 0 = 该扇区写保护：S0=bit16、S1-S3=bit17..19、S4=bit20。
PROTECT_BITS = {
    "enable": "0x00000000",    # bit16..20 全 0 -> 全保护
    "jumper": "0x001E0000",    # bit16=0，其余全 1 -> 只保护跳板
    "disable": "0x001F0000",   # bit16..20 全 1 -> 全解除
}


def cmd_protect(args) -> int:
    action = args.action
    if action == "query":
        tcl = PROTECT_TCL_HEAD + "shutdown\n"
    else:
        tcl = PROTECT_TCL_HEAD + PROTECT_TCL_WRITE.replace("__SETBITS__", PROTECT_BITS[action])
    path = _write_tcl("protect.tcl", tcl)
    if args.dry_run:
        info(f"[protect] action={action} (dry run)")
        info("--- protect.tcl ---")
        print(tcl)
        info(f"OpenOCD: {OPENOCD} -s {OCD_SCRIPTS} -f interface/cmsis-dap.cfg "
             f"-f target/stm32f4x.cfg -f {path} -c shutdown")
        return 0
    info(f"[protect] action={action}")
    _openocd([f"source {{{path}}}"], False, "protect")
    info("[protect] done")
    hints = {
        "enable": "S0-S4 已全保护：boot OTA 不可用（收不了包）；重烧 boot 前先 protect disable。",
        "jumper": "只有跳板 S0 被保护：两个副本仍可 OTA；跳板本身要改必须 protect disable。",
        "disable": "写保护已解除：现在可以 flash all/migrate 重烧，烧完记得再 protect jumper 或 enable。",
    }
    if action in hints:
        print(hints[action])
    return 0


PROVISION_TCL = """\
# 由 boot.py provision 生成：mode=%(mode)s do_write=%(do_write)d wrp=%(wrp)s
init
halt
proc rd32 {addr} {
    lassign [split [mdw $addr] " "] _ hexv
    return [expr {"0x$hexv"}]
}
proc opt_unlock {} {
    mww 0x40023C0C 0xF3
    mww 0x40023C08 0x08192A3B
    mww 0x40023C08 0x4C5D6E7F
}
proc wait_bsy {} {
    set n 0
    while {[expr {[rd32 0x40023C0C] & 0x10000}]} {
        incr n
        if {$n > 200} {
            echo "ABORT: FLASH_SR.BSY 一直不落，选项字节写入未完成"
            return 0
        }
        sleep 10
    }
    return 1
}
proc opt_commit {val} {
    echo [format "commit OPTCR = 0x%%08X" $val]
    if {$::do_write == 0} {
        echo "  (simulate: 未真正写入选项字节)"
        return 1
    }
    opt_unlock
    mww 0x40023C14 $val
    mww 0x40023C14 [expr {$val | 0x2}]
    if {[wait_bsy] == 0} { return 0 }
    return 1
}
set ::do_write %(do_write)d
set optcr [rd32 0x40023C14]
set rdp   [expr {($optcr >> 8) & 0xFF}]
set nwrp  [expr {($optcr >> 16) & 0xFFF}]
echo [format "OPTCR      = 0x%%08X" $optcr]
echo [format "RDP        = 0x%%02X  (%%s)" $rdp [expr {$rdp == 0xAA ? "level 0, 调试口可用" : ($rdp == 0xCC ? "level 1, SWD 已锁" : "level 2, 永久锁死")}]]
echo [format "nWRP\\[4:0\\]  = 0x%%X   (运行区 S0-S3 %%s, 副本 B S4 %%s)" [expr {$nwrp & 0x1F}] [expr {($nwrp & 0xF) == 0 ? "已保护" : "可写"}] [expr {($nwrp & 0x10) == 0 ? "已保护" : "可写"}]]
%(body)s
shutdown
"""

PROVISION_UNLOCK = """\
if {$rdp == 0xAA} {
    echo "already level 0, nothing to do"
    return
}
if {$rdp == 0x55} {
    echo "ABORT: 这是 RDP level 2，芯片永久锁死，无法解除"
    return
}
echo "WARNING: 解除 RDP level 1 会触发全片擦除，boot 与 A/B 槽全部消失"
set new [expr {($optcr & 0xFFFFFF00) | 0xAA}]
if {[opt_commit $new] == 0} { return }
set after [rd32 0x40023C14]
echo [format "result OPTCR = 0x%08X  RDP = 0x%02X" $after [expr {($after >> 8) & 0xFF}]]
echo "power-cycle now: 板子已空片，需要重新烧 boot + A 槽 + B 槽"
"""

PROVISION_QUERY = """\
echo "query only: 加 --simulate 先看写入值，加 -y 才真写"
"""

PROVISION_BODY = """\
if {$rdp == 0xCC} {
    echo "RDP already level 1, nothing to do"
    return
}
if {$rdp != 0xAA} {
    echo "ABORT: 当前不是 level 0，不能置 level 1"
    return
}
__WRPSTEP__
set cur2 [rd32 0x40023C14]
set rnew [expr {($cur2 & 0xFFFFFF00) | 0xCC}]
echo [format "step 2/2 RDP level 1: OPTCR 0x%08X -> 0x%08X" $cur2 $rnew]
if {[opt_commit $rnew] == 0} { return }
set after [rd32 0x40023C14]
echo [format "result OPTCR = 0x%08X  RDP = 0x%02X  nWRP\\[4:0\\] = 0x%X" $after [expr {($after >> 8) & 0xFF}] [expr {($after >> 16) & 0x1F}]]
echo "power-cycle now: RDP level 1 在下次上电后才生效"
"""

# run = 清 nWRP[3:0]（保护运行区 S0-S3）；enable = 清 nWRP[4:0]（S0-S4）；none = 不动
PROVISION_WRP_MASK = {"run": "0xFFF0FFFF", "enable": "0xFFE0FFFF"}


def cmd_provision(args) -> int:
    mode = "unlock" if args.unlock else ("provision" if (args.yes or args.simulate) else "query")
    do_write = 1 if (args.yes and not args.simulate and not args.dry_run) else 0

    mask = PROVISION_WRP_MASK.get(args.wrp)
    if mask:
        # 先 WRP 再 RDP：RDP 一置上，SWD 就再也写不进选项字节了
        wrp_step = f"""\
# 先 WRP 再 RDP：RDP 一置上，SWD 就再也写不进选项字节了
set wnew [expr {{$optcr & {mask}}}]
if {{$wnew != $optcr}} {{
    echo [format "step 1/2 WRP: OPTCR 0x%08X -> 0x%08X" $optcr $wnew]
    if {{[opt_commit $wnew] == 0}} {{ return }}
}} else {{
    echo "step 1/2 WRP: already as requested, skip"
}}
"""
    else:
        wrp_step = 'echo "step 1/2 WRP: skipped (--wrp none)"'

    if mode == "unlock":
        body = PROVISION_UNLOCK
    elif mode == "query":
        body = PROVISION_QUERY
    else:
        body = PROVISION_BODY.replace("__WRPSTEP__", wrp_step)

    tcl = PROVISION_TCL % dict(mode=mode, do_write=do_write, wrp=args.wrp, body=body)
    path = _write_tcl("provision.tcl", tcl)

    if mode == "query" and not args.dry_run:
        # 查状态用 protect query；这里不连线，免得"只想看看"就动了 SWD
        print("provision: 当前没有任何动作。")
        print("  查 RDP/WRP 现状 : boot.py protect query")
        print("  预演（写值看得见）：boot.py provision --simulate")
        print("  真做产线收尾   : boot.py provision -y      （RDP level 1，不可逆）")
        print("  解除 RDP       : boot.py provision --unlock -y（全片擦除）")
        return 2

    if args.dry_run:
        info(f"[provision] mode={mode} (dry run，不连板子)")
        info("--- provision.tcl ---")
        print(tcl)
        info(f"OpenOCD: {OPENOCD} -s {OCD_SCRIPTS} -f interface/cmsis-dap.cfg "
             f"-f target/stm32f4x.cfg -f {path} -c shutdown")
        return 0

    if do_write == 1 and mode != "unlock":
        print("即将把 RDP 置为 level 1：")
        print("  - 断电重上电后 SWD 读不到 Flash/RAM，本机再也无法 dump_image")
        print("  - 之后任何重刷都要先 --unlock（全片擦除）再重烧三个区")
        print(f"  - WRP 动作：{args.wrp}")

    info(f"[provision] mode={mode} do_write={do_write}")
    _openocd([f"source {{{path}}}"], False, "provision")

    if mode == "unlock":
        print("已提交解除 RDP：板子将变空片，请重烧 boot + A 槽 + B 槽（boot.py flash all）。")
    elif mode == "query":
        print("只查询，未改动。要置 RDP 请先跑 --simulate 再 -y。")
    elif do_write == 1:
        print("RDP 已写入，但**必须断电重上电才生效**；生效后调试口不可读，重刷需 --unlock。")
    else:
        print("模拟完成：流程与将写入的值都正确，未真正写选项字节。")
    return 0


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

    # 五段分区：头文件与 boot.py 的 PART 表必须一致，且首尾相接、扇区表自洽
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
    part = _parse_part_table((HERE / "boot.py").read_text(encoding="utf-8", errors="replace"))
    if len(part) != 5:
        print(f"[FAIL] boot.py 的 PART 表只读出 {len(part)} 段（应为 5 段）")
        bad += 1
    for key, (base, size, *_rest) in want.items():
        got = part.get(key)
        if got is None:
            print(f"[FAIL] boot.py 的 PART 表缺 {key}")
            bad += 1
        elif got != (base, size):
            print(f"[FAIL] {key}：boot.py 写的是 0x{got[0]:X}+0x{got[1]:X}，"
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
        print(f"[FAIL] 镜像头长度不一致：fml_image.h={hdr_size} / boot.py IMG_HDR={IMG_HDR} / HDR_SIZE={HDR_SIZE}")
        bad += 1
    if SIG_OFF != 32:
        print(f"[FAIL] boot.py 的 SIG_OFF={SIG_OFF}，与 fml_image_hdr_t 的 sig@32 不一致")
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
        print(f"[FAIL] boot.py 的 SD_LBA_DEFAULT={SD_LBA_DEFAULT}，应为 0（从 defconfig 读取）")
        bad += 1

    if bad:
        print(f"parity: {bad} 项不一致")
        return 1
    print("parity: ok（panic / OTA 元数据 / floor / boot 槽记录布局一致，区域不重叠，"
          "跳板-bootA-bootB-A槽-B槽 首尾相接，PART 表与 fml_image.h 同值，SD 落点三处同源）")
    return 0


# ------------------------------------------------------------------ CLI

def main(argv: "list[str] | None" = None) -> int:
    ap = argparse.ArgumentParser(
        prog="boot.py",
        description="boot 工程一站式工具（build / pack / flash / ota / sdcard / protect / provision / parity）",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog="例：python boot\\scripts\\boot.py build both\n"
               "    python boot\\scripts\\boot.py pack -t boot -s a -v 23\n"
               "    python boot\\scripts\\boot.py flash all --dry-run\n"
               "    python boot\\scripts\\boot.py ota COM5 -t boot",
    )
    sub = ap.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("build", help="编译 boot 副本 A/B 或 S0 跳板")
    p.add_argument("slot", nargs="?", default="both", choices=["a", "b", "both", "s0"])
    p.set_defaults(func=cmd_build)

    p = sub.add_parser("pack", help="打升级包（128 B 头 + HMAC-SHA256）")
    p.add_argument("-b", "--bin", help="输入 bin（默认按 -t/-s 取标准路径）")
    p.add_argument("-o", "--out", help="输出包路径")
    p.add_argument("-s", "--slot", default="a", choices=["a", "b"])
    p.add_argument("-t", "--target", default="app", choices=["app", "boot"])
    p.add_argument("-v", "--ver", type=int, default=1, help="镜像版本号（默认 1）")
    p.add_argument("--build-id", type=int, default=0, help="构建序号（默认取当前时间）")
    p.add_argument("--to-card", help="打包后直接拷到 <盘符> 根目录（如 E:\\）")
    p.add_argument("--unsigned", action="store_true", help="不签名（仅调试；固件会拒绝）")
    p.add_argument("--allow-vec-mismatch", action="store_true", help="忽略向量表与目标区不符")
    p.set_defaults(func=cmd_pack)

    p = sub.add_parser("dump", help="解析并校验一个升级包")
    p.add_argument("package")
    p.add_argument("--unsigned", action="store_true", help="不校验签名")
    p.set_defaults(func=cmd_dump)

    p = sub.add_parser("flash", help="OpenOCD 烧录（跳板 / boot 副本 / app 槽）")
    p.add_argument("mode", nargs="?", default="all", choices=list(FLASH_MODES) + ["boot"])
    p.add_argument("--jumper-bin")
    p.add_argument("--boot-pkg")
    p.add_argument("--update-bin")
    p.add_argument("--dry-run", action="store_true")
    p.set_defaults(func=cmd_flash)

    p = sub.add_parser("ota", help="YMODEM 串口升级（默认 COM5 = USART3）")
    p.add_argument("port", help="升级口，如 COM5（USART3）")
    p.add_argument("-b", "--bin")
    p.add_argument("-t", "--target", default="app", choices=["app", "boot"])
    p.add_argument("--baud", type=int, default=115200)
    p.add_argument("--con-port", default="COM6", help="日志口（USART1），给空字符串关闭")
    p.add_argument("-v", "--ver", type=int, default=0, help="0 = 从包头读")
    p.add_argument("--build-id", type=int, default=0, help="0 = 从包头读")
    p.add_argument("--timeout", dest="timeout_ms", type=int, default=15000)
    p.add_argument("--force", action="store_true", help="跳过设备 floor 预检")
    p.add_argument("--no-trigger", action="store_true")
    p.add_argument("--reset-via", default="none", choices=["none", "openocd"])
    p.set_defaults(func=cmd_ota)

    p = sub.add_parser("sdcard", help="把整包写到 SD 卡固定 LBA（裸块）")
    p.add_argument("--list", action="store_true", help="列物理磁盘")
    p.add_argument("-d", "--disk", type=int, default=-1)
    p.add_argument("-b", "--bin")
    p.add_argument("--lba", type=int, default=SD_LBA_DEFAULT,
                   help="0 = 取 boot_defconfig 的 FML_SD_PKG_LBA")
    p.add_argument("-y", "--yes", action="store_true", help="确认写盘")
    p.add_argument("--dry-run", action="store_true")
    p.set_defaults(func=cmd_sdcard)

    p = sub.add_parser("protect", help="boot 区写保护（WRP）")
    p.add_argument("action", nargs="?", default="query", choices=["query", "enable", "jumper", "disable"])
    p.add_argument("--dry-run", action="store_true")
    p.set_defaults(func=cmd_protect)

    p = sub.add_parser("provision", help="产线收尾：RDP level 1（不可逆）")
    p.add_argument("--wrp", default="run", choices=["run", "enable", "none"])
    p.add_argument("--unlock", action="store_true", help="解除 RDP（触发全片擦除）")
    p.add_argument("-y", "--yes", action="store_true")
    p.add_argument("--simulate", action="store_true")
    p.add_argument("--dry-run", action="store_true")
    p.set_defaults(func=cmd_provision)

    p = sub.add_parser("parity", help="boot/runtime 布局一致性检查")
    p.add_argument("root", nargs="?", help="仓库根（默认按本文件位置推）")
    p.set_defaults(func=cmd_parity)

    args = ap.parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
