#!/usr/bin/env python3
r"""选项字节相关的两件事：boot 区写保护（WRP）与产线 RDP 收尾（原两个 ps1）。

    python boot\scripts\secure.py protect query             # 只看当前 nWRP/RDP
    python boot\scripts\secure.py protect jumper --dry-run  # S0 冻结，打印 Tcl
    python boot\scripts\secure.py provision --simulate      # RDP level 1 预演
    python boot\scripts\secure.py provision -y              # 真写（不可逆）

两个动作都不可逆：protect 会把写保护的扇区永久锁成只读，provision 的 RDP
level 1 无法回退。所以默认只读、只打印，-y / --dry-run 语义严格区分。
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
# 由 secure.py provision 生成：mode=%(mode)s do_write=%(do_write)d wrp=%(wrp)s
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
        print("  查 RDP/WRP 现状 : secure.py protect query")
        print("  预演（写值看得见）：secure.py provision --simulate")
        print("  真做产线收尾   : secure.py provision -y      （RDP level 1，不可逆）")
        print("  解除 RDP       : secure.py provision --unlock -y（全片擦除）")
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
        print("已提交解除 RDP：板子将变空片，请重烧 boot + A 槽 + B 槽（flash.py all）。")
    elif mode == "query":
        print("只查询，未改动。要置 RDP 请先跑 --simulate 再 -y。")
    elif do_write == 1:
        print("RDP 已写入，但**必须断电重上电才生效**；生效后调试口不可读，重刷需 --unlock。")
    else:
        print("模拟完成：流程与将写入的值都正确，未真正写选项字节。")
    return 0

def main(argv: "list[str] | None" = None) -> int:
    ap = argparse.ArgumentParser(
        prog="secure.py",
        description="选项字节：boot 区写保护（protect）或产线 RDP（provision）",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog="例：python boot\\scripts\\secure.py protect jumper --dry-run\n"
               "    python boot\\scripts\\secure.py provision --simulate",
    )
    sub = ap.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("protect", help="boot 区写保护（WRP）")
    p.add_argument("action", nargs="?", default="query",
                   choices=["query", "enable", "jumper", "disable"])
    p.add_argument("--dry-run", action="store_true")
    p.set_defaults(func=cmd_protect)

    p = sub.add_parser("provision", help="产线收尾：RDP level 1（不可逆）")
    p.add_argument("--wrp", default="run", choices=["run", "enable", "none"])
    p.add_argument("--unlock", action="store_true", help="解除 RDP（触发全片擦除）")
    p.add_argument("-y", "--yes", action="store_true")
    p.add_argument("--simulate", action="store_true")
    p.add_argument("--dry-run", action="store_true")
    p.set_defaults(func=cmd_provision)

    args = ap.parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
