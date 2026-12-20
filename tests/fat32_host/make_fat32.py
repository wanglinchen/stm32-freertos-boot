#!/usr/bin/env python3
"""生成一个真实的 FAT32 镜像（含 MBR 分区表），用于 host 侧单测 fml_fat32。

刻意包含这些"容易被写错"的情形：
  - MBR 分区表（不是超级软盘），分区起点 2048
  - 每簇 8 扇区（4 KB），文件尾簇不满
  - 根目录里有长文件名（LFN）项 + 8.3 主项（要求解析器跳过 LFN）
  - 根目录里有已删除项（0xE5）、子目录项（attr 0x10）、卷标项
  - 两个文件，簇链从 3 开始（根目录占 2）

用法：
  python3 make_fat32.py            # -> card.img（MBR 分区）
  python3 make_fat32.py floppy     # -> floppy.img（BPB 在 LBA 0）
"""
import hashlib
import struct
import sys

SEC = 512
PART_LBA = 2048
TOTAL_SEC = 32768          # 16 MB 分区
SPC = 8                    # 每簇 4 KB
RSVD = 32
NFAT = 2
FAT_SZ = 256               # 128 KB
ROOT_CLUSTER = 2

LEN_A = 24572              # 与真实 update.bin 同长
LEN_B = 23884              # 与真实 boot.bin 同长


# 载荷必须"按绝对偏移可区分"：周期 256 的花纹在整簇错位（4096 的倍数）下
# 完全看不出差异，会给出假绿。用固定种子的随机流才靠得住。
def payload(seed, n):
    import random
    return random.Random(seed).randbytes(n)


def lfn_checksum(name11):
    s = 0
    for ch in name11:
        s = (((s & 1) << 7) + (s >> 1) + ch) & 0xFF
    return s


def lfn_entries(longname, sfn11):
    """按 13 字符切分生成 LFN 项（正交序，末项带 0x40）。"""
    chk = lfn_checksum(sfn11)
    u = longname.encode('utf-16-le')
    chunks = [u[i:i + 26] for i in range(0, len(u), 26)]
    out = bytearray()
    for idx, c in enumerate(chunks):
        ent = bytearray(32)
        ordinal = idx + 1
        if idx == len(chunks) - 1:
            ordinal |= 0x40
        ent[0] = ordinal
        ent[2] = chk
        ent[11] = 0x0F
        body = bytearray(c)
        fill = b'\x00\x00' if idx == len(chunks) - 1 else b'\xff\xff'
        while len(body) < 26:
            body += fill
        ent[1:11] = body[0:10]     # 5 个 wchar
        ent[14:26] = body[10:22]   # 6 个 wchar
        ent[28:32] = body[22:26]   # 2 个 wchar
        out += ent
    return bytes(out)


def sfn_entry(name11, attr, cluster, size):
    e = bytearray(32)
    e[0:11] = name11
    e[11] = attr
    e[20] = (cluster >> 16) & 0xFF
    e[21] = (cluster >> 24) & 0xFF
    e[26] = cluster & 0xFF
    e[27] = (cluster >> 8) & 0xFF
    struct.pack_into('<I', e, 28, size)
    return bytes(e)


def build(mbr=True, out='card.img'):
    clusters = (TOTAL_SEC - RSVD - NFAT * FAT_SZ) // SPC

    data_a = payload(0xA5A5, LEN_A)
    data_b = payload(0x5A5A, LEN_B)
    ncl_a = (len(data_a) + SPC * SEC - 1) // (SPC * SEC)
    ncl_b = (len(data_b) + SPC * SEC - 1) // (SPC * SEC)

    cl_a = ROOT_CLUSTER + 1
    cl_b = cl_a + ncl_a

    img = bytearray(TOTAL_SEC * SEC)
    base = PART_LBA if mbr else 0

    if mbr:
        img[0:3] = b'\xfa\x33\xc0'
        img[440:444] = struct.pack('<I', 0x1234ABCD)
        e = bytearray(16)
        e[0] = 0x80
        e[4] = 0x0C                       # FAT32 LBA
        struct.pack_into('<I', e, 8, PART_LBA)
        struct.pack_into('<I', e, 12, TOTAL_SEC)
        img[446:462] = e
        img[510:512] = b'\x55\xaa'

    bs = bytearray(SEC)
    bs[0:3] = b'\xeb\x58\x90'
    bs[3:11] = b'mkfs.fat'
    struct.pack_into('<H', bs, 11, SEC)          # 每扇区字节
    bs[13] = SPC                                 # 每簇扇区
    struct.pack_into('<H', bs, 14, RSVD)         # 保留扇区
    bs[16] = NFAT                                # FAT 份数
    struct.pack_into('<H', bs, 17, 0)            # 根目录条目 = 0（FAT32 特征）
    struct.pack_into('<H', bs, 19, 0)
    bs[21] = 0xF8
    struct.pack_into('<H', bs, 22, 0)            # FAT16 大小 = 0（FAT32 特征）
    struct.pack_into('<H', bs, 24, 63)
    struct.pack_into('<H', bs, 26, 255)
    struct.pack_into('<I', bs, 28, PART_LBA)
    struct.pack_into('<I', bs, 32, TOTAL_SEC)
    struct.pack_into('<I', bs, 36, FAT_SZ)
    struct.pack_into('<I', bs, 44, ROOT_CLUSTER)
    struct.pack_into('<H', bs, 48, 1)            # FSInfo
    struct.pack_into('<H', bs, 50, 6)            # 备份引导扇区
    bs[64] = 0x80
    bs[66] = 0x29
    struct.pack_into('<I', bs, 67, 0x20261219)
    bs[71:82] = b'NO NAME    '
    bs[82:90] = b'FAT32   '
    bs[510:512] = b'\x55\xaa'
    img[base * SEC:base * SEC + SEC] = bs
    img[base * SEC + 6 * SEC:base * SEC + 7 * SEC] = bs

    fat = bytearray(FAT_SZ * SEC)
    struct.pack_into('<I', fat, 0, 0x0FFFFFF8)
    struct.pack_into('<I', fat, 4, 0x0FFFFFFF)
    struct.pack_into('<I', fat, ROOT_CLUSTER * 4, 0x0FFFFFFF)     # 根目录单簇
    for i in range(ncl_a):
        c = cl_a + i
        struct.pack_into('<I', fat, c * 4, 0x0FFFFFFF if i == ncl_a - 1 else c + 1)
    for i in range(ncl_b):
        c = cl_b + i
        struct.pack_into('<I', fat, c * 4, 0x0FFFFFFF if i == ncl_b - 1 else c + 1)
    for k in range(NFAT):
        off = (base + RSVD + k * FAT_SZ) * SEC
        img[off:off + len(fat)] = fat

    data_lba = base + RSVD + NFAT * FAT_SZ
    rd = bytearray()
    rd += sfn_entry(b'NO NAME    ', 0x08, 0, 0)                  # 卷标
    rd += sfn_entry(b'DELETED TXT', 0x20, 1, 0)                  # 下面会置 0xE5
    rd += lfn_entries('update-long-name', b'UPDATE  BIN')        # LFN 项，应被跳过
    rd += sfn_entry(b'UPDATE  BIN', 0x20, cl_a, len(data_a))
    rd += sfn_entry(b'SUBDIR     ', 0x10, 9, 0)                  # 子目录，应被跳过
    rd += sfn_entry(b'BOOT    BIN', 0x20, cl_b, len(data_b))
    rd[32] = 0xE5
    roff = (data_lba + (ROOT_CLUSTER - 2) * SPC) * SEC
    img[roff:roff + len(rd)] = rd

    aoff = (data_lba + (cl_a - 2) * SPC) * SEC
    img[aoff:aoff + len(data_a)] = data_a
    boff = (data_lba + (cl_b - 2) * SPC) * SEC
    img[boff:boff + len(data_b)] = data_b

    with open(out, 'wb') as f:
        f.write(img)

    with open(out + '.expect', 'w') as f:
        f.write('UPDATE.BIN %d %d %s\n' % (len(data_a), ncl_a, hashlib.sha256(data_a).hexdigest()))
        f.write('BOOT.BIN %d %d %s\n' % (len(data_b), ncl_b, hashlib.sha256(data_b).hexdigest()))
    print('wrote %s: %d sectors, %d clusters, cluster %d B' %
          (out, TOTAL_SEC, clusters, SPC * SEC))
    print('  fat_lba=%d data_lba=%d cl_a=%d cl_b=%d' %
          (base + RSVD, data_lba, cl_a, cl_b))


if __name__ == '__main__':
    if len(sys.argv) > 1 and sys.argv[1] == 'floppy':
        build(mbr=False, out='floppy.img')
    else:
        build(mbr=True, out='card.img')
