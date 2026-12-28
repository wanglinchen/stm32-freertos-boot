# bootloader 能力矩阵与后续路线

| 项 | 内容 |
| --- | --- |
| 更新日期 | 2026-12-20 |
| 对应当前实现 | boot **v1.12（已上板验证 2026-12-20）**：跳板 S0 16 KB + boot A 48 KB（S1-S3）+ boot B 64 KB（S4），`boot-a.bin`/`boot-b.bin` 各 29812 B（副本 A 的 60.8%）；日志 USART1 / 升级口 USART3 |
| 用途 | 回答“还差什么、为什么差、下一步做什么”，避免每次重新盘点 |
| 设计文档 | `docs/design/boot-recovery.md`——跳板 + boot 双副本，代码与脚本已落地（v1.12），静态验证全绿 |

## 1. 已经具备

| 能力 | 位置 | 备注 |
| --- | --- | --- |
| 最小初始化（HSI 16 MHz、SysTick 1 ms、GPIO/USART/EEPROM） | `bsl/bsl_board.c` | 有意不用 HSE，晶振坏了 boot 也能起 |
| 串口日志 115200 + 带超时收字节 | `bsl/bsl_uart.c` | 默认 USART1 PA9/PA10，可切 USART3；YMODEM 复用同一路 |
| RGB 三色灯 + 有源蜂鸣器 | `bsl/bsl_led.c`、`bsl/bsl_buzzer.c` | PH10/11/12 低电平亮；PI11 高电平响 |
| 镜像校验（magic/版本/长度/MSP/Thumb/Reset 范围/CRC32/**验签**） | `fml/fml_image.c` | `fml_image_strerror()` 统一给失败原因；`check_vec` 支持 boot 包 |
| **A/B 双槽分区与槽表** | `fml/fml_image.h` | A=384 KB（S5-7）、B=512 KB（S8-11） |
| **跳板 S0 16 KB + boot 双副本（A 48 KB S1-3 / B 64 KB S4）** | `hal/stm32f429.ld`（三份镜像共用，地址由 boot.py build 的 `--defsym` 传）、`fml/fml_image.h`、`fml/fml_bootslot.c` | 五段首尾相接、ld 与宏一致由 `boot.py parity` 守 |
| **选槽 / btry 回滚 / 两槽皆坏进恢复模式** | `apl/boot_main.c` | `btry ≥ 3` 换槽；另一槽也坏则清零原地重试 |
| **EEPROM 元数据双副本（CRC16 + seq）** | `bsl/bsl_eeprom.c`、`fml/fml_meta.c` | AT24C02 @ I2C1；只覆盖较旧副本，写完回读 |
| **串口 YMODEM-1K 接收（传整包，直接写目标区）** | `fml/fml_ota.c` | 擦→收→原样写→整体校验（含验签），不再自己造头 |
| **上位机发送脚本（无第三方依赖）** | `scripts/boot.py ota` | 原生 SerialPort；`-Target app\|boot` 决定发 `Y` 还是 `B` |
| **runtime 侧“启动成功”清 btry** | `runtime/bsl/bsl_ota.c` | `osl_init()` 之后清零，回滚判据的另一半 |
| 跳转清理（NVIC/SysTick/VTOR/MSP） | `fml/fml_jump.c` | 不碰 IWDG（正常运行归 app；故障驻留环例外，v1.10） |
| 复位源识别 + boot 区保护自检 | `bsl/bsl_reset.c`、`bsl/bsl_flash.c` | `reset cause:` / `warn:` 两行日志 |
| boot 区写保护管理（三档） | `scripts/boot.py protect` | `enable` 保护 S0-S4 / `jumper` 只锁跳板 S0（量产推荐）/ `disable`；带 RDP 前置检查 |
| 镜像版本可见（两槽 + 尝试次数 + 签名状态） | `apl/boot_main.c` | `slot A: v.. build=.. size=.. crc=.. sig=ok` |
| 打包/烧录脚本 | `scripts/boot.py`（`pack` / `flash` 子命令） | pack `-s a\|b` / `-t app\|boot`，都校验复位向量所属区域 |
| **PVD 欠压闸门（2.7 V）** | `bsl/bsl_pvd.c`、`bsl/bsl_flash.c` | 擦除前 + 写每 256 B 复查；不足返回 -3，OTA 报 `abort: VDD below PVD threshold` |
| **panic 现场落 EEPROM** | `fml/fml_panic.c`、`runtime/bsl/bsl_panic.c` | 0xE0 起 32 B；boot 启动打印 `last panic:`；runtime 写记录后软复位 |
| **恢复模式串口命令行（12 条命令）** | `apl/boot_cli.c` | 新增 `floor`/`sig`/`bootup`/`bootinfo`/`bootclear` |
| **布局一致性检查** | `scripts/boot.py parity` | 比对两侧宏、区域重叠、分区首尾相接、镜像头与打包脚本对齐 |
| **防降级下限（floor）** | `fml/fml_floor.c`、`apl/boot_cli.c` | EEPROM 0xC0；只人工提升，拒绝超过两槽最高有效版本 |
| **镜像签名（HMAC-SHA256）** | `fml/fml_sha256.c`、`fml/fml_sign.c`、`fml/fml_sign_key.h` | hdr v2；签名覆盖头+payload；未签名镜像默认拒绝 |
| **boot 自身 OTA** | `fml/fml_bootota.c`、`fml/fml_bootslot.c` | 写非活动副本 + `fml_bootslot_switch()`，**无搬运步骤**；槽记录 @0x10/0x90。掉电窗口已消除（v1.12） |
| **升级口可切 USART3** | `bsl/bsl_board.h`、`scripts/boot.py build` | 单点开关 `BSL_LOG_UART`，日志与升级口永远同路 |
| **SD 卡升级通道（SDIO 1 位）** | `bsl/bsl_sd.c`、`fml/fml_sdupdate.c`、`fml/fml_fat32.c` | 文件优先（FAT32 根目录 `RUNTIME.BIN`/`BOOT.BIN`），回落 LBA 1024 裸块；`sd` / `sdupdate a\|b\|boot`；上电按住 KEY1 自动升级 |
| **SDIO 的 PLL48（不改 SYSCLK）** | `bsl/bsl_board.c` 的 `bsl_board_pll48_init()` | 只开 PLL、SW 仍指向 HSI，串口/超时/SysTick 一行不动 |

## 2. 未实现

| 优先 | 能力 | 现状 | 不做会怎样 | 依赖 / 阻塞 |
| --- | --- | --- | --- | --- |
| P2 | 读保护 RDP | 无（REQ-SAFE-001 Q1） | 固件可被 SWD 读走，`fml_sign_key.h` 里的对称密钥也能被读走 | 需配套“解保护=全片擦除”的返修流程 |
| P2 | 安全启动（非对称签名 / 密钥不落固件） | 无 | 只能防伪造包，防不住提取密钥后的二次签名 | 需 ECDSA 或外置安全元件；成本与启动时延都要评估 |
| — | ~~FAT32 只读解析（SD 卡按文件名取包）~~ | **已实现（v1.7）**：`fml/fml_fat32.c` +2.1 KB，boot 26076 B / 79.6%，余 6.5 KB | — | — |
| P3 | **SD 多块读（CMD18）加速** | 无（逐块 CMD17，约 0.6 ms/块） | 满槽 384 KB 要多花几秒；但真正瓶颈是 Flash 逐字节编程，收益有限 | 需要 DATAEND/CMD12 状态机 |
| — | ~~USB 升级通道（CDC-ACM）~~ | **已实现（v1.8）**：`bsl/bsl_usb.c` 约 2.5 KB，`usbup a\|b\|boot` + 上电窗口 `R` 进 shell；CDC 复用 YMODEM 与同一套校验 | 台架已验证核初始化与失败收摊，**PC 侧枚举 + 整包传输待插线** | — |
| P3 | 其它升级通道（CAN/网络） | 只剩串口 + SD + USB 三条路 | 现场若连 USB 都没有就只能拆机 | 网络升级应在 runtime 做（见下） |
| P3 | **无线 OTA（runtime 侧下载 → 写另一槽 → 置 pending）** | boot 侧校验/回滚已齐，runtime 侧 `fml` 还只有 `.gitkeep` | 现场必须人到现场插卡或接线 | 需 WiFi 模组 AT 或 lwIP；写 Flash 的代码必须放 SRAM |
| P2 | ~~消除 boot 自更新掉电窗口~~ | **已实施并上板验证（v1.12）**：跳板 S0 16 KB + boot A 48 KB + boot B 64 KB；`boot.py flash migrate` 一次性迁移成功；boot OTA 写非活动副本、活动副本全程未被擦；擦掉副本头/中段后跳板分别按 magic/crc 回退；错副本包在擦除前被拒（`FML_SD_ERR_ACTIVE`） | 遗留风险只剩"跳板自身损坏"，S0 已由 WRP `jumper` 档（`nWRP=0x1E`）冻结并实测生效 | 剩余未测：T2 三次失败回退、T4 双副本全坏、八点掉电注入（见 `docs/design/boot-recovery.md` §10.1） |
| P3 | 升级包压缩 / 差分升级 | 无 | 大包传输慢 | 需先在 runtime 侧定分区余量 |

## 3. 验证债（代码写了但没上板）

| 项 | 需要什么 |
| --- | --- |
| REQ-LED-001 全部 AC（AC-1～AC-11） | 板子上电 + 串口，按 RESET 手测灯语与蜂鸣 |
| REQ-SAFE-001 AC-1～AC-10 | 探针 + 板子；`boot.py protect` 的 enable/jumper/disable 会改选项字节，需人工确认后执行 |
| A/B 选槽与回滚 | 两槽各烧一版 → 人为让新镜像不跑 → 观察 `attempt n/3` 与 `rollback:` |
| YMODEM 传输（整包协议） | `boot.py ota` 实测；重点看末块截断、EOT 握手、断点重发 |
| EEPROM 五块区域读写 | 读回 `meta:` / `floor:` / `bootslot:` 日志确认；逻辑分析仪看 PB6/PB7 |
| PVD 闸门 | 可调电源从 3.3 V 缓慢降到 2.6 V，确认擦写中止、串口打印 `VDD below PVD threshold` |
| panic 记录 | 烧一版启动即异常的测试镜像，重启后看 `last panic:` 与 `count=` 递增 |
| 恢复模式命令行 | 两槽都擦空 → 上电看 `boot> `，逐个执行 `info`/`floor`/`slot b`/`bootinfo`/`reboot` |
| **防降级 floor** | 两槽 v2/v3 → `floor 3` 后复位，v2 槽应打印 `below floor v3, rejected`；再 `floor 0` 恢复 |
| **验签拒绝路径** | 用 `boot.py pack --unsigned` 打一个包 → 板上应收 `unsigned image (-8)`；改一个字节 → `signature mismatch (-9)` |
| ~~**boot 自更新**~~ | **已实测（2026-12-20）**：跑在 A 上串口推 B 包 → `target copy B (active is A)` → `done: v15 sig=ok` → `new copy committed` → 复位跳板选 B，A 全程未被擦 |
| **USART3 变体** | `bsl_board.h` 里 `BSL_LOG_UART=3` 后 `boot.py build`，接 PC10/PC11，确认日志与升级都能走通（SD 卡 1 位模式不占这两根脚，可同时用） |
| **SD 卡认卡与读块（v1.6/v1.7）** | 插一张 FAT32 卡 → 恢复模式 `sd`，确认 `card : sdhc/sdxc blocks=..` 且 `source : file RUNTIME.BIN ..`；拔卡应报 `absent` |
| **SD 卡升级（v1.7 文件模式）** | 把 `update.bin` 改名 `RUNTIME.BIN` 拷进 FAT32 卡根目录 → `sdupdate b` → 观察 `from RUNTIME.BIN`、`[sd] ` 进度、`done, rebooting into slot B`；再测坏包（改一个字节）应停在 `crc/signature mismatch` 且不动 Flash；再把 `BOOT.BIN` 敲成 `sdupdate a`，应在擦除前报 `outside target`；`sdupdate boot` 拿当前运行副本的包应报 `package targets the running copy` |
| **KEY1 自动升级（v1.6）** | 插好卡、按住 KEY1 上电 → 应打印 `KEY1 held: sd card upgrade` 并写非生效槽；不按键上电**不应**触发 |
| **SD 卡 + USART3 共存** | `-Uart 3` 变体插卡跑一次 `sdupdate`，确认日志不断流（1 位模式只占 D0） |
| **USB 枚举（v1.8）** | 把 J83 插到 PC → 上电 400 ms 内发 `R` → `usbup a`，设备管理器应出现 `0483:5740` 的 COM 口（`usbser.sys` 自带驱动） |
| **USB 整包升级（v1.8）** | `usbup a` 后跑 `boot.py ota COMx --no-trigger`，确认块 0/1024 B 块/EOT 握手全过、`[ota] done:` 后复位进新镜像；再测中途拔线应回 `upgrade failed` 并回落原槽 |
| **USB 与 SD 互斥（v1.8）** | 先 `sdupdate b` 再 `usbup a`（或反过来），确认后起的通道仍然工作（PLL 被重配） |

**当前状态（2026-12-20）**：SWD 可用（CMSIS-DAPv2 `3F5119D7615C39E0`，`Cortex-M4 r0p1`、`SWD DPIDR 0x2ba01477`），
迁移、副本切换、boot 自更新、WRP jumper 档、恢复模式 CLI 都已在本轮上板跑通，明细见
`docs/design/boot-recovery.md` §10.1 与 `docs/reqs/acceptance-ledger.md` §2.1。
**SD 卡通道额外缺口**：新 boot 已上板跑通启动链，但 `bsl_sd` 的认卡 + 文件升级还没插卡跑过一次——
一旦认卡失败，先看 `sd` 命令报什么（`absent` = 根本没应答，`source : raw block` = 卡不是 FAT32 或没找到 `RUNTIME.BIN`，`bad package header` = 找到包但头部非法）。

**v1.12 专项还剩这些没测**：T2（连烧三次失败 → 回退）、T4（两副本同时坏 → 停机 + BOOT0 DFU）、
八点掉电注入（本轮用"擦扇区挖洞"近似覆盖了介质状态）。T7 已测完并**当场挖出第四个缺陷**：
boot OTA 原来"块 0 后立刻擦非活动副本"，跑在 A 上推 A 包会先毁掉 B、再报 `reset out of range`；
现在擦除下移到首块数据之后、按包内 Reset 判归属，错副本包直接拒 `FML_SD_ERR_ACTIVE (-11)` 且
一个扇区都不擦（串口/USB 与 SD 三链路语义一致）。跳板正式版已有向量表（`g_isr_vector`，2858 B），
`-Real` 构建与 `boot.py flash` 双重自检；boot 副本 29812 B（A 60.8%、B 45.6%）。

## 4. 建议顺序

1. 接板上电 → `boot.py protect query` 确认 `RDP=0xAA`、`nWRP[4:0]` → 手测 REQ-LED-001 与 REQ-SAFE-001；
2. **先做一次性迁移** `boot.py flash migrate`（v1.11 → v1.12，顺序 副本 B → 跳板 → 副本 A，不动 app 槽）→ 确认跳板 banner、`bootinfo` 能读出副本 A；
3. 再 `boot.py flash all`（跳板 + 副本 A + B 槽镜像）→ 确认 `pvd:`、`meta:`、`floor:` 与 `slot A/B:` 日志；
4. 烧一次启动即异常的测试镜像，验证 `last panic:` → `count` 递增 → `rollback:`；
5. 用 `boot.py ota` 走一遍 app 升级（整包 + 验签），再测“传输中拔线”后的恢复；
6. 插卡跑 `sd` → `sdupdate b`（卡上放一个改过版本的包），确认 SD 通道与串口通道结论一致；
7. 测防降级：`floor N` 提升 → 旧槽被拒 → `floor 0` 回退；**再拿卡上旧版本包试一次**，应在读包头后就被拒；
8. 测验签拒绝：`--unsigned` 包与篡改包各一次（串口、SD 各一遍，两条通道共用校验，结论必须一致）；
9. 两槽都擦空，验证恢复模式命令行；再上可调电源测 PVD 中止；
10. **boot 自更新现在可放心测**（掉电窗口已消除）：`boot.py protect jumper` → `boot.py pack -t boot -s b` → `boot.py ota COM5 -t boot` → 复位应直接进副本 B；再在写入过程中拔电，重启必须仍能起；
10. 产品化阶段再评估 RDP（脚本 `boot.py provision` 已就绪）与非对称签名；需要无线时按 §2 的顺序加。
