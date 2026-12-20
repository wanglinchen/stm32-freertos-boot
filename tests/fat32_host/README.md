# fml_fat32 host 单测

固件里的 FAT32 只读解析器（`boot/fml/fml_fat32.c`）与硬件无关：只要给它一个
"读 512 B 块"的回调就能跑。所以可以在 PC 上用一个真镜像把解析路径全部走一遍，
不必上板。

## 跑法（Linux / WSL / msys64 + python3 + gcc）

```sh
cd boot/tests/fat32_host
python3 make_fat32.py                                    # 造 card.img（带 MBR 分区表）
gcc -std=c11 -O2 -Wall -Wextra -o t_fat32 test_fat32.c ../../fml/fml_fat32.c
./t_fat32 card.img
sha256sum dump-update.bin dump-boot.bin && cat card.img.expect   # 两侧哈希必须一致
```

## 覆盖的用例

| 用例 | 期望 |
|---|---|
| 带 MBR 分区的 FAT32（4 KB 簇） | mount 成功，`part_lba=2048` |
| 超级软盘（BPB 在 LBA 0，无分区表） | `python3 make_fat32.py floppy` + `./t_fat32 floppy.img`，`part_lba=0` |
| 根目录里的长文件名（LFN）项 | 跳过辅助项，按 8.3 主项命中 |
| 已删除项 0xE5 / 卷标 / 子目录项 0x10 | 跳过，不误命中 |
| 24572 B / 23884 B 两个文件（尾簇不满） | 读出字节与 python 侧 sha256 完全一致 |
| 512 B 逐块读 | 块数与 `ceil(size/512)` 一致 |
| 非对齐/跨簇/乱序读 | 与顺序读逐字节相同 |
| 越过文件末尾 | 返回 `FML_FAT_ERR_IO`，绝不返回半块数据 |
| 断链（某簇的 FAT 项被清零） | 返回 `FML_FAT_ERR_CORRUPT`，不静默短读 |
| 全零盘（非 FAT32） | mount 返回 `FML_FAT_ERR_NOMOUNT` |

## 两个曾经踩到的坑（用例就是这么来的）

1. **簇链缓存的 off-by-one**：顺序读时用"上一簇"缓存加速，前进步数写成
   `i = idx` 会让每一簇都返回上一簇，读出来的长度对、内容全错。
2. **测试花纹退化成假绿**：最初用 `(i*31+7)&0xFF` 这种周期 256 的载荷，
   整簇错位（4096 是 256 的整数倍）时字节完全一样，sha256 竟然也对得上。
   现在改用固定种子的随机流，错位立刻暴露。

断链用例必须单独起进程跑（`./t_fat32 broke.img broken`），因为 FAT 扇区在
同一个进程里有缓存，先读过同一扇区就测不出"从卡上重新取"。
