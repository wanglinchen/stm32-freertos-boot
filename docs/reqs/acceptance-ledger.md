# bootloader 硬件验收台账

- 版本：boot v1.13（跳板 + 双副本、恢复模式重试上限、副本健康窗口，镜像 v23）+ runtime v12（健康确认窗口 + IWDG 基准修正）
- 日期：2026-12-21（复核轮 + 副本健康窗口 + 免人工上板轮；§2.2 为 2026-12-20）
- 板卡：野火 F429 挑战者 V2（STM32F429IGT6）
- 工具：OpenOCD + CMSIS-DAP、COM6 @115200 8N1、`scripts/transfer.py ota`

## 0. 结论速览

| 类别 | 条目 | 结论 |
| --- | --- | --- |
| 代码级可自证 | 启动链、选槽、回滚、元数据双副本、PVD、floor、验签、四条升级通道 | 本轮实测通过 |
| 串口 YMODEM 升级 | 端到端发 24996 B → 校验 → 跳转 | **本轮修复后首次真正通过**（详见 §1） |
| floor 预检（v1.11） | 降级包在擦除前被拒、`-Force` 绕过预检但启动仍被拦 | 三种情形均上板实测，见 §2 末四行 |
| 灯语 / 蜂鸣 | 颜色、频率、时长 | 只能人眼人耳判定，见 §3 待人工打勾项 |
| 断电类 | `por` 复位源、掉电中断写 | 需人工拔电，见 §3 |
| v1.11 上板验证轮 | 功能清单 42 项"未上板"逐项上板 | 验掉 23 项（含 CRC/签名双闸门、3 次崩溃回滚、恢复模式驻留），其余 19 项差硬件或需人工，见功能清单"上板验证"列 |
| v1.13 免人工上板轮 | 17 项"未上板"里不需要人工参与的 10 项 | **全部通过**（SD 认卡/时钟/命令、panic 两步提交、panic 死循环、串口短超时、蓝灯 1 Hz、跳转前绿灯、boot 不碰 IWDG、boot OTA 中途掉电），详见 §2.5；余 7 项需卡上镜像、欠压/写失败、人耳、option byte |

## 1. 本轮修掉的 3 个缺陷（都是"静默成功"型）

### D-1　OTA 收包全程没解锁 Flash，擦写被硬件丢弃却报成功

`bsl_flash_erase_sector()` / `bsl_flash_write()` 只写 `FLASH_CR`，不管 `LOCK` 位；
`fml_ota.c` 是唯一没有调用 `bsl_flash_unlock()` 的路径（`fml_sdupdate.c`、`fml_bootota.c`
都自己解锁，所以这个洞只在串口/USB 通道上暴露。

现象：串口升级打印 `[ota] erasing B ...` / `erase done`，但 SWD 直读 `0x08080000`
内容一字未变（`544f4f42 00010002 00006124 74793775`），即擦除指令被 LOCK 拦掉、
`flash_wait_done()` 又没报错，整条链路"走完流程但一个字节没落盘"。

修法：`fml_ota_receive()` 拆成"解锁包装 + `ota_receive_body()` 本体"，收包无论成功
失败都在出口重新上锁，不用在十几个 `return` 上手工补锁。

验证：同一 `Y` 触发后 `0x08080000`/`0x080DFFF0` 全为 `ffffffff`，擦除真实生效。

### D-2　`link_flush()` 自调用，UART 链路进升级就进死循环

```c
} else {
    link_flush();          /* 应该是 bsl_uart_rx_flush() */
}
```

改为 `bsl_uart_rx_flush()`。该函数在 `fml_ota_receive()` 入口被调用，
一旦编译器不做尾部调用优化就会挂死在收包前。

### D-3　块 0 后多发一个 `'C'` + 半帧残字节，导致块号错位

- `fml_ota.c` 在 ACK 头部后又发一次 `send_crc_request()`，上位机把这个 `'C'`(0x43)
  当成"重发本块"，块 0 反复重传。
- `recv_block()` 超时早退时把半帧残字节留在缓冲区，下一块从错位处解析，
  现象是块 2 起被永久 NAK，最后 `[ota] short image: got 1024 of 24996`。

修法：头部只回 ACK；`recv_block()` 每条失败路径先 `link_flush()` 丢掉半帧；
`transfer.py ota` 块 0 后收不到 `'C'` 时按 ACK 直接发数据（不再抛异常）。

## 2. 本轮实测记录

| 项 | 动作 | 结果 |
| --- | --- | --- |
| SAFE AC-1 写保护查询 | `secure.py protect query` + DAP 读 `0x40023C14` | 两边一致 `OPTCR=0x0FFFAAED`、`RDP=level 0`、`nWRP[4:0]=0x1F` |
| SAFE AC-9 脚本干跑 | `secure.py protect enable --dry-run` | 仅打印 tcl 与命令行，未接触硬件 |
| SAFE AC-5 复位源 | OpenOCD `reset run` | `reset cause: pin\|sft`（pin ✓ sft ✓；iwdg 已验；por 待人工断电） |
| SAFE AC-6 复位源不残留 | 连做 5 次复位 | 5 次均 `pin\|sft`，无残留 `por`（RMVF 已清） |
| SAFE AC-11 防降级 | CLI `floor 9` | `floor: refuse, no slot has v9 (best v1)`，下限未变 |
| LED AC-2 升级窗口 | 400 ms 窗口发 `Y` | 进 `upgrade mode, target slot B`，擦除后回 `C` |
| 串口升级端到端 | `trigger-ota.ps1` + `transfer.py ota -b update-b.bin` | `[ota] done: v1 payload=24868 crc=0x74793775 sig=ok` → `upgrade ok, rebooting` |
| A/B 回滚（B 无效） | 擦空 B 后复位 | `slot B: invalid` → `boot slot A attempt 1/3` → 运行 A → `attempt counter cleared` |
| 双槽健康 | CLI `info` | A `ok v1 crc=0x660A3ADA sig=ok`、B `ok v1 crc=0x74793775 sig=ok`、`meta slot=A btry=0` |
| 长跑稳定 | 连续监听 30 s | heartbeat 1→26 连续 `ok`，无 fault/panic |
| 故障蜂鸣到看门狗 | boot `faulttest` / runtime 注入 `0x1000FFF4` | 两侧均约 6 s 后 `reset cause: pin\|iwdg` 并自动恢复（2026-12-21 修正 IWDG 基准后实测 5.83 s / 5.84 s，见 §2.3；修正前仅 3.70 s） |
| 收包前 floor 预检（v1.11） | `floor 9` 后发 v1 包（`update-b.bin`） | `[ota] reject: pkg v1 < floor v9, slot untouched`，槽 B crc 仍 `0x74793775` |
| 预检的 `-Force` 逃逸 | 同上加 `-Force` | `warning: force=1, floor precheck skipped` → 写入成功 → 重启 `slot B: v1 below floor v9, rejected` → 切回 A |
| 预检放开后正常升级 | `floor 0` 后发 v1 包 | `[ota] erase done` → `done: v1 ... sig=ok` → `meta: slot=B` → 从 B 起 runtime |
| 擦除顺序调整回归 | 同上（擦除已移到块 0 之后） | 全流程无 NAK/错位，耗时与调整前一致（擦除落在等 ACK 窗口内） |
| 板上镜像自证（v1.11 轮） | `help` 里查 `faulttest` + OpenOCD `dump_image 0x08000000` | 板上未见该串 → 板上是旧产物（版本号对、内容不对），重烧后恢复；同类核查应作为验证前置 |
| runtime 注入链失效（v1.11 轮） | 写 `0x20000068=0xDEADBEEF` 后静置 24 s | 无任何故障日志 → `app_fault_pending()` 无消费者，原"已验证"结论作废 |
| runtime 故障灯语 + 蜂鸣到 IWDG | 写 CCM `0x1000FFF4=0xFA000001` | `runtime fault: code=0xfa000001, red led 1 Hz, beeping until wdt reset` → heartbeat `FAULT` → `reset cause: pin\|iwdg`（**v1.7 起文案改为 `yellow led 1 Hz + beep`，见下方两行**） |
| v1.7 boot 故障灯语（GPIO 采样） | 恢复 shell `faulttest` + 运行态读 `GPIOH/GPIOI->ODR` | `H=1800`(红亮)/`H=1C00`(全灭) 各约 500 ms；`I=0800` 只在红亮段首点；日志 `red 1 Hz + beep, until watchdog reset (6 s)`；6 s 后 IWDG 复位 |
| v1.7 runtime 故障灯语（GPIO 采样） | 写 CCM `0x1000FFF4=1` + 同上采样 | `H=1000`(R+G=黄)/`H=1C00` 交替；`I=0800` 与黄亮同相；日志 `yellow led 1 Hz + beep`；3 s 后 IWDG 复位、重启后心跳 `ok` |
| panic 记录落盘 | 写 CCM `0x1000FFF0=1` 后复位 | `[HAL][panic] PANIC: fault injection: panic path` → 下次 boot `last panic: count=1 slot=B pc=0x08080539` |
| 崩溃计入回滚（3 次阈值） | 写 CCM `0x1000FFF0=3` | btry 0→1→2→3，每轮 `boot slot B attempt N/3` → `rollback: slot B tried 3 times without clearing btry` → `slot A attempt 1/3` → `boot ok, attempt counter cleared` |
| CRC 篡改包被拒 | `t-crc.bin`（payload 翻字节、头 crc 不动） | `erasing A` → `verify failed after write: crc32 mismatch` → `upgrade failed=0xFFFFFFFB` |
| 签名篡改包被拒 | `t-sig.bin`（payload 翻字节 + 头 crc 重算为 `0xbf44973d`） | `verify failed after write: signature mismatch` → `upgrade failed=0xFFFFFFFB`；证明 CRC 与 HMAC 是两道独立闸门 |
| 恢复模式驻留 | 进 `R` 后静置 110 s | 仍在 `boot>`，无自动重启 |
| shell 内直接 upgrade | shell 输入 `upgrade` | `upgrade: entering ymodem` → `upgrade mode, target slot A` → `[ota] waiting for package header ...` |
| 元数据清除退化 | CLI `clear` 后复位 | `clear: done` → `meta: none (EEPROM missing or blank), default to slot A`，`seq` 从 1 重建 |
| 槽内容恢复 | `update.bin` 写 `0x08020000`（含 128 B 头） | `mdw` 读到 `544f4f42 00090002 000060e4 e2861b66` → `slot A: v9 ok` |
| USART3 升级口（`BSL_LOG_UART=3`） | 改 `bsl_board.h` 后 `build.py`，接 COM5（FTDI） | 日志与升级口同在 USART3，行为与 USART1 版一致 |
| USART3 窗口触发 | 400 ms 内发 `Y` | `upgrade mode, target slot B` |
| USART3 端到端（A 槽） | `ota-send -Port COM5 -ResetVia openocd` | `[ota] done: v9 payload=24804 crc=0xE2861B66 sig=ok` → `upgrade ok, rebooting` |
| USART3 端到端（B 槽） | 同上，包换 `update-b.bin` | `[ota] done: v5 payload=24960 crc=0x6E301474 sig=ok` |

### 2.1 v1.12 跳板 + boot 双副本（2026-12-20，F429 挑战者 V2，CMSIS-DAP）

| 用例 | 操作 | 实测 |
| --- | --- | --- |
| 一次性迁移 | `flash.py migrate` | 三步 `Verified OK`（B@`0x08010000`→跳板@`0x08000000`→A@`0x08004000`）；复位后 `[jumper] S0 resident` → `pick A reason=1` → `jump 0x0800928D` → boot v1.12 → app，runtime heartbeat 正常 |
| 跳板记录优先 | 复位观察 | `rec slot=B btry=0 seq=13` → `pick B reason=1` → `jump 0x080152A9` |
| 跳板无记录 | CLI `bootclear` 后复位 | `rec none` → `pick A reason=3`（同版本取 A） |
| 副本头损坏 | 擦 S1（整段 A 头）后复位 | `A ... invalid (magic)` → `pick B`，启动链完整 |
| 副本 payload 半写 | 擦 S2（A 的 payload 中间）后复位 | `A ... invalid (crc32)` → `pick B`，启动链完整 |
| boot 自更新（写非活动副本） | 跑在 A 上，`ota-send -Port COM5 -Target boot` 推 B 包 | `target copy B @0x08010000 (active is A)` → `done: v15 payload=29156 crc=0x8F8E43FA sig=ok` → `new copy committed, rebooting` → 跳板 `B v15` → `pick B`；**A 全程未擦** |
| WRP jumper 档 | `secure.py protect jumper` → 新会话 `secure.py protect query` | `nWRP[4:0]=0x1E`（S0 已保护、A/B 可写）；`flash.py jumper` 烧 S0 报 WRPERR 失败，`flash.py boota` 仍 `Verified OK` |
| 写保护日志三态 | 复位 | `[boot] wrp: jumper S0 frozen, copies A/B writable`（不再误报 not fully protected） |
| 恢复模式 | 400 ms 窗口发 `R`，进 shell | `bootinfo` → `active: B (from record, btry=0 seq=23)`、`copy A/B ok v16 crc` 与构建一致；`sig` 列出 app/slot 与 boot 两副本四个签名；`bootclear` → `record cleared, jumper falls back to version` |
| 错副本包被拒（T7） | 跑在 A 上推 A 包 / 跑在 B 上推 B 包 | `[ota] reject: package is linked for the RUNNING image (reset 0x08009384), target untouched` → `failed=FML_SD_ERR_ACTIVE (-11)`；`jumper` 复查两份副本完好，**一个扇区都没擦** |
| 正确副本包（回归） | 跑在 B 上推 A 包 | `erasing A` 出现在首块判归属之后 → `done: v19 payload=29812 crc=0xE2FA2215 sig=ok` → `copy A v19 ready` → 切记录 → 复位 `rec slot=A` → `pick A reason=1` |

### 2.2 故障自恢复补强（2026-12-20，boot v21 / runtime v11）

| 用例 | 操作 | 实测 |
| --- | --- | --- |
| 健康确认窗口（SAFE AC-16） | 正常复位，抓 COM6 16 s | `ota meta: slot=B attempt=1` → `health check armed (10 s before btry is cleared)` → 心跳 1…9 → 第 10 拍前 `healthy after 10 s, attempt counter cleared`；下次 boot 读 `btry=0` |
| 三次启动期崩溃回滚（SAFE AC-17） | `0x1000FFF0` 写 10，复位连抓 30 s | `attempt 1/3` → `2/3` → `3/3` 每轮 `[HAL][panic] PANIC: fault injection: panic path`；第 4 次复位 `rollback: slot B tried 3 times without clearing btry` → `boot slot A attempt 1/3` → A 槽 `boot ok, attempt counter cleared` |
| 恢复模式重试上限（SAFE AC-18） | 擦掉两槽首扇区（`flash erase_sector 0 5 5` / `0 8 8`）造成双槽无效，复位连抓 95 s | `recovery attempt 1/5` … `5/5`，每轮 `fault: beeping until watchdog reset` + 6 s IWDG（`reset cause: pin|iwdg`）；第 6 次 `give up auto-retry (6/5), red led keeps blinking, waiting for manual recovery`，之后**不再复位** |
| 超限后静音（GPIO 采样） | 停在 give up 态，OpenOCD 采 `GPIOH->ODR` / `GPIOI->ODR` 30 点，100 ms 间隔 | `H=1800`（红亮）/ `H=1C00`（全灭）各约 500 ms 交替、`I=0000` 全程为低 = 蜂鸣不响 |
| 恢复后回归 | 重打 `update.bin`（槽 a v11）→ `flash.py a` / `flash.py b` → 复位 | 两槽均 v11（A crc `0x55A35036` / B crc `0x2EF57790`），跳 B、健康窗口过后 `attempt counter cleared`，恢复计数在跳转前清零 |


### 2.3 复核轮：IWDG 超时基准修正（2026-12-21，boot v22 / runtime v12）

逐项回读代码核对功能清单时发现：故障态"6 s 看门狗复位"实际只有 **3.7 s**。
实测方法与结果：

| 用例 | 操作 | 实测 |
| --- | --- | --- |
| boot 故障态超时 | 恢复 shell 发 `faulttest`，串口逐行打时间戳 | `fault test: red 1 Hz + beep, until watchdog reset (6 s)` → 起算 `+52 ms`、复位 `+5882 ms`（≈5.83 s）→ `reset cause: pin\|iwdg`。**修正前同一用例为 3.70 s** |
| runtime 故障态超时 | OpenOCD `reset halt` → `mww 0x1000FFF4 1` → `resume` | `runtime fault: code=0x00000001, yellow led 1 Hz + beep, until wdt reset` → 心跳 1…5 打 `FAULT 0x00000001` → 约 5.84 s 复位 `reset cause: pin\|iwdg` → 下一轮心跳恢复 `ok`（注入单元自减为 0，自动恢复） |
| 双副本 v22 回归 | `pack -Target boot -Ver 22` → `flash -Mode boota` / `bootb` → 复位 | 跳板 `A/B base=… v22 ok size=30420 reset=0x0800956D/0x0801556D` → `pick A` → boot → `slot A v12 crc=0x25EA6B1E` / `slot B v12 crc=0x5EBC4CB8` → 跳 B → `healthy after 10 s, attempt counter cleared` |

根因（boot 与 runtime 两份 `bsl_wdt_start_fault()` 同错）：

1. `IWDG_PR` 写的是**分频编码**（0=/4、1=/8、2=/16、3=/32、4=/64），旧代码注释按"PR=32 → 1 kHz"却写 `4`，实际 500 Hz；
2. `IWDG_RLR` 只有 12 位（≤4095），旧代码按 1 ms/tick 写 5999，硬件截断成 1903 → 1903 × 2 ms ≈ 3.8 s，与实测 3.70 s 完全对上。

修法：统一按 2 ms/tick（`WDT_PRESC_CODE=4`、`WDT_TICK_MS=2`，RLR=2999），并加两条
`_Static_assert` 钉住"能被 2 ms 整除"和"≤4096 tick"，避免以后再踩 12 位上限。
同轮还修掉两处构建/清理问题：`project/Makefile` 的 `SRCS` 漏了 `fml/fml_bootslot.c`
（用 make 构建会 `undefined reference`）、删掉已无人引用也不参与编译的 `fml/fml_loader.c/h`。

### 2.4 boot 副本健康窗口（2026-12-21，boot v1.13 / 镜像 v23）

原实现把 `fml_bootslot_clear_btry()` 放在 `main()` 第一屏，等于只要副本能进 main 就清计数，
"进得来但跑不完"的副本永远换不掉。v1.13 把清零点挪到两个决策点：跳转 runtime 前、
`boot_recovery_enter()` 内。验证用硬件断点制造"跑不完"：

| 用例 | 操作 | 实测 |
| --- | --- | --- |
| 正常路径清 | 复位一次 | 跳转前清；下次复位跳板读 `rec slot=A btry=0 seq=135` |
| 跑不完会累积 | OpenOCD 在 `fml_meta_commit`（A 副本 `0x0800763C`）下硬件断点，`reset halt` + `bp` + `resume` 连拦 3 次 | 第 4 次复位 `rec slot=A btry=3 seq=140` → `pick B reason=2 btry->1 seq->141` → `jump 0x08015571`，banner 由副本 B 打 `v1.13`。v1.12 下同一手法 btry 恒为 0 |
| 换过去能稳住 | 再复位 | `rec slot=B btry=0 seq=142` → `pick B reason=1` → boot B 跳 runtime → `health check armed` → 心跳 1…2 |
| 不误触 app 回滚 | 同上（断点选在 meta 提交之前） | 三次拦截期间 app 元数据 btry 恒为 0，槽位与回滚状态未变 |
| 恢复模式仍清 | 代码路径 | `boot_recovery_enter()` 开头清 btry：能进恢复模式说明校验流程跑完了，不该被跳板当坏副本换走（否则两槽皆坏的救砖场景会在 6 次复位后被切走） |

### 2.5 免人工上板轮：17 项里的 10 项（2026-12-21，boot 镜像 v23 / runtime v12）

功能清单里 17 项"未上板"按"是否必须有人在板前参与"拆开：6 项纯自动、3 项需临时改码或重烧、
8 项必须人工。前面 10 项（含序号 59 的掉电注入）本轮全部上板跑完，**没有一项需要人工在场**。

| 序号 | 功能项 | 手法 | 实测 |
| --- | --- | --- | --- |
| 28 | SDIO 1 位卡驱动 | 恢复 shell 敲 `sd` | `card : sdhc/sdxc blocks=15613952`（约 7624 MB，1-bit mode）；CMD0/8/55/41/2/3/9/7 全链走通，CMD17 读到 FAT32 引导区 `fat32 ok part=2048 spc=8 root_cl=2`。**板上本来就插着一张 7.6 GB SDHC 卡**，此前"板上未插卡"的判断是错的 |
| 29 | SDIO 只开 PLL48 | `sd` 后 `halt` 读寄存器 | `RCC_PLLCFGR=0x04003010`（M=16 / N=192 / P=2 / Q=4、PLLSRC=HSI）、`RCC_CFGR.SW` 仍指 HSI、`RCC_APB2ENR=0x810`（含 bit11 SDIOEN）、`RCC_DCKCFGR2=0`（SDIOSEL=0 → PLL48CK）、`SDIO->POWER=0x03`、`SDIO->CLKCR=0x10A`（CLKEN=1、WIDBUS=0） |
| 33 | `sd` / `sdupdate` | `sd`、`sdupdate a` | `sd` 打印卡信息 + `package : bad package header` + `diag: root has no file entry`；`sdupdate a` 打印 `[sd] target slot A @0x08020000` → `[sd] error: bad package header (LBA 1024)` → `failed=0xFFFFFFFE`（-2），随后 `fallback to slot B` 正常启动——**失败路径不挂死、不 brick** |
| 42 | panic 两步提交 | B 槽 `0x080833B6`（补 magic 那一步）下断点，命中即 `reset` | 重启后 boot 无 `last panic` 行、`panic` 回读 `none`（连读三次一致）；对照组不打断点则 `last panic: count=1 slot=A`。半条记录被判无效，不是因为没写进去 |
| 44 | panic 后可切死循环 | `APP_PANIC_REBOOT` 临时置 0 重编（25008 B）烧 B 槽 | 注入 panic 后 5 s 无新 banner、`pc=0x08080522`（`panic_stop` 的 `b .`）、`GPIOH->ODR=0x1C00` 三灯全灭。**实测没有红灯**，原表述按实测改；随后改回 1 重编 25116 B、`flash -Mode b` Verified OK 复原 |
| 48 | 串口短超时 | COM6 触发 `upgrade`，COM5（USART3）发块 0 后主动停发 | 60.7 s 后 `[ota] stalled` → `upgrade failed=0xFFFFFFFD`（-3）→ 回正常流程；阈值即 `FML_YMD_START_MS=60000` |
| 49 | 蓝灯 1 Hz | `reset run` 后每 20 ms 采 `GPIOH->ODR` 共 160 点 | t=278→1310 ms：蓝亮 `0x0C00` 502 ms / 全灭 `0x1C00` 468 ms，展示窗口 1032 ms，满足"≥1 s 且至少一个完整亮灭周期" |
| 50 | 跳转前绿灯 | 同一次采样 | t=2182–2496 ms 出现 `0x1400` 绿亮 314 ms，t=2528 ms 起进 runtime 的 `0x1400/0x1C00` 交替。代码 `FML_GREEN_SHOW_MS=300`，原"3 s 常亮"系笔误 |
| 55 | boot 不碰 IWDG | boot 恢复 shell 与 runtime 正常态各读一次 | boot 全程 `IWDG->PR=0`、`RLR=0x0FFF`（复位默认）、`SR=0`；runtime 正常态同样 `0xFFF`。runtime 只在故障态武装（`PR=4` / `RLR=2999`）且武装后不再喂 |
| 59 | boot 自身 OTA 中途掉电 | 当前跑副本 A，`bootup` 向非活动副本 B 传 4 块（4096/30552 B）后 `reset` 模拟掉电 | 复位后跳板 `A v23 ok` / `B invalid (crc32)` → `pick A` 正常启动 v1.13，未变砖；随后 `flash -Mode bootb` 重烧恢复，A/B 均 v23 ok、`btry=0` |

本轮同时纠正的三处文档口径（功能清单同轮改）：

- 序号 50 的"跳转前 3 s 常亮" → 实测与代码均为 300 ms；
- 序号 44 的"关中断死循环 + 红灯" → 实测三灯全灭（灯保持崩溃瞬间状态）；
- 序号 55 的"runtime 初始化完成后自行启动并持续喂狗" → 实际只在故障态武装且不喂。

序号 59 这里做的是**单点**掉电注入（传输约 13% 处），`boot-recovery.md §10` 的八点掉电矩阵仍未做。
取证脚本均为一次性 PowerShell / Tcl（采样 `GPIOH->ODR`、断点注入、COM5 传输），跑完即弃，未入库。

## 3. 只能人工判定的项（请在板前逐条打勾）

| 项 | 怎么测 | 期望 |
| --- | --- | --- |
| LED AC-1 | 上电观察 boot 阶段（GPIO 采样已证 502 ms 亮 / 468 ms 灭，人眼只做最终确认） | 蓝灯 1 Hz 闪 |
| LED AC-2（视觉部分） | 进升级后看灯 | 蓝灯转常亮（接收全程不闪） |
| LED AC-3 | 正常启动后看灯（runtime 侧已采到 `0x1400/0x1C00` 交替） | 绿灯 1 Hz 闪 |
| LED AC-7 | 进恢复模式（按 `R` 或两槽皆无效） | `R` 主动进：红灯常亮 + 只「嘀」一声；两槽皆无效：**红 1 Hz 闪 + 蜂鸣同频** |
| LED AC-8 | 故障注入后听声音 | **黄灯（R+G）1 Hz 闪**，每 1 s 只在灯亮开头响 1 声（占空比 10%）、音量不刺耳，约 6 s 后看门狗复位（两侧同基准，2026-12-21 修正并实测 5.8 s） |
| LED AC-12（新增） | `faulttest` 与 `0x1000FFF4=1` 各看一次 | 红闪 = boot 故障、黄闪 = runtime 故障，**颜色能一眼分开** |
| SAFE AC-2 | 直接拔电再上电 | `reset cause` 出现 `por` |
| SAFE AC-13 | 升级中途拔电 | 旧槽仍可用，元数据不半写 |

## 4. 遗留

- `transfer.py ota` 结束阶段仍会读到 boot 的 `'C'`（`空块未 ACK（0x43）`告警），
  只是告警不影响结果；如需彻底对齐，可在 EOT 握手后不再补 `'C'`。
- 等块 0 期间设备每秒重发 `'C'`，上位机可能把它读成"响应"——`transfer.py ota` 里已按
  "跳过 `'C'`、只在 ACK/NAK/超时才处理"处理；第三方终端（SecureCRT 等）不受影响（它们自己就是发送方）。
- 写保护：v1.12 已上板验证 **jumper 档**（`nWRP=0x1E`，S0 冻结、A/B 可写，boot OTA 仍可用）。
  `-Action enable`（S0-S4 全保护）会在关掉 boot OTA 的同时把 boot 自己锁死，只在量产出厂时收口。
  开发期回到全可写：`secure.py protect disable`。
- `secure.py protect` 写选项字节时必须先清 `OPTCR.OPTLOCK`（bit0），否则 `mww` 只改寄存器镜像：
  同一会话读回"成功"，换新会话就从 flash 重载成旧值。脚本已修，并在写后检查 `FLASH_SR.WRPERR`。
- **D-4（v1.12 上板新发现）boot 自身 OTA 先擦后判，错包会毁掉唯一备份副本**：
  `fml_ota` 原来在块 0（只有文件名和长度）之后就擦目标副本，而"这个包给谁链接的"要看首块数据里的
  Reset。于是跑在 A 上推 A 包时，B 先被擦成灰、再在整包校验里报 `reset out of range`——备份没了。
  → 擦除下移到首块到手之后，按包内 Reset（payload+4、清 Thumb 位）判归属：落在活动副本区间直接拒
  `FML_SD_ERR_ACTIVE (-11)`，落在两区间之外拒 `-8`，两条都**未擦除**。SD 路径本来就是这个语义。
  顺带把 `transfer.py ota` 失败后的日志抓取补齐（原来 CAN 之后直接退出，拒绝原因被截掉）。
- `transfer.py ota` 在 boot 升级完成后会读到"空块未 ACK（0xFFFFFFFF）"——设备此时已经在 reboot，
  末尾判定仍为 ok。属告警噪音，不影响结果。
