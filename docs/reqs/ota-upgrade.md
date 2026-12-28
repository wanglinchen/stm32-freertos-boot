# A/B 双槽与串口升级需求

| 项 | 内容 |
| --- | --- |
| 文档编号 | REQ-OTA-001 |
| 版本 | v1.4（v1.1 补 PVD 中止与恢复模式命令行；v1.2 协议改传整包 + 验签 + boot 自更新 + 升级口可切 USART3；v1.3 增加 SD 卡升级通道；v1.4 SD 卡改为"文件优先 + 裸块回退"；**v1.5 增加 USB（CDC-ACM）通道**） |
| 日期 | 2026-12-19 |
| 适用对象 | `boot`（bootloader）、`runtime`（应用镜像，需配合 R-META-4） |
| 状态 | **已实现**：A/B 双槽、btry 回滚、EEPROM 元数据双副本、YMODEM 整包接收（含验签）、恢复模式、boot 自更新、**SD 卡通道（含 FAT32 文件模式）**。启动链已上板（v1.6/v1.7 固件），SD 与 YMODEM 通道仍待实物验证 |
| 关联需求 | `REQ-LED-001`（灯语/蜂鸣，本需求会修订其中的“加载 3 s 提示”） |

## 1. 背景与目标

改造前：boot 只有**单 app 槽**（`0x08020000`，832 KB）+ staging 区（`0x080E0000`，128 KB），升级路径只有“预置 staging 包 → boot 搬运”。这带来三个硬伤：

1. **单槽没有回滚**：新镜像写进 app 后校验不过，板子只能停在红灯 + 蜂鸣，救不回来；
2. **staging 只有 128 KB**：镜像一旦超过 128 KB 就没法升级，且“先写 staging 再搬到 app”等于同一份数据在 Flash 里存两遍；
3. **没有升级接收端**：必须用 DAP/SWD 才能换固件，现场无法维护。

目标：改成 **A/B 双槽 + 启动失败自动回滚 + 串口 YMODEM 接收**，做到“应用坏了能退回上一版、两槽全坏也能靠一根串口线救回来”。

## 2. 术语

| 术语 | 含义 |
| --- | --- |
| Slot A / Slot B | 两个应用槽，各有一份按自身基址链接的镜像；同一时刻只有一个是“生效槽（active）” |
| btry | 当前生效槽已尝试启动的次数；app 启动成功后必须清零，累计到阈值即判定新镜像不可用 |
| 回滚 | 新槽启动失败达阈值后，boot 把生效槽切回另一个槽 |
| 恢复模式 | 两槽都校验不过时进入的状态，无时限等待升级，用于串口救砖 |
| 包（payload） | 镜像中向量表开始、真正要执行的字节；槽内从 `base + 0x80` 开始 |
| 槽变体 | 同一个 app 源码按不同槽基址链接出的两份 bin（地址不同，字节不能互换） |

## 3. 分区与地址

对齐参考工程（`bak/boot/inc/boot_cfg.h`），扇区边界即为擦除单位：

| 区域 | 扇区 | 起始 | 大小 | 说明 |
| --- | --- | --- | --- | --- |
| boot 运行区 | S0–S3 | `0x08000000` | 64 KB | 本 bootloader 执行区 |
| boot 暂存区 | S4 | `0x08010000` | 64 KB | boot 自更新的收包区（不执行） |
| Slot A | S5–S7 | `0x08020000` | 384 KB | 3×128 KB；payload @ `0x08020080` |
| Slot B | S8–S11 | `0x08080000` | 512 KB | S8–S11 4×128 KB；payload @ `0x08080080` |

- 两槽 payload 起点都是 `base + 0x80`（保留现有 128 B 镜像头，且满足 `SCB->VTOR` 的 128 字节对齐要求）。
- A 槽 384 KB 正好到 `0x0807FFFF`，与 B 槽起点无缝相接，没有空洞。
- **app 升级不需要 staging 区**：接收时直接写非生效槽，写坏也不影响正在运行的镜像。
- **boot 自更新必须有暂存区**：不能边擦边跑，所以 boot 区拆成 64 KB 运行 + 64 KB 暂存；
  四个区域首尾相接，由 `scripts/check_parity.py` 断言。

## 4. A/B 双槽与回滚

| 编号 | 要求 |
| --- | --- |
| R-AB-1 | 片内 Flash 划出两个应用槽（第 3 节），boot 每次启动在两者中选一个生效槽 |
| R-AB-2 | 生效槽的选择依据：元数据里的 `slot` 字段（见 R-META-1）；元数据不可用时按“先 A 后 B”顺序找第一个校验通过的槽 |
| R-AB-3 | 校验内容：镜像头 magic / hdr_ver / `size ≤ 槽容量 - 0x80` / 初始 MSP 落在 SRAM 区间 / Reset 向量落在本槽内且 Thumb 位为 1 / payload 整段 CRC32 与头里一致 |
| R-AB-4 | 生效槽校验通过后，跳转前必须先把 `btry + 1` 落盘，再跳转（顺序不能反，否则“跳进去就崩”的镜像永远只有 0 次记录） |
| R-AB-5 | `btry ≥ 3` 时判定该槽不可用：换另一个槽尝试；另一槽无效则**留在原槽并清零 btry**（避免死循环重启） |
| R-AB-6 | runtime 启动自检通过后必须主动把 `btry` 清零（见 R-META-4）；清零失败不得阻塞应用启动 |
| R-AB-7 | 回滚不搬运字节：两槽镜像按各自基址链接，A 的字节拷到 B 也跑不起来（绝对地址遍布向量表、字面池）。自愈靠“切槽”+“恢复模式”，不靠搬镜像 |

## 5. 串口升级接收（YMODEM）

| 编号 | 要求 |
| --- | --- |
| R-OTA-1 | boot 上电后开一个**升级触发窗口**（默认 400 ms）：窗口内收到字符 `Y` 即进入升级模式，否则正常启动，不阻塞启动路径 |
| R-OTA-2 | 两槽都校验不过时进入**恢复模式**，此时不限时等待 `Y`（不是 400 ms），并在串口上明确提示 |
| R-OTA-3 | 协议采用 YMODEM：`C` 引导、`SOH`(128 B)/`STX`(1024 B) 数据包、CRC16-XMODEM 逐包校验、`EOT` + 空包结束 |
| R-OTA-4 | 头包必须带文件名与十进制字节数；字节数为 0、超过目标区容量、或小于等于镜像头长度时立即中止，不擦任何扇区 |
| R-OTA-5 | **擦除必须发生在发第一个 `C` 之前**（头包 ACK 之后、数据包开始之前），整段擦除预算 ≤ 6 s；擦完再发 `C`，避免主机等 ACK 超时误判 |
| R-OTA-6 | 数据边收边写目标区（从 `base` 起**原样写入，含 128 B 头**）；不得先落 RAM 再整体写（RAM 装不下） |
| R-OTA-7 | 末包按头包 `size`（整包字节数）截断，剩余未用字节**补 `0xFF`** 写入，使"写进 Flash 的字节"与"参与 CRC 的字节"完全一致 |
| R-OTA-8 | 收完后**不回读重算 CRC**，而是直接用 `fml_image_check_vec()` 校验已写入的整包（magic / hdr_ver / size / MSP / Reset 范围 / CRC32 / 验签）；失败则**不修改元数据**，旧槽继续生效 |
| R-OTA-9 | 收帧期间禁止任何日志打印（一帧 1024 B 在 115200 下只有 ~90 ms，而 USART 的 DR 只有 1 字节深）；进度行必须在回 `ACK` 之前打完 |
| R-OTA-10 | 超时与重传：单包 5 s 无新字节 → 回 `NAK` 请求重传，同一包重传 10 次失败 → 中止；整体 120 s 无进展 → 中止 |
| R-OTA-11 | 任何中止路径都必须保证：目标区之外的数据不动、元数据不更新、串口打印原因，然后按 R-LED-15 进入异常灯语或正常启动旧槽 |
| R-OTA-12 | 成功后写元数据（`slot` = 目标槽、`btry = 0`、`seq + 1`），随后**直接跳目标槽**（不必复位，省一次上电时序） |
| R-OTA-13 | **传输内容是"整包"（头 + payload），boot 不再自己造头**：签名必须由打包端计算，现场造头等于把签名作废。旧流程（裸 bin）与 hdr v1 包一律拒绝 |
| R-OTA-14 | 镜像必须验签（`FML_SIGN_REQUIRE=1`）：未签名 / 验签失败都算整体校验失败，走 R-OTA-11 的中止路径 |
| R-OTA-15 | **boot 包走独立目标**：触发字符 `B`（或恢复模式 `bootup`），目标固定为暂存区 S4，向量表校验范围为运行区 `[0x08000000, 0x08010000)`；收完置 pending 后复位，由启动闸门搬运 |
| R-OTA-16 | **升级口可切换**：`build.ps1 -Uart 1|3` 选择 USART1 / USART3，日志与升级口必须同一路；切换只改 `bsl_board.h` 的 `BSL_LOG_UART` |
| R-OTA-17 | **SD 卡是第二条升级通道**：优先按文件取包（卡为 FAT32 时读根目录 8.3 名 `RUNTIME.BIN` / `BOOT.BIN`，只读、不认 LFN/exFAT/子目录），不成立则回落到固定块号（`FML_SD_PKG_LBA`，默认 2048）的裸块；`sdupdate a\|b\|boot` 或上电按住 KEY1 触发 |
| R-OTA-18 | **各通道共用同一套校验**：CRC32 + HMAC-SHA256 验签 + Reset 落点 + 防降级 floor，结论必须一致；不允许任何通道自带一套"宽松校验" |
| R-OTA-19 | **SD 通道的落盘顺序与不动 Flash 的边界**：先整段擦完再逐块"读卡→写 Flash"；包头非法 / 包过大 / 低于 floor / 目标被 WRP 时不得动 Flash |
| R-OTA-20 | **USB 是第三条升级通道**（v1.5）：恢复模式 `usbup a\|b\|boot` 起 CDC-ACM 虚拟串口（OTG_HS + 片内全速 PHY，PB14/PB15），复用 YMODEM 协议与同一套校验；USB 与 SD 的 48 MHz 同源互斥，必须二选一；内核对齐：日志仍走串口，USB 链路只承载协议字节 |
| R-OTA-21 | **恢复命令行必须有入口**（v1.5）：上电 400 ms 窗口内 `R` 进 shell。否则两槽都健康时 `usbup`/`sdupdate`/`sig` 无处可输，通道等于只对"已砖板"可用 |

## 6. 元数据与掉电安全

| 编号 | 要求 |
| --- | --- |
| R-META-1 | 元数据最小集：`slot`（1 B，0=A/1=B）、`btry`（1 B）、`seq`（4 B，每次提交 +1）。镜像长度与 CRC 由镜像头承担，不重复存 |
| R-META-2 | 元数据存 **AT24C02（I2C1，PB6/PB7，从机地址 0x50，256 B）**，两份副本各带 CRC16；读时取 CRC 正确且 `seq` 大的那份，写时只写旧的那份，写完回读比对 |
| R-META-3 | 不允许把 `btry` 放在片内 Flash：每次启动都要 +1，Flash 扇区擦写寿命（~10k 次）会被启动次数直接吃掉；AT24C02 页写寿命 1M 次 |
| R-META-4 | **runtime 侧契约**：启动自检通过后、业务任务起来之前，用同一份 EEPROM 布局把 `btry` 写 0（`seq + 1`）。写失败只记日志、不阻塞启动 |
| R-META-5 | 任意时刻掉电，复位后必须仍能读到一个 CRC 正确的副本（双副本 + CRC16 + 只写旧副本） |

## 7. 时序与参数

| 参数 | 取值 | 说明 |
| --- | --- | --- |
| 升级触发窗口 | 400 ms | 上电后等触发字符的时间；窗口内不打印大段日志 |
| 触发字符 | `Y`（app）/ `B`（boot） | 与 `ota-send.ps1 -Target app\|boot` 一致 |
| 串口 | 115200 8N1，USART1 或 USART3 | 由 `-Uart` 编译期选定（R-OTA-16） |
| USB | 全速 12 Mbps（CDC-ACM 虚拟串口，`SET_LINE_CODING` 只记录不调速） | OTG_HS + 片内 FS PHY，PB14/PB15，HSE 25 MHz→48 MHz（R-OTA-20） |
| SD 卡 | SDIO 1 位（CLK=PC12/CMD=PD2/D0=PC8），400 kHz 认卡 → 12 MHz 读 | 文件优先（FAT32 根目录 8.3 名），否则回落 LBA 2048 裸块（R-OTA-17） |
| SD 读速（预期） | 约 0.6 ms / 512 B 块（CMD17 逐块） | 瓶颈在 Flash 逐字节编程（PSIZE x8），不在卡 |
| 包大小 | 1024 B（`STX`） | 小包 `SOH` 也要能收 |
| 单包超时 / 重传上限 | 5 s / 10 次 | |
| 整体无进展超时 | 120 s | |
| 擦除预算 | ≤ 6 s | 384 KB：S5–S7 3×128 KB；boot 暂存区 64 KB 更快 |
| 传输速率（预期） | ≥ 8 KB/s | 参考工程实测 168 KB / 18.5 s ≈ 9.1 KB/s |
| 整槽升级耗时 | ≤ 60 s（384 KB） | 含擦除与整体校验（校验含 SHA-256，约 0.1 s / 20 KB） |
| btry 回滚阈值 | 3 | 参考工程 `BOOT_TRY_MAX` |

## 8. 与灯语需求（REQ-LED-001）的衔接

本需求引入后，REQ-LED-001 需要同步修订（v1.6）：

| 原条款 | 现状问题 | 建议改法 |
| --- | --- | --- |
| R-LED-11“检测到升级包 → 蓝灯常亮 3 s 作加载提示” | A/B 布局下没有 staging 包，也没有“加载前 3 s”这一步 | 改为“**进入升级/恢复模式 → 蓝灯常亮**，直到接收结束或超时退出” |
| R-LED-12“擦写搬运全程蓝灯常亮” | 搬运环节取消，只剩接收+擦写 | 改为“**YMODEM 接收与擦除期间蓝灯常亮不闪**” |
| 状态总览表 | 没有“恢复模式”“升级中”两行 | 增两行：升级中（蓝常亮）；恢复模式（红常亮 + 蜂鸣 1 声/秒，与异常同灯语，靠串口区分） |
| AC-2 / AC-3 | 判据写的是“3 s 常亮后出现 loading 日志” | 改为“收到 `Y` 后蓝常亮；传输完成后跳新槽；`E000ED08` 读回新槽基址 + 0x80” |

蜂鸣器维持 R-LED-15/16 不变：**只在 boot 异常（含恢复模式、升级失败）鸣叫**，接收过程中静音。

## 9. 验收标准

| 编号 | 验证方法 | 通过判据 |
| --- | --- | --- |
| AC-1 | 两槽都烧好镜像，正常上电 | 跳 A（或元数据指定的槽），`0xE000ED08` 读回 `槽基址 + 0x80`，`btry` 在 app 启动后归 0 |
| AC-2 | 串口推 B 变体镜像（`Y` 触发） | 蓝灯常亮全程、传输完成回读 CRC 通过、元数据 `slot=1/btry=0`、直接跳 B；版本号与镜像头一致 |
| AC-3 | 推一个被截断 4 KB 的镜像 | 旧槽不受影响、元数据不变、串口报 CRC 不符、红灯 1 Hz 闪 + 同频蜂鸣（每周期响 100 ms）；复位后仍正常启动旧槽 |
| AC-4 | 传输到一半拔串口线 | 120 s 内超时退出，目标槽不会被当成有效镜像，旧槽照常启动 |
| AC-5 | 人为把新槽 payload 里改一个字节（CRC 不匹配） | 判定该槽无效 → 直接回旧槽（不消耗 btry）；若通过 CRC 但跳进去立即 HardFault，则 3 次后回滚到旧槽 |
| AC-6 | 把两槽镜像都改坏 | 进恢复模式：红 1 Hz 闪 + 同频蜂鸣、串口提示等 `Y`、**不限时**；推包成功后自动跳新槽 |
| AC-7 | 写元数据过程中拔电（重复 20 次） | 每次复位后都能读到 CRC 正确的副本，不出现“两副本都坏” |
| AC-8 | 记录元数据写入次数 | 一次正常启动只产生 1 次 `btry+1` 提交 + 1 次 app 清零提交；不得在 boot 里反复擦写 |
| AC-9 | 测量 384 KB 整槽升级耗时 | ≤ 60 s，传输速率 ≥ 8 KB/s |
| AC-10 | 对比镜像头与元数据 | `slot` 指向的槽、头里 `size`/`crc32` 与实测一致；两个槽的 payload 起点分别为 `0x08020080` / `0x08080080` |
| AC-11 | 上电 3 次 + 物理断电 3 次 | 每次都稳定跳到同一槽，`seq` 单调递增，`E000ED08` 正确 |

## 10. 非目标

- **不做 A↔B 字节搬运**：双基址下不可行（参考工程已论证并放弃），自愈只靠切槽 + 恢复模式；
- 不做断点续传、USB / 网络升级通道；不做 SD 卡写、目录树、长文件名与 exFAT（只读 FAT32 根目录 8.3 名）；
- 不做非对称签名 / 安全启动（HMAC 对称签名已在 v1.2 落地，见 R-OTA-13/14），防降级下限见 `boot-safety.md` R-SAFE-9；
- 不做“同一 bin 跑两个槽”：每槽必须按自身基址单独链接；
- 不追求升级期间应用继续运行（boot 独占，升级即停机）。

## 11. 待确认项

| 编号 | 问题 | 影响 | 当前假设 |
| --- | --- | --- | --- |
| Q1 | 分区是否照搬参考工程的 **A 384 KB / B 512 KB 非对称**，还是改成对称 384 KB × 2 | 决定链接脚本、擦除顺序、可用容量 | 照搬（已被参考工程实测，且 `--defsym` 双槽链接方式现成） |
| Q2 | 元数据放 **EEPROM**（参考工程做法）还是片内 Flash 单独 meta 扇区 | Flash meta 要占 128 KB 扇区，且 `btry` 频繁写会吃擦写寿命 | EEPROM + 双副本 CRC16（理由见 R-META-3） |
| Q3 | 升级口用 **USART1（PA9/PA10，当前 boot 日志口）** 还是 **USART3（PC10/PC11，参考工程用法）** | 参考工程 README 明确：这块板 J80/J81 跳帽不在时 CH340/USART1 整条链路是死的，所以它改用 USART3 | **v1.2 已决**：两个口都支持，编译期用 `build.ps1 -Uart 1\|3` 选（默认 1）。理由：现场跳帽不可靠时不必改代码；代码路径只差使能位与引脚宏 |
| Q4 | 是否保留现有 **128 B 镜像头**（magic/版本/size/crc32/build_id） | 保留则包自校验、恢复模式下不依赖 EEPROM；去掉则完全对齐参考工程 | 保留 |
| Q5 | runtime 是否接受 R-META-4 的“启动后清 btry”契约 | 需要 runtime 新增最小 I2C + EEPROM 写（约 100 行），否则回滚机制无法闭环 | 接受，作为本需求的必做项 |
| Q6 | 是否增加 **KEY1(PA0) 按住上电进升级** 的触发方式 | 串口 `Y` 需要主机先发字符；按键触发更适合“人拿着板子现场刷” | 暂不做，仅 `Y` + 恢复模式 |
| Q7 | 升级失败后是否要“自动重试一次” | 影响现场体验 | 不自动重试，失败即回旧槽 |

## 12. 追溯（目标落点）

| 需求 | 落点 |
| --- | --- |
| R-AB-1～7 | `boot/apl/boot_main.c`（选槽/回滚/跳转移交）、`boot/fml/fml_image.c`（校验）、`boot/bsl/bsl_flash.c`（按槽地址擦写） |
| R-OTA-1～12 | 新增 `boot/bsl/bsl_ymodem.c/.h`、`boot/fml/fml_ota.c/.h`、`boot/apl/boot_main.c`（触发窗口） |
| R-META-1～5 | 新增 `boot/bsl/bsl_eeprom.c/.h`（AT24C02 页写 + CRC16）、`runtime/bsl/bsl_eeprom.c`（清 btry） |
| 双槽链接 | `runtime/project/stm32f429_runtime.ld`（`DEFINED(__slot_origin)` 兜底 + `--defsym`）、`runtime/Makefile`（`SLOT=a|b`）、`boot/scripts/pack.ps1`、`boot/scripts/mkupdate.py` |
| 主机侧发送工具 | `boot/scripts/ota-send.ps1`（`-Port` / `-Bin` / `-Target app\|boot`，YMODEM 收尾补 `Y`） |

## 13. 参考实现已验证的坑（照抄即可避开）

来自 `D:\Users\Local\stm32-freertos-bak\boot\README.md` 的实测记录：

1. **收帧期间不许打印**：USART 的 DR 只有 1 字节深，一帧 1024 B 只 ~90 ms，插一句日志就会吃掉下一包的包头；
2. **末包要按 size 截断并补 `0xFF`**：否则“host 参与 CRC 的字节”和“Flash 里实际写入的字节”不一致（擦除态是 `0xFF`），CRC 永远对不上；
3. **擦除必须在发 `C` 之前完成**：擦 384 KB 要 5 s 左右，放在数据包中间会被主机当超时；
4. **CRC 必须覆盖真正写进 Flash 的字节**：链接脚本里任何 `align` 造成的填充洞，都会让 host 与 boot 的 CRC 分歧（参考工程为此把 `.dtb` 改成 `.align 2` + `SUBALIGN(4)`）；
5. **跳转前必须关 NVIC/SysTick 并重设 VTOR**，否则新镜像的中断会进旧向量表；
6. **两次真断电验证**：参考工程把 `bootcnt` 从 29 涨到 32、`seq` 从 140 到 142、`btry` 保持 0，证明元数据双副本在掉电下可用。

## 11. 实现记录（v1.0，2026-12-19）

### 11.1 已落地的代码

| 条款 | 实现位置 | 说明 |
| --- | --- | --- |
| R-AB-1 分区 | `boot/fml/fml_image.h` 的 `FML_SLOT_A_*` / `FML_SLOT_B_*` + `fml_slot_t` 槽表 | A 384 KB（S5-7）、B 512 KB（S8-11），staging 取消 |
| R-AB-2/3 选槽 | `boot/apl/boot_main.c` | 元数据指定的槽优先；校验失败直接换槽（不消耗 btry） |
| R-AB-4/5/6 回滚 | 同上 + `boot/fml/fml_meta.c` | `btry ≥ 3` 换槽；另一槽也坏则清零原地重试，避免互踢 |
| R-META-1~5 | `boot/bsl/bsl_eeprom.c` + `boot/fml/fml_meta.c` | 双副本 @0x00/0x80，12 B 记录，CRC16-CCITT，只覆盖较旧副本，写完回读 |
| R-OTA-1 触发 | `boot_main.c` 的 400 ms 窗口 | 收到 `Y` 进升级 |
| R-OTA-2~12 传输 | `boot/fml/fml_ota.c` | YMODEM-1K，逐块 ACK，末块按头部 size 截断，CRC32 按回读数据算 |
| R-AB-7 恢复模式 | `boot_main.c` 的 `recovery_hold()` + `apl/boot_cli.c` | 红常亮 + 蜂鸣 1 声/秒；v1.1 起同一条串口跑命令行（`info`/`slot`/`clear`/`panic`/`upgrade` 等，命令表见 `bootloader.md` 8.3），`Y` 快捷仍有效 |
| R-META-4 app 清 btry | `runtime/bsl/bsl_ota.c`，在 `osl_init()` 之后调用 | 内核起不来就不算成功，回滚判据才成立 |

### 11.2 落实时定下的默认值（原 Q1/Q3/Q5）

- **Q1 分区**：v1.9 起 A/B = 384/512 KB（S4 让给 boot 暂存区），仍是非对称；改对称要牺牲 128 KB 且无收益。
- **Q3 升级口**：**USART1**（PA9/PA10，与日志同口）。日志与传输共用一线，靠上位机"忽略非控制字节"兼容；
  后续要换成 USART3 只需改 `bsl_board.h` 的串口宏 + 上位机端口。
- **Q5 runtime 清 btry**：接受该契约，已实现 `bsl_ota_mark_boot_ok()`；
  调用点在 `osl_init()` 成功之后、创建任务之前。

### 11.3 与需求的偏差（有意为之）

| 项 | 需求写法 | 实现 | 原因 |
| --- | --- | --- | --- |
| 升级包来源 | 上位机推 "128 B 头 + payload" | 上位机只推裸 bin，头由 boot 收完后生成 | 上位机不必知道镜像格式；`mkupdate.py` 仍保留给"预置烧写"用 |
| 块 0 头格式 | 未规定 | `<文件名>\0<size> <ver> <build_id>\0` | 需要 size 才能正确截断末块；版本号随包带过来省一次改代码 |
| 结束阶段 | 未规定 | EOT→NAK→EOT→ACK→'C'→空块 0→ACK | 标准 YMODEM 握手，兼容 sz/lrzsz |
| 失败回退 | 未规定 | 原槽镜像仍在就直接跳回原槽 | 不让板子停在"升级态"等人 |
| 断电次数验证（AC-7） | 20 次 | 未做 | 需上板 |

### 11.4 验证状态

- 编译（v1.6 → v1.7）：v1.6 时 boot `text 23880 B` / `boot.bin 23884 B`（72.9%）；加 FAT32 后现为 `text 26064 B` / `boot.bin 26076 B`（79.6%），`-Uart 3` 变体 26084 B；runtime A/B 槽各 `24444 B`，`__rom_start` 分别为 `0x08020080` / `0x08080080`。
- 布局一致性：`python boot\scripts\check_parity.py` 通过（panic 记录与元数据布局一致、区域不重叠）；把任一侧 magic 改坏能被判出。
- 静态核对：`fml_meta_crc16("123456789")` 与 XMODEM 标准值 `0x31C3` 一致（上位机脚本同算法同结果）。
- **已上板（2026-12-19，见 bootloader.md §8.8）**：整片擦除 + boot/update/update-b 三区烧写均 Verified OK；
  EEPROM 元数据双副本读写、两槽 CRC32 + 验签、`meta: slot=A btry=0 seq=3`、跳转后 runtime 启动并清 btry，全部实测通过。
- **仍待上板**：YMODEM 收包全流程（含坏块重发、超时、末块截断）、AC-7 断电 20 次、boot 自更新整链。

### 11.5 v1.1 增补：PVD 中止升级（2026-12-19）

| 项 | 内容 |
| --- | --- |
| 检查点 | `bsl_flash_erase_sector()` 入口、`bsl_flash_write()` 入口，以及写入循环里每 256 B |
| 阈值 | 2.7 V（`PWR_CR` PLS=5），由 `bsl_pvd_init()` 在 `bsl_time_init()` 之后启用 |
| 返回码 | `-3` = 电压不足（`-1` 参数错、`-2` 硬件超时/错误） |
| 升级侧处理 | `fml_ota.c` 在擦除与写块处判断 `rc == -3` → 打印 `[ota] abort: VDD below PVD threshold`（写失败带 offset），立即放弃整段升级 |
| 不做的事 | 不写元数据、不切槽、不抢救半成品；原槽镜像保持可启动 |
| 状态 | 代码就绪，待上板：可调电源 3.3 V → 2.6 V 缓降，确认中止且旧槽仍能启动 |

### 11.6 v1.2 增补：整包协议 + 验签 + boot 自更新通道（2026-12-19）

| 项 | 内容 |
| --- | --- |
| 协议内容 | 由"裸 bin（boot 现场造头）"改为"整包（头 + payload）"；`fml_ota_receive(const fml_ota_target_t*)` 从 `tgt->base` 起原样写入，末尾整体校验 |
| 破坏性 | 旧流程与 hdr v1 包全部被拒（`bad hdr_ver` -2），上位机必须用新版 `pack.ps1` 打包 |
| 验签 | `mkupdate.py` 用 `fml_sign_key.h` 的密钥算 HMAC-SHA256，写 `sig_alg/sig_len/sig`；boot 在 CRC32 之后验签，失败 -9，未签名 -8 |
| 目标抽象 | `fml_ota_target_t{base,size,first_sector,last_sector,vec_lo,vec_hi,name}` + `fml_ota_target_from_slot()`；app 用槽区间，boot 用暂存区 + 运行区向量范围 |
| boot 通道 | 触发字符 `B`/`b`，恢复模式命令 `bootup`；收完写 pending（EEPROM 0xD0）→ 复位 → `fml_bootota_boot_guard()` 搬运 |
| 窗口保护 | 暂存区被 WRP 保护时 `fml_bootota_receive()` 先打印 `stage S4 is write-protected` 并提示 `protect.ps1 -Action run`，不浪费一次擦除 |
| 脚本 | `pack.ps1 -Target app\|boot`、`ota-send.ps1 -Target app\|boot`（`-Bin` 可省略） |
| 验证 | 两个包均 `--dump` 通过（boot `sig=OK`，app `24572 B` / `sig=OK`）；`check_parity.py` 通过；启动链已上板（§8.8），boot 自更新搬运未上板 |

### 11.7 v1.3 增补：SD 卡升级通道（2026-12-19）

| 项 | 内容 |
| --- | --- |
| 硬件 | 板载 J28 走片内 SDIO：CLK=PC12、CMD=PD2、D0=PC8（D1=PC9 闲置）；**D2/D3 与 USART3 同脚（PC10/PC11），故只跑 1 位模式**——1 位下 SD 与 USART3 可共存，不再互斥 |
| 时钟 | SDIO 需要 48 MHz，而 boot 主频是 HSI 16 MHz：`bsl_board_pll48_init()` 只开 PLL（M=16/N=192/P=2/Q=4 → VCO 192 MHz、Q 出 48 MHz），**不改 SW 切换**，故 SysTick / 串口分频 / YMODEM 超时常数一律不动 |
| 驱动 | `bsl/bsl_sd.{h,c}`（约 350 行，寄存器级）：CMD0→CMD8→CMD55/ACMD41→CMD2→CMD3→CMD9→CMD7，(SDSC) CMD16；认卡 400 kHz、数据 12 MHz；单块 CMD17 + FIFO 轮询（不用 CMD18/CMD12，也不用 DMA）；µs 延时走 DWT CYCCNT |
| 包位置 | 裸块回退：`FML_SD_PKG_LBA`（默认 2048，即 1 MB 偏移）之后的连续块；文件模式（v1.4 增补）：FAT32 根目录的 `RUNTIME.BIN` / `BOOT.BIN`。两者内容都是 `pack.ps1` 打出的同一个整包 |
| 写卡方式 | 产线/现场：`dd if=update.bin of=\\.\PhysicalDriveN bs=512 seek=2048 conv=notrunc`（Windows 用管理员 PowerShell + `Get-Disk` 确认盘号）；或 `boot\scripts\sdcard.ps1` |
| 流程 | 读首块取头 → 校验 magic/hdr_ver/size/不越卡尾 → 比 floor（低则 -9）→ WRP 检查 → PVD → **整段擦完** → 逐块"读卡→写 Flash" → `fml_image_check_vec()` 回读做 CRC32+HMAC+Reset 检查 → 写元数据 |
| 为什么先擦完再读 | 一次扇区擦除耗时 1~2 s，期间取指与 SDIO 中断都无法推进；边擦边读会打乱卡的多块节奏。先擦后读只用一份 512 B 缓冲 |
| 目标选择 | `sdupdate a\|b` 显式指定；`sdupdate boot` 走暂存区；上电按住 KEY1 时自动挑"非当前生效槽"（当前槽能跑就写另一个，坏了就原地刷） |
| 为什么不做"插卡就刷" | 量产台每次上电都触发擦写，会毁掉调试节奏并吃 Flash 寿命；必须按键或敲命令才动 |
| CLI | `sd`（只读：卡类型/容量/包版本与长度）、`sdupdate a\|b\|boot`；`help` 已列 |
| 返回码 | `0` OK / `-1` 无卡 / `-2` 包头非法 / `-3` 包过大 / `-4` 读卡错 / `-5` 电压不足 / `-6` 擦除错 / `-7` 写错 / `-8` 回读校验失败 / `-9` 低于 floor / `-10` 目标被 WRP |
| 体积 | 落地当时：boot `text 23880 B` / `boot.bin 23884 B`（72.9%）；现为 26076 B（79.6%，见 §11.8） |
| 验证 | 两路 UART 变体 0 error 0 warning、`check_parity.py` 通过、v6 boot 包 `crc32=0x718B21D6 sig=OK`；**SD 认卡与升级未上板** |

### 11.8 v1.4 增补：SD 卡文件模式（FAT32 只读，2026-12-19）

| 项 | 内容 |
| --- | --- |
| 动机 | 裸块写法要求现场用 `dd`/产线工具按块写，一线维护没有这个条件；改成"包拷进卡根目录"后，任何一台电脑都能发版 |
| 解析器 | `fml/fml_fat32.{h,c}`（只读）：MBR 分区表 → BPB（校验 `bps==512`、`spc` 为 2 的幂、`root_ents==0`、`fat_sz16==0`、`fat_sz32>0`）→ 根目录扫 8.3 名 → 簇链 → 按块读出；先试"整盘即 FAT32"，再试分区表第一个 FAT32 分区 |
| 不做什么 | 不写、不建目录、不认长文件名（LFN 辅助项直接跳过）、不进子目录、不认 exFAT。理由：现场只需要"放包"，其余能力换不来收益却要 2~3 KB |
| 文件名约定 | app 包 `RUNTIME.BIN`、boot 包 `BOOT.BIN`（根目录，8.3 名，大小写不敏感）。`sdupdate a\|b` 优先 `RUNTIME.BIN`，`sdupdate boot` 优先 `BOOT.BIN`，找不到再互相退让，都没有才回落 LBA 2048 裸块 |
| 新增的安全检查 | **先核 Reset 向量再擦**：从包头后的 payload 前 4 字节取 Reset，必须落在目标区。专门挡"把 `BOOT.BIN` 敲成 `sdupdate a`"——擦除不可逆，必须在擦之前拦下 |
| 错误隔离 | 文件长度小于包头声明的总长 → `bad package header`；簇链断 → `cluster chain corrupt`；越界读一律报错，绝不返回"截断但成功"的数据 |
| 诊断 | `sd` 命令新增一行 `source : file RUNTIME.BIN 24572 B` 或 `source : raw block LBA 2048`，现场一眼看出用的是哪条路 |
| 体积 | `fml_fat32.c` 约 2.1 KB `text` + 1.1 KB `.bss`（两块 512 B 缓冲）；boot 从 23884 B 涨到 **26076 B（79.6%）**，余 **6.5 KB** |
| 验证 | host 侧真镜像单测（MBR 盘 / 超级软盘 / LFN / 断链 / 非 FAT / 对齐与越界全过，读回字节与 python 期望 sha256 一致）；用例清单见 `bootloader.md` §8.9（测试工程 `boot/tests/fat32_host/` 已于 2026-12-28 删除）；新 `boot.bin` 已烧板跑通完整启动链；**插卡实测未做** |
| 过程中查出的两个真缺陷 | ①`chain_at` 顺序读缓存的步数写成 `i = idx`，每簇返回上一簇（长度对、内容全错）；②`name_eq` 只折叠卡上那侧的大小写，调用方传小写就找不到文件。两者都只有跑测试才会现形，详见 `bootloader.md` §8.9 |

### 11.9 v1.5 增补：USB 升级通道（CDC-ACM，2026-12-19）

| 项 | 内容 |
| --- | --- |
| 动机 | 现场常常只有一根 USB 线：板子的调试串口靠 USB 转串口小板，一旦线/小板不在，串口与 SD 两条通道都用不了。板上 J83 本来就能当设备口 |
| 为什么不是 DFU | Win10/11 自带 `usbser.sys`，CDC-ACM 插上就是一个 COM 口，现成 `ota-send.ps1` 一行不改；DFU 要 `dfu-util` + Zadig 或 CubeProgrammer，还要另定地址映射，体积与产线成本都不值（R-OTA-20） |
| 硬件约束 | J83 的 D-/D+ = PB14/PB15（AF12）；`PA11/PA12` 是液晶 R4/R5 不接 USB；VBUS 感知脚 PB13 被 NAND R/B 与 WIFI_EN 占用 → `GCCFG.NOVBUSSENS=1`；只能用 OTG_HS 核 + 片内 FS PHY（`PHYSEL=0`、`FDMOD=1`、`TRDT=9`） |
| 时钟 | `bsl_board_usb48_init()`：HSE 25 MHz → M=25/N=192/P=2/Q=4 = 48 MHz，只开 PLL、不改 `SW`；与 SD 通道的 HSI 版 PLL48 共用寄存器 → **互斥**，`usb` 只读状态 |
| 端点与类请求 | EP0 控制 + EP1 批量双向 64 B + EP2 中断通知（恒 NAK，但描述符必须有）；类请求只实现 `SET/GET_LINE_CODING`、`SET_CONTROL_LINE_STATE`、`SEND_BREAK`，其余 STALL；VID/PID = `0483:5740` |
| 驱动形态 | 全轮询，不开 OTG 中断、不用 DMA（恢复模式本来就是逐字节状态机）；接收环形缓冲 1 KB |
| 复用点 | 协议零复制：`fml_ota.c` 抽出 `link_getc/link_putc/link_flush` + `fml_ota_set_link()`；擦写、CRC、验签、floor、WRP 预检、灯语、元数据切换全部沿用 |
| CLI | `usb`（只读状态/速率/收发包）、`usbup a\|b\|boot`；失败态 `no-clock` / `wait-host` / `core` 三选一，失败会 `bsl_usb_stop()` 后回 shell；上电窗口新增 `R` 进 shell（R-OTA-21） |
| 上位机 | `ota-send.ps1 -Port COMx -NoTrigger`（触发已由 `usbup` 完成，不再发 `Y`/`B`） |
| 本板三个寄存器坑 | ①`GRSTCTL.CSRST` 置 1 后永不自清（恒 `0x80000001`），一置位核心就锁死 → 不写它，用系统复位态；②`RXFFLSH/TXFFLSH` 同样可能挂住 → 清 FIFO 降级为"尽力而为"20 ms；③`GCCFG.PWRDWN=1` 在本板是掉电 → 必须清 0 |
| 体积 | USB 代码约 2.5 KB；同时把全工程从 `-O2` 改 `-Os`（boot 无性能要求），`boot.bin` 从 26076 B 变为 **26732 B（81.7%）**，余约 6 KB |
| 验证 | 台架实机跑通：HSE→48 MHz、OTG 核初始化、`usb` 状态、`usbup a\|b` 的 `wait-host` 超时返回、失败收摊、随后启动链与 runtime 心跳正常。**PC 侧枚举成 COM 口 + 整包 YMODEM 传输未验**（J83 未连 PC） |

### 11.10 v1.9 增补：boot 区扩到 64 KB + 搬运器跟扇区宏（2026-12-20）

| 项 | 内容 |
| --- | --- |
| 动机 | boot 只剩 6 KB 余量，再加任何通道都要先算体积账；同时希望 boot 自更新窗口（擦写时间）与调试余量都更宽 |
| 新分区 | 运行区 S0–S3 = 64 KB（`0x08000000`）、暂存区 S4 = 64 KB（`0x08010000`）、A 槽 S5–S7 = 384 KB（`0x08020000`，payload `0x08020080`）、B 槽 S8–S11 = 512 KB 不变 |
| 代价与保命槽 | A 槽 448 → 384 KB（当前 app 24.8 KB，余量充足）；B 槽一个字节没动，旧 B 镜像始终可启动，是这次重排的兜底 |
| 必须跟改的代码 | ①`fml_bootota.c` 的 RAM 搬运器擦除循环由硬编码"2 个扇区"改成 `FML_BOOT_RUN_SECTOR_FIRST..LAST`——否则 S2/S3 不擦，新 boot 写下去就是半成品；②`bsl_flash.c` 三处 WRP 判定原来 `OPTCR & 掩码` 后与 `0x3/0xF/0xC` 比，实际比的是 bit4..7（恒 0），**永远报"已保护"**，改为 `(OPTCR >> 16) & 0x1F` |
| 工具链跟随 | `pack/flash/protect/provision.ps1`、`mkupdate.py`、`check_parity.py`（新增扇区尺寸与起始地址自洽校验）、`build.ps1` 体积断言 32→64 KB；runtime 的 `BSL_VTOR_BASE`、两个 .ld、Makefile 参数与 `flash.ps1` 同步到 `0x08020080` |
| 新增命令 | `bootpend`：暂存区已有合法 boot 包时置 pending 并复位。串口 YMODEM 的接收态只维持几秒的 `C` 握手，上位机跨进程接力必然错过（实测连败 4 次，`[ota] timeout waiting for sender`），这条命令让 SWD/SD 直写 S4 之后能立刻收尾 |
| 验证 | 上板实测链路：运行区 v1.10 → SWD 写 v1.11 整包到 S4（`verified 27280 bytes`）→ `bootpend` → `copying 27148 bytes from stage to run area` → 重启 banner `v1.11` → `run area already updated, clear pending` → 跳 A 槽、runtime 心跳正常；`info` 显示 A/B 两槽均 `v9 ... sig=ok` |
| 体积 | boot `text 27132 B` / `boot.bin 27148 B`，占 64 KB 运行区的 **41.4%**（余约 38 KB） |
