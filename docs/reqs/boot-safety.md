# 启动安全与可靠性需求

| 项 | 内容 |
| --- | --- |
| 文档编号 | REQ-SAFE-001 |
| 版本 | v1.6 |
| 日期 | 2026-12-21 |
| 适用对象 | `boot`（bootloader）、`runtime`（需遵守 IWDG 与复位标志约定） |
| 状态 | R-SAFE-1～14 **已实现**（v1.1 补 PVD 闸门；v1.2 补防降级、签名、boot 自更新安全条款；v1.3 补"所有升级通道共用同一套闸门"；v1.4 补"自恢复有界 + 健康确认窗口"；v1.5 修正故障态 IWDG 计数基准，6 s 从"名义值"变成实测值；v1.6 给 boot 副本补健康窗口——btry 只在跑到决策点才清）；读保护 RDP 不启用（见 Q1） |
| 关联需求 | `REQ-OTA-001`（A/B 双槽与串口升级）、`REQ-LED-001`（灯语与蜂鸣）、`REQ-BOOT-012`（防降级）、`REQ-BOOT-013`（签名）、`REQ-BOOT-014`（boot 自更新） |

## 1. 背景

bootloader 是整块板子上**唯一必须永远可用**的那段代码，但它本身也可能被毁掉：

- app 跑飞后误调 `FLASH_ERASE`，第一个能被擦掉的就是 boot 自己，之后只能接 SWD；
- app 启用了 IWDG 而跳转时序没约定，会出现“新镜像看起来很坏”的复位循环，实际是喂狗没接上；
- 分不清“看门狗复位 / 手按复位 / 上电”，将来 A/B 的 `btry` 回滚会把用户手按三次复位误判成坏镜像；
- 镜像头的 Reset 向量只校验“落在 Flash 内”，一个损坏的头能让 app 跳回 boot 自己，表现为无限自重启，比直接报错更难查。

本需求把这几条固化成可验收的约束。目标不是“加密防攻击”，而是**让 boot 不容易被自己人搞死、出问题能一眼看出原因**。

## 2. 功能需求

| 编号 | 要求 | 状态 |
| --- | --- | --- |
| R-SAFE-1 | boot 区（S0–S4，`0x08000000`–`0x0801FFFF`）应配置写保护（OPTCR 的 `nWRP[4:0] = 0`），使任何来自固件的擦写尝试得到 `WRPERR` 而不是真的擦掉 boot | 已实现（脚本 `scripts/protect.ps1 -Action enable`） |
| R-SAFE-2 | **boot 不得在运行时代码里修改选项字节**：写错一次就可能把自己永久锁成只读，且无法回退。加固只能由 `protect.ps1` 经调试口执行 | 已实现（boot 只读 OPTCR） |
| R-SAFE-3 | boot 启动时读取 OPTCR 判断 S0–S4 是否已保护；未保护时串口打印一条警告，但**不阻止启动**（开发期要能反复烧 boot） | 已实现 |
| R-SAFE-4 | **IWDG 归 app 所有**：boot 正常路径不启动 IWDG；`fml_jump_to_image()` 不得对 IWDG 做任何操作；app 必须在自身初始化完成后启动 IWDG 并持续喂，启动到首次喂狗的间隔由 app 自己保证 < 溢出时间。**唯一例外（v1.10）**：boot 停在故障驻留环且无人接管时，`bsl_wdt_start_fault()` 启动 6 s 的 IWDG 且不喂，用复位结束蜂鸣告警——此时唯一去向就是复位，不存在"跳转后没人喂"的竞态 | 已实现（boot 正常路径不碰 IWDG；故障态例外已上板验证） |
| R-SAFE-5 | boot 启动时读 `RCC_CSR` 复位标志，打印成 `por/bor/pin/iwdg/wwdg/sft/lpwr` 短串；看门狗复位额外打印一行提示；打印后写 `RMVF` 清除，使 app 读到干净状态 | 已实现 |
| R-SAFE-6 | 镜像校验中，Reset 向量必须落在**本镜像 payload 区间** `[payload, payload + size)`，不能只检查“落在 Flash 内” | 已实现 |
| R-SAFE-7 | 欠压检测（PVD）：擦写 Flash 前开启 PVD，电压跌破阈值时中止擦写并进异常态 | **已实现**：`bsl/bsl_pvd.c` 2.7 V 闸门，`bsl_flash` 擦除前与每 256 B 写入前复查，返回 -3；`fml_ota` 报 `abort: VDD below PVD threshold` |
| R-SAFE-8 | 异常态驻留**不得长鸣**：无可用镜像时红灯 1 Hz 闪 + 与灯同相的蜂鸣（每周期只在灯亮开头响 100 ms，占空比 10%），响到 IWDG 复位（约 6 s）后重来；1.5 s 内有人按串口则静音、不武装看门狗，恢复 shell 留给人用（v1.10 取代 v1.6 的"限时 30 s 静音"，v1.7 的 `led-indicator.md` 把常亮改为红闪 + 同频蜂鸣）。**v1.4 起重试有界**：连续进恢复模式超过 5 次（`FML_RECOV_MAX`）就停止自动复位，蜂鸣静音、红灯继续 1 Hz 闪，停在 shell 等人处理 | 已实现（`boot_recovery_enter()` + `boot_ind_fault_poll()` + `fml/fml_recov.c`，驻留期间提供串口命令行） |
| R-SAFE-9 | **防降级**：`img_ver` 低于 EEPROM 中记录的下限（floor）的镜像，即使 CRC 与签名都对，也必须判为不可用、不参与选槽 | **已实现**（v1.2）：`fml/fml_floor.c`，EEPROM 0xC0，CRC16 保护 + 回读比对 |
| R-SAFE-10 | **下限不得自动提升**：只有人工在恢复模式 `floor <n>` 才能提升，且 `n` 不得大于当前两槽最高有效版本 | **已实现**（v1.2）：`boot_cli.c cmd_floor()` 上界保护，超限打印 `refuse, no slot has vN (best vM)` |
| R-SAFE-11 | **镜像必须验签**：`FML_SIGN_REQUIRE=1` 时，未签名镜像（`sig_alg=0`）与验签失败镜像一律拒绝；签名必须覆盖头部关键字段（`img_ver`/`crc32`/`build_id`/`size`），不允许“签名只管 payload” | **已实现**（v1.2）：`fml/fml_sign.c` HMAC-SHA256，覆盖 `sig` 清零后的 128 B 头 + payload；错误码 -8 / -9 |
| R-SAFE-12 | **boot 自更新必须先暂存再搬运**，搬运代码不得依赖被擦除区域（Flash），且在搬运前后都要能判“包是否有效、运行区是否被写保护” | **已实现**（v1.2）：`fml/fml_bootota.c`，S4 暂存 + `.ramfunc` RAM 拷贝器（`nm` 验在 SRAM），pending 记录 @0xD0 |
| R-SAFE-13 | **升级通道不得绕过安全闸门**：无论字节来自串口、SD 卡还是调试口，都必须过同一套校验（CRC32 + 验签）与同一套闸门（floor、WRP、PVD）；新增通道只允许替换"字节从哪来" | **已实现**（v1.3）：`fml_sdupdate.c` 复用 `fml_image_check_vec` + `fml_floor` + `bsl_flash`（含 PVD 与 WRP 检查），SD 通道没有任何独立校验 |
| R-SAFE-14 | **自恢复必须有界，且在恢复前先确认健康**：① runtime 不得在"刚进 main"就清 `btry`，必须稳定运行够一个健康确认窗口（`APP_HEALTH_BEATS` = 10 拍心跳 ≈ 10 s）后才清，否则"能起来但站不住"的镜像永远耗不光 `FML_TRY_MAX`，A/B 回滚对它失效；② boot 恢复模式的重试次数必须跨复位累计并有上限，超限后停止自动复位、只留人工处理，不允许"闪灯 + 滴滴 + 6 s 复位"整夜空转 | **已实现**（v1.4）：`runtime/apl/main/app_main.c` 健康窗口 + `boot/fml/fml_recov.c` 重试计数（EEPROM 0xA0，magic `'RCVR'`，CRC16），跳转 runtime 前清零 |

## 3. 约定与边界

| 项 | 约定 |
| --- | --- |
| WRP 防什么 | 只防**固件自己**误擦 boot 区；有 SWD 就能改选项字节，它**不是**安全边界 |
| WRP 的真实代价 | 启用后 `flash.ps1 -Mode all`（全片擦除）会失败（`WRPERR`）。重烧 boot 前必须先 `protect.ps1 -Action disable`，烧完再 `enable` 或 `run` |
| WRP 三档 | `enable` 保护 S0-S4（最严，但 boot 自更新不可用，因为暂存区写不进去）；`run` 只保护 S0-S3 运行区（**推荐**：运行区锁死、自更新通道保留）；`disable` 全解除；v1.9 另加 `stage` 只锁 S4 |
| 量产流程 | 烧 boot → 烧 app → `protect.ps1 -Action disable` 确认可擦 → `protect.ps1 -Action run` → 断电重启确认日志里没有 `warn:` |
| RDP | 本需求**不启用**读保护。RDP level 1 会连 SWD 一起关，必须配套“解保护 = 全片擦除”的救砖流程，属于产品化阶段单独决策（Q1） |
| 复位标志归属 | boot 读完就清；app 若要判断自己的复位原因，必须自己重新触发并读取，不能指望 boot 留下来的标志 |
| 看门狗超时 | 建议 ≥ 2 s：boot 有 1 s 展示窗、擦 384 KB 约 5 s，虽然 boot 不喂狗，但 app 首次喂狗前要跑完时钟/外设初始化 |

## 4. 验收标准

| 编号 | 验证方法 | 通过判据 |
| --- | --- | --- |
| AC-1 | `protect.ps1`（默认 action） | 打印 `OPTCR`、`RDP`、`nWRP[3:0]`，与 DAP 直读 `0x40023C14` 一致 |
| AC-2 | `protect.ps1 -Action enable` 后断电重启 | 串口日志**不再**出现 `[boot] warn: boot sectors S0-S4 not fully write-protected` |
| AC-3 | 保护状态下 `flash.ps1 -Mode all` | 明确失败并报 `WRPERR`（期望行为，不是缺陷）；`-Action disable` 后可正常全片擦除 |
| AC-4 | app 里故意调 `bsl_flash_erase_sector(0)` | 返回错误、boot 区内容不变（`0x08000000` 处首字仍为初始 MSP）、复位后 boot 仍能启动 |
| AC-5 | 分别用「上电」「按 RESET」「看门狗」「`NVIC_SystemReset()`」让板子复位 | 串口日志依次为 `reset cause: por`、`pin`、`iwdg`（或 `wwdg`）、`sft`，且看门狗那一次多一行 `note: watchdog reset` |
| AC-6 | 连按 RESET 5 次 | 每次都打印 `pin`，不会残留上一次的 `por`（证明 `RMVF` 已清） |
| AC-7 | 构造一个 Reset 指向 `0x08000000`（boot 自己）的镜像头 | 校验失败，报 `app image invalid`，进红灯 + 蜂鸣，**不出现**无限自重启动 |
| AC-8 | 长时间运行 app（IWDG 已开） | 不出现“周期性复位 + 日志每轮都从 banner 开始”，即跳转与喂狗时序无竞争 |
| AC-9 | `protect.ps1 -Action enable -DryRun` | 只打印 `protect.tcl` 与 OpenOCD 命令行，不接触硬件 |
| AC-10 | A 槽烧 v3、B 槽烧 v2，恢复模式执行 `floor 3` 后复位 | B 槽打印 `below floor v3, rejected`，跳到 A；`floor 0` 后 B 恢复可用 |
| AC-11 | 恢复模式执行 `floor 9`（两槽最高为 v3） | 打印 `refuse, no slot has v9 (best v3)`，下限不变 |
| AC-12 | 用 `mkupdate.py --unsigned` 打一个包走串口升级 | boot 报 `unsigned image`（-8）并放弃，原镜像不受影响 |
| AC-13 | 把已签名的包改 1 字节（payload 或 `img_ver`）再传 | boot 报 `signature mismatch`（-9）；若同时 CRC 坏了则报 `crc32 mismatch`（-7），两者都可接受，关键是**不写元数据、不切槽** |
| AC-14 | `pack.ps1 -Target boot` + `ota-send.ps1 -Target boot`，复位观察 | 打印 `boot-upgrade: staged ok, rebooting to apply` → 复位后运行区被替换成新 boot 版本，`nm` 确认搬运函数在 `0x2000xxxx` |
| AC-15 | 卡上放一个**低于 floor** 的包和一份改过 1 字节的包，各走一次 `sdupdate b` | 前者报 `below anti-rollback floor`、后者报 `crc/signature mismatch`；两次 Flash 内容都不变（`sdupdate` 前先用 `info` 记下两槽 crc 对比） |
| AC-16 | 正常启动，观察 runtime 前 10 拍心跳 | 启动时打印 `health check armed (10 s before btry is cleared)`；第 10 拍后打印 `healthy after 10 s, attempt counter cleared`，之后 boot 读到 `btry=0`。**已上板**（v11 / boot v21） |
| AC-17 | 向 `0x1000FFF0` 注入 3（连续三次启动期 panic），复位观察 | boot 依次打印 `attempt 1/3`、`2/3`、`3/3` 且每轮 btry 递增；第 4 次复位打印 `rollback: slot B tried 3 times without clearing btry` 并跳 A 槽（A 槽随后 `boot ok, attempt counter cleared`）。**已上板** |
| AC-18 | 擦掉两槽首扇区使两槽都无效，连续复位 7 次 | 每轮 `recovery attempt n/5`（n=1…5）并靠 IWDG 6 s 自动复位；第 6 次打印 `give up auto-retry (6/5), red led keeps blinking, waiting for manual recovery`，**不再武装 IWDG、不再复位**，GPIO 采样确认蜂鸣脚恒低（静音）、红灯仍 500 ms 亮 / 500 ms 灭。**已上板** |

## 5. 非目标

- 不做非对称签名 / 安全启动（密钥保护级别的）；本期的 HMAC 只解决“伪造包”，不解决“提取密钥后重签”；
- 不做读保护 / 调试口关闭；
- 不做 boot 自更新的掉电保护（F429 的 DB1M 双 bank 无法把复位向量挪出 bank1，擦 S0 后掉电仍只能 SWD 恢复，见 Q5）；
- 不做双看门狗协同；boot 只在故障驻留环启动 IWDG 且**故意不喂**（复位是终止条件），正常路径不做喂狗策略。

## 6. 待确认项

| 编号 | 问题 | 影响 | 当前假设 |
| --- | --- | --- | --- |
| Q1 | 是否要上 RDP level 1 | 上了调试口就只读/关闭，量产返修要走“解保护=全片擦除” | 暂不上 |
| Q2 | PVD 欠压检测做不做 | 只在“擦写中掉电”时有用，参考工程也没做 | **v1.1 已决**：做“擦写闸门”（阈值 2.7 V、只中止不抢存），不做掉电中断 + 数据抢救——boot 没有需要保存的运行态，中止擦写已经够用 |
| Q3 | WRP 是否连 app 槽一起保护 | 保护 app 槽会让 boot 无法写镜像（升级直接失效），显然不妥 | 只保护 S0–S3 运行区（`-Action run`）；S4 留作 boot 自更新暂存 |
| Q4 | 量产脚本是否要强制“未保护就拒绝出厂” | 影响产线流程 | 只告警，不阻断 |
| Q5 | boot 自更新的掉电窗口是否可接受 | 擦 S0 后掉电 → 运行区半成品 → 必须 SWD 恢复 | **已完成实现并接受**：1 MB F429 可用 `DB1M` 切双 bank，但复位向量固定在 bank1，窗口消不掉；产品侧约束是“升级时保证供电”，彻底解法是 S0 常驻 stub（roadmap P3） |
| Q6 | 对称签名密钥入库是否可接受 | 密钥在固件里可被读出，只防伪造不防提取 | 暂接受，用 `fml_sign_key.h` 单一来源 + 注释“量产必须更换”；产品化阶段再评估非对称 |

## 7. 追溯

| 需求 | 落点 |
| --- | --- |
| R-SAFE-1/2/3 | `boot/scripts/protect.ps1`（enable/run/disable）、`boot/bsl/bsl_flash.c`（`bsl_flash_wrp_s0_s3` / `_wrp_run_area` / `_wrp_stage_area`）、`boot/bsl/stm32f4_regs.h`（`FLASH_OPTCR`） |
| R-SAFE-4 | `boot/fml/fml_jump.c`（注释约定）、`boot/apl/boot_main.c`（头注释 + 故障态 `bsl_wdt_start_fault()`）、`boot/bsl/bsl_wdt.c`；runtime 侧 `runtime/bsl/bsl_wdt.c`（故障态启动） |
| R-SAFE-5 | `boot/bsl/bsl_reset.c/.h`、`boot/apl/boot_main.c`（打印 + 清除）、`boot/bsl/stm32f4_regs.h`（`RCC_CSR`） |
| R-SAFE-6 | `boot/fml/fml_image.c`（`fml_image_check_vec`，Reset 范围显式化） |
| R-SAFE-7 | `boot/bsl/bsl_pvd.c`、`boot/bsl/bsl_flash.c`、`boot/fml/fml_ota.c` |
| R-SAFE-8 | `boot/apl/boot_recovery.c`（`boot_recovery_enter()`）、`boot/apl/boot_ind.c`、`boot/apl/boot_cli.c`、`boot/bsl/bsl_wdt.c`（故障态超时 6 s） |
| R-SAFE-9/10 | `boot/fml/fml_floor.c/.h`、`boot/apl/boot_main.c`（`fml_floor_load` 比较）、`boot/apl/boot_cli.c`（`cmd_floor`） |
| R-SAFE-11 | `boot/fml/fml_sign.c/.h`、`boot/fml/fml_sha256.c/.h`、`boot/fml/fml_sign_key.h`、`boot/fml/fml_image.c`（校验顺序） |
| R-SAFE-12 | `boot/fml/fml_bootota.c/.h`、`boot/project/stm32f429_boot.ld`（`.ramfunc`）、`boot/project/startup_stm32f429xx.s`（段拷贝） |
| R-SAFE-13 | `boot/fml/fml_sdupdate.c`（复用 `fml_image_check_vec`/`fml_floor`/`bsl_flash`）、`boot/fml/fml_ota.c`（串口同源）、`boot/apl/boot_main.c`
| R-SAFE-14 | `runtime/apl/main/app_main.c`（`APP_HEALTH_BEATS` 健康窗口 + `bsl_ota_mark_boot_ok()` / `bsl_panic_rec_clear()`）、`runtime/bsl/bsl_ota.c`；`boot/fml/fml_recov.c/.h`（EEPROM 0xA0，`FML_RECOV_MAX 5`）、`boot/apl/boot_recovery.c`（bump + 超限停复位）、`boot/apl/boot_ind.c`（`boot_ind_fault_mute()`）、`boot/apl/boot_main.c`（跳转前 `fml_recov_clear()`） |

## 8. 变更记录

| 版本 | 日期 | 变更内容 |
| --- | --- | --- |
| v1.0 | 2026-12-19 | 首版：固化 WRP 加固（脚本执行、boot 只读自检）、IWDG 归属约定、复位源识别与清除、Reset 向量范围加严；PVD 与 RDP 列为后续 |
| v1.1 | 2026-12-19 | R-SAFE-7（PVD 2.7 V 闸门）落地：擦除前与写入每 256 B 复查，低压中止并报错；Q2 拍板“只做闸门不做掉电中断”；R-SAFE-8 实现名改为 `recovery_hold()` |
| v1.2 | 2026-12-19 | 新增 R-SAFE-9～12：防降级下限（且禁止自动提升）、镜像必须验签且覆盖头字段、boot 自更新必须暂存 + RAM 搬运；WRP 改为三档（新增 `-Action run` 只保护运行区，解决“保护与自更新冲突”）；AC-10～AC-14；Q3/Q5/Q6 拍板 |
| v1.3 | 2026-12-19 | 新增 R-SAFE-13 与 AC-15：SD 卡通道落地后，明确"任何升级通道都不得绕过验签/floor/WRP/PVD"，`fml_sdupdate.c` 复用 `fml_image_check_vec` 而不是自带一套校验 |
| v1.4 | 2026-12-20 | 新增 R-SAFE-14 与 AC-16～18：runtime 清 btry 改为"稳定跑满 10 s 才清"（`APP_HEALTH_BEATS`），修掉"能起来但站不住"的镜像绕过 A/B 回滚的缺口；boot 恢复模式加跨复位重试计数（`FML_RECOV_MAX`=5），超限后停止自动复位、蜂鸣静音只留红灯，跳转 runtime 前清零。三项均上板验证（boot v21 / runtime v11） |
| v1.5 | 2026-12-21 | 复核轮修正故障态 IWDG 超时基准：`IWDG_PR` 是分频编码（旧代码按"1 kHz"写 `4`，实得 500 Hz），`IWDG_RLR` 只有 12 位（旧代码写 5999 被截断成 1903），两处叠加使"6 s"实际只有 3.7 s。boot 与 runtime 两份 `bsl_wdt_start_fault()` 统一改为 2 ms/tick（PR=4、RLR=2999）并加静态断言；上板实测 5.83 s（boot）/ 5.84 s（runtime）。R-SAFE-8 实现映射改为 `boot_recovery_enter()`（原写 `recovery_hold()`，函数不存在）|
| v1.6 | 2026-12-21 | 给 boot 副本补健康窗口：`fml_bootslot_clear_btry()` 从 `main()` 第一屏挪到两个决策点（跳转 runtime 前、`boot_recovery_enter()` 内）。原实现只证明"副本能进 main"，初始化到一半崩或选槽/写元数据时挂的副本永远清不掉 btry，跳板也就换不掉它。上板（boot v23）：在 `fml_meta_commit` 下硬件断点连拦 3 次 → `rec slot=A btry=3` → `pick B reason=2` 换到副本 B；恢复模式路径仍清，不破坏"两槽皆坏量产线救砖" |
