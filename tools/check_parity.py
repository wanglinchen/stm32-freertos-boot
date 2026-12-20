#!/usr/bin/env python3
"""核对 boot 与 runtime 两份"同一布局"的宏定义是否一致。

为什么需要这个脚本：
    EEPROM 里的元数据（0x00/0x80）和 panic 记录（0xE0）被两个独立镜像各写了
    一份实现——boot 没有 HAL、runtime 有 HAL，代码没法共享，只能靠约定。
    这种"靠约定"的重复最容易在改一版时只改一边，表现是 boot 读出来一串垃圾，
    而且要到板子上才发现。用脚本在提交前卡一下，比上板试便宜得多。

检查项：
    1. panic 记录：magic / 地址 / 长度 / CRC 覆盖范围 / kind 编码
    2. OTA 元数据：magic / 两个副本地址 / 记录长度

用法：
    python boot/tools/check_parity.py [仓库根]
退出码 0 = 一致；1 = 有差异（会打印具体项）。
"""

import re
import sys
from pathlib import Path


def parse_defines(path: Path) -> dict:
    """从 C 头文件里抽出 `#define NAME   value` 的常量（跳过函数式宏）。"""
    out = {}
    text = path.read_text(encoding="utf-8", errors="replace")
    for m in re.finditer(r"^#define\s+([A-Z_][A-Z0-9_]*)\s+([^/\n]+)", text, re.M):
        name, value = m.group(1), m.group(2).strip()
        if "(" in name:
            continue
        out[name] = value.rstrip()
    return out


def norm(value: str) -> str:
    """把 0xE0 / 0xE0U / 224 归一成同一个整数字符串。"""
    v = value.strip().rstrip("uUlL")
    try:
        return str(int(v, 0))
    except ValueError:
        return v


CHECKS = [
    # (说明, boot 文件, boot 宏, runtime 文件, runtime 宏)
    ("panic magic",      "boot/fml/fml_panic.h", "FML_PANIC_MAGIC",     "runtime/bsl/bsl_panic.h", "BSL_PANIC_MAGIC"),
    ("panic 地址",        "boot/fml/fml_panic.h", "FML_PANIC_ADDR",      "runtime/bsl/bsl_panic.h", "BSL_PANIC_ADDR"),
    ("panic 记录长度",    "boot/fml/fml_panic.h", "FML_PANIC_REC_SIZE",  "runtime/bsl/bsl_panic.h", "BSL_PANIC_REC_SIZE"),
    ("panic CRC 覆盖",    "boot/fml/fml_panic.h", "FML_PANIC_CRC_SPAN",  "runtime/bsl/bsl_panic.h", "BSL_PANIC_CRC_SPAN"),
    ("meta magic",       "boot/fml/fml_meta.h",  "FML_META_MAGIC",      "runtime/bsl/bsl_ota.c",  "META_MAGIC"),
    ("meta 副本 0",       "boot/fml/fml_meta.h",  "FML_META_COPY0",      "runtime/bsl/bsl_ota.c",  "META_COPY0"),
    ("meta 副本 1",       "boot/fml/fml_meta.h",  "FML_META_COPY1",      "runtime/bsl/bsl_ota.c",  "META_COPY1"),
    ("meta 记录长度",     "boot/fml/fml_meta.h",  "FML_META_REC_SIZE",   "runtime/bsl/bsl_ota.c",  "META_REC_SIZE"),
]

KINDS = ["HARDFAULT", "MEMMANAGE", "BUSFAULT", "USAGEFAULT",
         "ASSERT", "PANIC", "IRQ", "STACK", "HEAP"]


def main(argv):
    root = Path(argv[1]) if len(argv) > 1 else Path(__file__).resolve().parents[2]
    boot = root
    cache = {}

    def defines(rel):
        if rel not in cache:
            cache[rel] = parse_defines(boot / rel)
        return cache[rel]

    bad = 0
    for label, bfile, bname, rfile, rname in CHECKS:
        bv = defines(bfile).get(bname)
        rv = defines(rfile).get(rname)
        if bv is None or rv is None:
            print(f"[FAIL] {label}: 宏缺失（{bname}={bv} / {rname}={rv}）")
            bad += 1
            continue
        if norm(bv) != norm(rv):
            print(f"[FAIL] {label}: boot {bname}={bv} != runtime {rname}={rv}")
            bad += 1

    bd = defines("boot/fml/fml_panic.h")
    rd = defines("runtime/bsl/bsl_panic.h")
    for k in KINDS:
        bv = bd.get(f"FML_PANIC_KIND_{k}")
        rv = rd.get(f"BSL_PANIC_KIND_{k}")
        if bv is None or rv is None:
            print(f"[FAIL] panic kind {k}: 宏缺失")
            bad += 1
        elif norm(bv) != norm(rv):
            print(f"[FAIL] panic kind {k}: boot={bv} runtime={rv}")
            bad += 1

    # panic 记录 / 元数据 / 版本下限 / boot 升级记录不能互相重叠
    pm = int(norm(bd.get("FML_PANIC_ADDR", "0")), 0)
    psz = int(norm(bd.get("FML_PANIC_REC_SIZE", "0")), 0)
    md = defines("boot/fml/fml_meta.h")
    c0 = int(norm(md.get("FML_META_COPY0", "0")), 0)
    c1 = int(norm(md.get("FML_META_COPY1", "0")), 0)
    msz = int(norm(md.get("FML_META_REC_SIZE", "0")), 0)

    fd = defines("boot/fml/fml_floor.h")
    faddr = int(norm(fd.get("FML_FLOOR_ADDR", "0")), 0)
    fsz = int(norm(fd.get("FML_FLOOR_REC_SIZE", "0")), 0)

    botd = defines("boot/fml/fml_bootota.h")
    baddr = int(norm(botd.get("FML_BOOTOTA_PEND_ADDR", "0")), 0)
    bsz = int(norm(botd.get("FML_BOOTOTA_PEND_SIZE", "0")), 0)

    spans = [(c0, c0 + msz, "meta#0"), (c1, c1 + msz, "meta#1"), (pm, pm + psz, "panic"),
             (faddr, faddr + fsz, "floor"), (baddr, baddr + bsz, "boot-pending")]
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

    # 记录长度的自洽性：CRC 覆盖范围不能超过记录本身
    if fsz and int(norm(fd.get("FML_FLOOR_CRC_SPAN", "0")), 0) > fsz:
        print("[FAIL] floor: CRC 覆盖范围大于记录长度")
        bad += 1
    if bsz and int(norm(botd.get("FML_BOOTOTA_PEND_CRC_SPAN", "0")), 0) > bsz:
        print("[FAIL] boot-pending: CRC 覆盖范围大于记录长度")
        bad += 1

    # boot 运行区 / 暂存区 / app 槽的地址与扇区必须自洽且不重叠
    im = defines("boot/fml/fml_image.h")
    run = int(norm(im.get("FML_BOOT_BASE", "0")), 0)
    run_sz = int(norm(im.get("FML_BOOT_RUN_SIZE", "0")), 0)
    stg = int(norm(im.get("FML_BOOT_STAGE_BASE", "0")), 0)
    stg_sz = int(norm(im.get("FML_BOOT_STAGE_SIZE", "0")), 0)
    a = int(norm(im.get("FML_SLOT_A_BASE", "0")), 0)
    a_sz = int(norm(im.get("FML_SLOT_A_SIZE", "0")), 0)
    b = int(norm(im.get("FML_SLOT_B_BASE", "0")), 0)
    b_sz = int(norm(im.get("FML_SLOT_B_SIZE", "0")), 0)
    if run + run_sz != stg:
        print(f"[FAIL] 分区：boot 运行区 0x{run:X}+0x{run_sz:X} 未紧邻暂存区 0x{stg:X}")
        bad += 1
    if stg + stg_sz != a:
        print(f"[FAIL] 分区：boot 暂存区 0x{stg:X}+0x{stg_sz:X} 与 A 槽 0x{a:X} 之间有空隙或重叠")
        bad += 1
    if a + a_sz != b:
        print(f"[FAIL] 分区：A 槽 0x{a:X}+0x{a_sz:X} 未紧邻 B 槽 0x{b:X}")
        bad += 1
    if b + b_sz > 0x08100000:
        print("[FAIL] 分区：B 槽越过 1 MB Flash 末尾")
        bad += 1

    # 扇区编号与尺寸必须对得上 F429 的物理扇区表（S0-S3=16K，S4=64K，S5-S11=128K），
    # 否则擦除会跨到隔壁分区（例如把暂存区 S4 当 16 KB 擦，只擦了 1/4）。
    def _f4_sec_size(idx):
        if idx <= 3:
            return 0x4000
        if idx == 4:
            return 0x10000
        return 0x20000

    def _span(first_key, last_key):
        f = int(norm(im.get(first_key, "0")), 0)
        l = int(norm(im.get(last_key, "0")), 0)
        return f, l, sum(_f4_sec_size(i) for i in range(f, l + 1))

    for (label, first_key, last_key, base, size) in (
        ("boot 运行区", "FML_BOOT_RUN_SECTOR_FIRST", "FML_BOOT_RUN_SECTOR_LAST", run, run_sz),
        ("boot 暂存区", "FML_BOOT_STAGE_SECTOR_FIRST", "FML_BOOT_STAGE_SECTOR_LAST", stg, stg_sz),
        ("A 槽", "FML_SLOT_A_SECTOR_FIRST", "FML_SLOT_A_SECTOR_LAST", a, a_sz),
        ("B 槽", "FML_SLOT_B_SECTOR_FIRST", "FML_SLOT_B_SECTOR_LAST", b, b_sz),
    ):
        f, l, sz = _span(first_key, last_key)
        if sz != size:
            print(f"[FAIL] 分区：{label} 扇区 S{f}-S{l} 合计 0x{sz:X} 与声明的大小 0x{size:X} 不一致")
            bad += 1
        start = 0x08000000
        for i in range(0, f):
            start += _f4_sec_size(i)
        if start != base:
            print(f"[FAIL] 分区：{label} 起始扇区 S{f} 的地址 0x{start:X} 与声明基址 0x{base:X} 不一致")
            bad += 1

    # 镜像头结构：magic 头长 128、签名字段偏移与 mkupdate.py 必须一致
    hdr_size = int(norm(im.get("FML_IMG_HDR_SIZE", "0")), 0)
    if hdr_size != 128:
        print(f"[FAIL] 镜像头长度 {hdr_size} != 128（mkupdate.py / fml_image_hdr_t 会错位）")
        bad += 1
    tool = (boot / "boot/tools/mkupdate.py")
    if tool.is_file():
        ttext = tool.read_text(encoding="utf-8", errors="replace")
        m = re.search(r"^HDR_SIZE\s*=\s*(\S+)", ttext, re.M)
        if not m or int(m.group(1), 0) != hdr_size:
            print(f"[FAIL] mkupdate.py 的 HDR_SIZE 与 fml_image.h 的 {hdr_size} 不一致")
            bad += 1
        m = re.search(r"^SIG_OFF\s*=\s*(\d+)", ttext, re.M)
        if not m or int(m.group(1)) != 32:
            print("[FAIL] mkupdate.py 的 SIG_OFF 与 fml_image_hdr_t 的 sig@32 不一致")
            bad += 1

    if bad:
        print(f"parity: {bad} 项不一致")
        return 1
    print("parity: ok（panic / OTA 元数据 / floor / boot-pending 布局一致，区域不重叠，"
          "分区首尾相接，镜像头与打包脚本对齐）")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
