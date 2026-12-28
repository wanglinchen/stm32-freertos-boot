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
    python boot/scripts/check_parity.py [仓库根]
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

    botd = defines("boot/fml/fml_bootslot.h")
    bs0 = int(norm(botd.get("FML_BOOTSLOT_COPY0", "0")), 0)
    bs1 = int(norm(botd.get("FML_BOOTSLOT_COPY1", "0")), 0)
    bsz = int(norm(botd.get("FML_BOOTSLOT_SIZE", "0")), 0)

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

    # 记录长度的自洽性：CRC 覆盖范围不能超过记录本身
    if fsz and int(norm(fd.get("FML_FLOOR_CRC_SPAN", "0")), 0) > fsz:
        print("[FAIL] floor: CRC 覆盖范围大于记录长度")
        bad += 1
    if bsz and int(norm(botd.get("FML_BOOTSLOT_CRC_SPAN", "0")), 0) > bsz:
        print("[FAIL] boot-slot: CRC 覆盖范围大于记录长度")
        bad += 1
    if bsz and bsz != 12:
        print(f"[FAIL] boot-slot: 记录长度 {bsz} != 12（结构体与 EEPROM 布局会错位）")
        bad += 1
    # 0x10 / 0x90 两个副本必须落在不同 EEPROM 页（8 B 页）：12 B 记录必然跨页，
    # 地址差必须是 8 的整数倍，否则两次跨页写入会踩到同一页。
    if bsz and (bs0 % 8) != 0:
        print(f"[FAIL] boot-slot#0 地址 0x{bs0:X} 未按 8 B 页对齐")
        bad += 1
    if bsz and (bs1 % 8) != 0:
        print(f"[FAIL] boot-slot#1 地址 0x{bs1:X} 未按 8 B 页对齐")
        bad += 1

    # 五段 Flash 分区必须首尾相接、顺序固定、不越界（v1.12 布局）
    im = defines("boot/fml/fml_image.h")
    jmp = int(norm(im.get("FML_JUMPER_BASE", "0")), 0)
    jmp_sz = int(norm(im.get("FML_JUMPER_SIZE", "0")), 0)
    ba = int(norm(im.get("FML_BOOT_A_BASE", "0")), 0)
    ba_sz = int(norm(im.get("FML_BOOT_A_SIZE", "0")), 0)
    bb = int(norm(im.get("FML_BOOT_B_BASE", "0")), 0)
    bb_sz = int(norm(im.get("FML_BOOT_B_SIZE", "0")), 0)
    a = int(norm(im.get("FML_SLOT_A_BASE", "0")), 0)
    a_sz = int(norm(im.get("FML_SLOT_A_SIZE", "0")), 0)
    b = int(norm(im.get("FML_SLOT_B_BASE", "0")), 0)
    b_sz = int(norm(im.get("FML_SLOT_B_SIZE", "0")), 0)
    hdr_size = int(norm(im.get("FML_IMG_HDR_SIZE", "0")), 0)

    if jmp != 0x08000000:
        print(f"[FAIL] 分区：跳板必须从 0x08000000 起（复位向量所在），实际 0x{jmp:X}")
        bad += 1
    chain = [("跳板", jmp, jmp_sz), ("boot A", ba, ba_sz), ("boot B", bb, bb_sz),
             ("A 槽", a, a_sz), ("B 槽", b, b_sz)]
    for (n0, a0, s0), (n1, a1, _s1) in zip(chain, chain[1:]):
        if a0 + s0 != a1:
            print(f"[FAIL] 分区：{n0} 0x{a0:X}+0x{s0:X} 与 {n1} 0x{a1:X} 之间有空隙或重叠")
            bad += 1
    if b + b_sz > 0x08100000:
        print("[FAIL] 分区：B 槽越过 1 MB Flash 末尾")
        bad += 1
    # boot A 是 48 KB 硬上限（S1-S3 只有三段 16 KB，S0 被跳板独占）。
    # 这里断言的是"声明的大小"本身，payload 还要再减 128 B 头。
    if ba_sz != 0x0000C000:
        print(f"[FAIL] 分区：boot A 必须正好 48 KB（S1-S3 独占），实际 0x{ba_sz:X}")
        bad += 1
    if bb_sz != 0x00010000:
        print(f"[FAIL] 分区：boot B 必须正好 64 KB（S4 独占），实际 0x{bb_sz:X}")
        bad += 1
    for label, base, size in chain[1:]:
        if size <= hdr_size:
            print(f"[FAIL] 分区：{label} 大小 0x{size:X} 装不下 {hdr_size} B 镜像头")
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
        ("跳板", "FML_JUMPER_SECTOR_FIRST", "FML_JUMPER_SECTOR_LAST", jmp, jmp_sz),
        ("boot A", "FML_BOOT_A_SECTOR_FIRST", "FML_BOOT_A_SECTOR_LAST", ba, ba_sz),
        ("boot B", "FML_BOOT_B_SECTOR_FIRST", "FML_BOOT_B_SECTOR_LAST", bb, bb_sz),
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

    # 链接地址必须和头文件的分区一致。
    # 三份镜像（副本 A / 副本 B / S0 跳板）共用 hal/stm32f429.ld，脚本里只有
    # __FLASH_ORIGIN / __FLASH_LEN 两个符号、没有默认值，具体数值由
    # scripts/build.ps1 的 --defsym 传进去，所以这里核的是 build.ps1。
    # 这一条最容易漏：改了 fml_image.h 忘了改 build.ps1，产物会链到上一版的地址，
    # 编译照样成功、烧进去才发现向量跑到别的副本里。
    lds = boot / "boot" / "hal" / "stm32f429.ld"
    build_ps1 = boot / "boot" / "scripts" / "build.ps1"

    def _ps_size(expr):
        e = re.sub(r"(\d+)\s*[Kk][Bb]?", lambda x: str(int(x.group(1)) * 1024), expr)
        e = re.sub(r"(\d+)\s*[Mm][Bb]?", lambda x: str(int(x.group(1)) * 1024 * 1024), e)
        try:
            return int(eval(e, {"__builtins__": {}}, {}))
        except Exception:
            return None

    if not lds.is_file():
        print("[FAIL] 缺少共用链接脚本 hal/stm32f429.ld")
        bad += 1
    else:
        lt = lds.read_text(encoding="utf-8", errors="replace")
        if not re.search(r"ORIGIN\s*=\s*__FLASH_ORIGIN\s*,\s*LENGTH\s*=\s*__FLASH_LEN", lt):
            print("[FAIL] hal/stm32f429.ld 的 FLASH 不是 ORIGIN=__FLASH_ORIGIN / LENGTH=__FLASH_LEN")
            bad += 1

    if not build_ps1.is_file():
        print("[FAIL] 缺少 boot/scripts/build.ps1，无法核对链接地址")
        bad += 1
    else:
        bt = build_ps1.read_text(encoding="utf-8", errors="replace")
        want = {"a": (ba, ba_sz, "副本 A"), "b": (bb, bb_sz, "副本 B")}
        for key, (base, size, label) in want.items():
            m = re.search(rf"^\s*{key}\s*=\s*@\{{\s*Max\s*=\s*\([^)]*\)\s*;\s*Base\s*=\s*"
                          rf"(0x[0-9A-Fa-f]+)\s*;\s*Origin\s*=\s*(0x[0-9A-Fa-f]+)\s*;\s*Len\s*=\s*\(([^)]*)\)",
                          bt, re.M)
            if not m:
                print(f"[FAIL] build.ps1 里读不出{label}的 Base/Origin/Len")
                bad += 1
                continue
            g_base, g_origin, g_len = int(m.group(1), 0), int(m.group(2), 0), _ps_size(m.group(3))
            want_origin = base + hdr_size
            want_len = size - hdr_size
            if g_base != base:
                print(f"[FAIL] {label}：build.ps1 Base 0x{g_base:X} 应为 0x{base:X}")
                bad += 1
            if g_origin != want_origin:
                print(f"[FAIL] {label}：build.ps1 __FLASH_ORIGIN 0x{g_origin:X} 应为 0x{want_origin:X}（基址+128 B 头）")
                bad += 1
            if g_len != want_len:
                print(f"[FAIL] {label}：build.ps1 __FLASH_LEN 0x{g_len or 0:X} 应为 0x{want_len:X}（副本大小-128 B 头）")
                bad += 1
        # S0 跳板：地址就是分区基址，长度就是整段（前面没有镜像头）
        m = re.search(r"--defsym,__FLASH_ORIGIN=(0x[0-9A-Fa-f]+).*?"
                      r"--defsym,__FLASH_LEN=(\d+)", bt, re.S)
        if not m:
            print("[FAIL] build.ps1 里读不出 S0 的 __FLASH_ORIGIN / __FLASH_LEN")
            bad += 1
        else:
            if int(m.group(1), 0) != jmp:
                print(f"[FAIL] 跳板：build.ps1 __FLASH_ORIGIN 0x{int(m.group(1), 0):X} 应为 0x{jmp:X}")
                bad += 1
            if int(m.group(2)) != jmp_sz:
                print(f"[FAIL] 跳板：build.ps1 __FLASH_LEN 0x{int(m.group(2)):X} 应为 0x{jmp_sz:X}")
                bad += 1

    # 镜像头结构：magic 头长 128、签名字段偏移与 mkupdate.py 必须一致
    if hdr_size != 128:
        print(f"[FAIL] 镜像头长度 {hdr_size} != 128（mkupdate.py / fml_image_hdr_t 会错位）")
        bad += 1
    tool = (boot / "boot/scripts/mkupdate.py")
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

    # SD 裸块落点：三处必须同一个数
    #   project/boot_defconfig  <- 真源（build.ps1 转 -D 编进固件，sdcard.ps1 写卡时读它）
    #   fml/fml_sdupdate.h      <- host 单测不带 -D，用的是头里的 #ifndef 默认值，
    #                              两者不一致时"单测测的是 1024、固件跑的是别的"，最难查
    #   scripts/sdcard.ps1      <- 不能再自己留一个默认值（原先是 1024，改 defconfig 后会偷偷错位）
    defcfg = boot / "boot/project/boot_defconfig"
    sd_hdr = boot / "boot/fml/fml_sdupdate.h"
    sd_ps1 = boot / "boot/scripts/sdcard.ps1"
    cfg_lba = None
    if not defcfg.is_file():
        print("[FAIL] 缺少 boot/project/boot_defconfig（功能宏真源）")
        bad += 1
    else:
        m = re.search(r"^FML_SD_PKG_LBA=(\d+)\s*$",
                      defcfg.read_text(encoding="utf-8", errors="replace"), re.M)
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
    if sd_ps1.is_file():
        pm = re.search(r"\[int\]\$Lba\s*=\s*(\d+)", sd_ps1.read_text(encoding="utf-8", errors="replace"))
        if not pm:
            print("[FAIL] sdcard.ps1 读不出 -Lba 的默认值（应为 0 = 取 defconfig）")
            bad += 1
        elif int(pm.group(1)) != 0:
            print(f"[FAIL] sdcard.ps1 的 -Lba 默认值仍是 {pm.group(1)}，应改为 0 并从 boot_defconfig 读取")
            bad += 1
    else:
        print("[FAIL] 缺少 scripts/sdcard.ps1")
        bad += 1

    if bad:
        print(f"parity: {bad} 项不一致")
        return 1
    print("parity: ok（panic / OTA 元数据 / floor / boot 槽记录布局一致，区域不重叠，"
          "跳板-bootA-bootB-A槽-B槽 首尾相接，镜像头与打包脚本对齐，SD 落点三处同源）")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
