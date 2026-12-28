#!/usr/bin/env python3
r"""两条下发通道：YMODEM 串口推送 与 SD 卡裸块落包（原 ota-send.ps1 与 sdcard.ps1）。

    python boot\scripts\transfer.py ota COM5 -t app          # 升级口 USART3
    python boot\scripts\transfer.py ota COM5 -t boot --no-trigger
    python boot\scripts\transfer.py sdcard --list            # 列物理磁盘
    python boot\scripts\transfer.py sdcard -d 3 -y           # 把包写到 SD 卡固定 LBA

ota 走 YMODEM-1K + USART1 日志旁路；sdcard 走裸块写入 + 回读比对 SHA256。
两条通道都会写外部介质，默认先校验、真要落笔得显式确认。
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
        fail(f"默认包不存在：{bin_path}（先跑 pack.py -t {target}）")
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
        fail(f"找不到包：{bin_path}（先跑 pack.py）")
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

def main(argv: "list[str] | None" = None) -> int:
    ap = argparse.ArgumentParser(
        prog="transfer.py",
        description="下发通道：YMODEM 串口（ota）或 SD 裸块（sdcard）",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog="例：python boot\\scripts\\transfer.py ota COM5 -t boot\n"
               "    python boot\\scripts\\transfer.py sdcard -d 3 -y",
    )
    sub = ap.add_subparsers(dest="cmd", required=True)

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

    args = ap.parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
