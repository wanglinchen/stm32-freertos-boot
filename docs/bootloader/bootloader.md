# STM32F429IGT6 Bootloader 设计说明

> 板卡：野火 F429 挑战者 V2（STM32F429IGT6）。灯与蜂鸣的硬件事实取自参考工程设备树
> `project/dts/fire_board.dtsi`：RGB 三合一（R=PH10 / G=PH11 / B=PH12，共阳低电平点亮）、
> 有源蜂鸣器（PI11，经 Q2 三极管，高电平响）。灯语需求见 `docs/reqs/led-indicator.md` v1.8。

## 1. 目标与指示灯语义

| 阶段 | 蓝灯 (PH12) | 绿灯 (PH11) | 红灯 (PH10) | 蜂鸣器 (PI11) |
| --- | --- | --- | --- | --- |
| bootloader 正常运行（运行态） | **1 Hz 闪烁** | 灭 | 灭 | 静音 |
| 串口 / USB 升级（YMODEM 接收中） | 常亮 | 灭 | 灭 | 静音 |
| boot 自身升级（收到 `B`，写入非活动副本） | 常亮 | 灭 | 灭 | 静音 |
| **SD 卡升级（`sdupdate` 或按住 KEY1）** | **常亮** | 灭 | 灭 | 静音 |
| 校验通过、即将跳转 | 灭 | 常亮 300 ms | 灭 | 静音 |
| 两槽都无可用镜像（恢复模式驻留） | 灭 | 灭 | **1 Hz 闪烁** | **与红闪同频（每周期前 100 ms，占空比 10%），响到 IWDG 复位（约 6 s）；期间有人按串口则静音；连续第 6 次起不再复位、只留红闪** |
| runtime 运行中 | 灭 | 1 Hz 闪烁 | 灭 | 静音 |
| runtime 出错（fault） | 灭 | **与红同亮灭（合成黄）** | **与绿同亮灭（合成黄）** | **与黄闪同频（每周期前 100 ms），响到 IWDG 复位（约 6 s）** |

> v1.7 用**颜色**区分阶段故障：**红闪 = boot 起不来**、**黄闪 = runtime 挂了**。本板只有一颗 RGB 灯，
> 没有黄灯珠，"黄"由 R+G 同时点亮合成；两个 GPIO 分两次写，肉眼视为一色。

灯与蜂鸣的实际引脚、极性全在 `bsl/bsl_board.h`：`BSL_LED_{RED,GREEN,BLUE}_{GPIO,PIN}` +
`BSL_LED_ACTIVE_HIGH`（本板为 0，低电平点亮）、`BSL_BUZZER_{GPIO,PIN,ACTIVE_HIGH}` +
`BSL_BUZZER_PERIOD_MS` / `BSL_BUZZER_ON_MS`。

蜂鸣器是**有源**器件（自带振荡电路），只受 GPIO 开关控制，没有载波、也没有"占空比调音量"；
软件能压的只有"每周期响多长时间"——故障态把它压到 **1 s 里只响开头 100 ms（10%）**，
且与灯共用同一相位（`boot_ind_fault_poll()` 里由 `ph < BSL_BUZZER_ON_MS` 决定），音量本身由硬件（R25 / 器件）决定。

### 1.1 蜂鸣器硬约束：不许长鸣，故障态的"终止条件"是看门狗复位

现场反馈过"蜂鸣器一直在响"，根因是恢复 CLI 驻留环里无条件驱动 `bsl_buzzer_alert_poll()`，
只要板子停在 shell 里就一直叫。v1.10 起 boot 与 runtime 统一成**同一条逻辑**：

> 故障 → 1 Hz「滴滴滴」（v1.7 起与灯同相：红/黄闪的同时响）→ **IWDG 到点复位** → 重新启动再判一遍；
> 只要故障还在就再叫一轮，故障消失自然安静。

| 场景 | 行为 | 实现 |
| --- | --- | --- |
| 故障态（无可用镜像 / runtime fault） | 1 Hz「滴滴滴」+ 灯同相闪，**一直响到 IWDG 复位（`BSL_WDT_FAULT_MS` = 6 s）** | `bsl_wdt_start_fault()` + `boot_ind_fault_poll()` / `app_led_task` 相位驱动 |
| 故障但现场有人操作 | 宽限 `BSL_WDT_GRACE_MS`（1.5 s）内出现任何串口输入 → 立即静音、**不**武装 IWDG，恢复 shell 留给人用 | `boot_recovery_enter(fault=1)` + `boot_ind_fault_stop()` |
| 用户主动进恢复 shell（按 `R`） | 只「嘀」一声 100 ms，不武装 IWDG，红灯常亮 | `boot_recovery_enter(fault=0)` |
| `faulttest` 自检（fault=2） | 立刻武装 IWDG + 红闪同频鸣叫，输入也不取消，用于验证"响到复位" | `boot_cli.c` → `boot_recovery_enter(2)` |
| 连续进恢复模式超过 5 次（fault=1） | 停止自动复位：静音 + 红灯继续 1 Hz 闪，停在 shell 等人 | `fml_recov_bump()` + `boot_ind_fault_mute()` |
| 任何串口输入 / 跳转前 | 立即静音 | `recovery_hold()` 内分支、`release_before_jump()` |
| 正常启动、升级中、正常运行 | 全程静音 | `bsl_buzzer_init()` / `bsl_beep_init()` 先写静音电平再切输出 |

两条兜底保证"绝不长鸣"：
1. **硬件复位**是 IWDG 到点的必然结果（6 s），长鸣最多持续一个周期；
2. 软件侧仍保留 `BSL_BUZZER_ALARM_MAX_MS` / `BSL_BEEP_MAX_MS` = 30 s 的静音上限，
   作为 IWDG 因故没起来（如 LSI 停振、寄存器被改写）时的最后一道闸。

IWDG 只在故障态启动（软件启动后无法关闭）：boot 正常运行路径**不碰** IWDG，
`fml_jump.c` 也明确不在跳转前动它，避免把 boot 与 runtime 的生命周期绑死。

## 2. Flash 分区（跳板 + boot 双副本 + A/B 双槽，1 MB）

| 区域 | 起始地址 | 大小 | 扇区 | 说明 |
| --- | --- | --- | --- | --- |
| 跳板（jumper） | `0x08000000` | 16 KB | 0（16 KB） | 复位后第一段代码，**永不更新**，只负责"选一份 boot 副本跳过去" |
| boot 副本 A | `0x08004000` | 48 KB | 1-3（3×16 KB） | payload 从 `0x08004080` 起 |
| boot 副本 B | `0x08010000` | 64 KB | 4（64 KB） | payload 从 `0x08010080` 起 |
| Slot A | `0x08020000` | 384 KB | 5-7（3×128 KB） | 镜像 A，payload 从 `0x08020080` 起 |
| Slot B | `0x08080000` | 512 KB | 8-11（4×128 KB） | 镜像 B，payload 从 `0x08080080` 起 |

前三段合计 128 KB，与 v1.11 的"运行区 64 KB + 暂存区 64 KB"总量相同，只是重切。
两槽**非对称**依旧：S4 被 boot 副本 B 占掉，A 只剩 S5–S7 三个 128 KB 扇区。

**为什么是"跳板 + 双副本"而不是"运行 + 暂存"**（REQ-BOOT-015）：

1. 旧结构的致命点不是"擦的时候自己在跑"（`.ramfunc` 拷贝器已解决），
   而是**擦到一半掉电后没人能恢复**——`0x08000000` 处的代码正在消失，复位后取到的
   是 `0xFFFFFFFF`，只能接 SWD。
2. 新结构里 `0x08000000` 永远是一段完整的、互不重叠的跳板，它自己从不被擦写。
   boot 升级只写**当前没有在执行的另一个副本**，擦写窗口永远不覆盖执行区。
3. 掉电最坏的结果是"那个副本没写完"，跳板看到它坏了就继续跳原来的那份，板子照样启动。
4. 代价：S0 整段 16 KB 让给跳板，boot 单副本从 64 KB 降到 48 KB（A 是硬上限），
   且产物从 1 个变 3 个。

`parity.py` 守三条几何约束：跳板独占整个 S0、三段首尾相接、
链接地址（`build.py` 的 `--defsym`）与 `fml_image.h` 声明一致，`parity.py` 逐项核。

每段前 128 B 是升级包头，payload 紧跟其后——`SCB->VTOR` 要求向量表 128 字节对齐，
把头放在 payload 之前正好满足。

**槽与镜像不能互换，boot 副本同理**：所有镜像链接基址各不相同
（`0x08004080` / `0x08010080` / `0x08020080` / `0x08080080`），向量表与字面池里全是绝对地址。
boot 因此要按两个基址各链一遍（共用同一份 `stm32f429.ld`，按两个基址各传一组 `--defsym`），
`pack.py -t boot -s a|b` 出两个包；收包时 boot 会验 Reset 是否落在**目标副本自己的**
payload 区间内，拿错副本的包当场被拒。

## 3. 升级包格式（hdr v2，带签名）

128 字节小端头 + payload（payload 开头就是向量表）：

| 偏移 | 字段 | 类型 | 说明 |
| --- | --- | --- | --- |
| 0x00 | magic | u32 | `0x544F4F42`（'BOOT'） |
| 0x04 | hdr_ver | u16 | 当前为 **2**（v1 包一律拒绝） |
| 0x06 | img_ver | u16 | 镜像版本，同时是防降级的比较对象 |
| 0x08 | size | u32 | payload 字节数 |
| 0x0C | crc32 | u32 | payload 的 CRC32（zlib 多项式 0xEDB88320） |
| 0x10 | entry_off | u32 | 入口相对 payload 的偏移，正常 0 |
| 0x14 | build_id | u32 | 构建序号/时间戳，仅追溯 |
| 0x18 | sig_alg | u32 | 0 = 未签名，1 = HMAC-SHA256 |
| 0x1C | sig_len | u32 | 签名长度（HMAC-SHA256 固定 32） |
| 0x20 | sig | 32 B | 签名值 |
| 0x40 | reserved | 64 B | 置 0 |

格式校验 `fml_image_check()` / `fml_image_check_vec()` 依次检查，失败原因用
`fml_image_strerror()` 翻译：

| 返回 | 含义 |
| --- | --- |
| 0 | 有效 |
| -1 | magic 不对 |
| -2 | hdr_ver 不是 2（旧包） |
| -3 | size 越界（0 或超过区域） |
| -4 | MSP 不在 `0x20000000..0x20020000` |
| -5 | Reset 没有 Thumb 位 |
| -6 | Reset 落在允许区间之外（头损坏能让 app 跳回 boot，形成无限自重启，所以必须查） |
| -7 | CRC32 不符 |
| -8 | 未签名镜像（`FML_SIGN_REQUIRE=1` 时直接拒） |
| -9 | 验签失败 |

### 3.1 签名覆盖范围与密钥边界

- 算法：**HMAC-SHA256**（对称预共享密钥），实现在 `fml/fml_sha256.c` + `fml/fml_sign.c`，
  不依赖 mbedTLS/OpenSSL，boot 体积只增加约 3 KB。
- 覆盖范围 = **`sig[32]` 清零后的 128 B 头 + payload**。也就是说 `img_ver` / `crc32` /
  `build_id` 全在签名里，改任何一个字段都会验签失败——否则攻击者可以改版本号绕过防降级，
  或改 CRC 让坏包通过。
- 密钥唯一来源：`fml/fml_sign_key.h` 的 `k_fml_sign_key[32]`（**开发用示例值，量产必须更换**）。
  上位机 `scripts/pack.py` 用正则**直接解析该头文件的字节**再签名，不另存一份密钥，
  从根上避免"打包端和 boot 端密钥不一致"这种只能靠现象反推的故障。
- 选 HMAC 而不是 ECDSA/RSA 的理由：F429 上用纯 C 跑 ECDSA P-256 验签要几十毫秒 + 十几 KB
  代码，而本产品的威胁模型是"串口/USB 能被别人摸到"，不是"攻击者能读走固件里的密钥"。
  对称方案的代价是密钥在固件里可被读出——所以它防的是**伪造包**，不是**提取密钥**；
  真要防后者得上 RDP + 安全启动，见 §10。
- 降级配置：`build.py`/`Makefile` 可传 `-DFML_SIGN_REQUIRE=0` 临时放行未签名包（仅调试用），
  默认值是 1。


## 4. 元数据（AT24C02，双副本）

`btry`（尝试次数）每次启动都要 +1，写片内 Flash 会很快磨掉扇区寿命，所以放 EEPROM。
AT24C02 @ I2C1（SCL=PB6 / SDA=PB7，地址 0x50，256 B，页 8 B）。

| 副本 | 地址 | 记录内容（12 B） |
| --- | --- | --- |
| 0 | `0x00` | `magic` u32 / `seq` u16 / `slot` u8 / `btry` u8 / `crc16` u16 / 保留 u16 |
| 1 | `0x80` | 同上 |

- 写永远只覆盖**较旧**的那一份（按 `seq` 判断），任何时刻掉电都至少留一份完整记录；
- 写完立刻回读比对，内容不对就报错（地址错位/器件异常只有回读才看得见）；
- 两份都无效时 boot 退化为"只用 A 槽、不做回滚"——EEPROM 没焊也必须能启动。

AT24C02 的 256 B 在 v1.5 已排满，四块区域互不重叠，由 `scripts/parity.py` 与
runtime 侧的 `BSL_EEPROM_*` 定义逐段守门：

| 区域 | 起始 | 长度 | 用途 |
| --- | --- | --- | --- |
| OTA 元数据副本 0/1 | `0x00` / `0x80` | 12 B ×2 | slot / btry / seq |
| 防降级下限（floor） | `0xC0` | 12 B | `magic('FLOR') | ver_min | rsvd | crc16 | rsvd2`，CRC 覆盖前 8 B |
| boot 槽记录 | `0x10` / `0x90` | 12 B ×2 | `magic('BTSL') | seq | slot | btry | crc16 | rsvd`，CRC 覆盖前 8 B（v1.12 新增） |
| 恢复模式重试计数 | `0xA0` | 16 B | `magic('RCVR') | cnt | rsvd | rsvd2 | rsvd3 | crc16 | rsvd4`，CRC 覆盖前 12 B（v1.12 新增，见 §8.3.1） |
| panic 记录 | `0xE0` | 32 B | 崩溃现场（见 8.2） |

`0xD0` 的 boot 待应用记录（`'PEND'`）在 v1.12 已废弃：升级"写非活动副本 + 切记录"一步完成，
不存在"待搬运"这个中间态。该地址现在空着，别复用给需要长期保存的东西。

单条记录都是"整条写 + 回读比对"，因为它们都很小（≤32 B），页写一次就能落下，
不需要日志式磨损均衡；EEPROM 的擦写寿命（1e6 次）对这个写入频率足够。

## 5. 启动流程

1. **跳板**（`0x08000000`，源码 `boot/apl/main.c`，与 boot 分开编译）：读 EEPROM boot 槽记录 → 探两份副本
   （magic / hdr_ver / size / CRC32 / 签名 / 向量） → 选目标（记录优先、版本兜底、btry 三次回退、
   目标坏则改投）→ `btry+1` 落盘 → 跳进去。两份都不可用则停机（蓝灯 4 Hz + USART1 打印原因）。
2. `bsl_board_init()`：HSI 16 MHz、APB1/APB2 不分频；SysTick 1 ms；LED、蜂鸣器、EEPROM、串口 115200。
   蜂鸣器初始化时先把 PI11 钉成"不响"电平再配成输出，避免上电咔哒一声。
3. 蓝灯 1 Hz 闪烁 + banner（`v1.13`）+ `reset cause` + `pvd: <mV> mV, ok|LOW` + boot 区写保护状态（只警告）。
4. **不清 btry**（v1.13 起，§8.6）：跳板攒的回滚计数留到"这份副本真的跑完"才清——跳转 runtime 前
   （第 6 步）与进恢复模式时（`boot_recovery_enter()` 内）。v1.12 及更早在这一屏就清，导致
   "副本进得来但跑不完"永远累积不了计数、跳板换不掉坏副本。
5. 展示窗口 `FML_BOOT_BLINK_MS`（1000 ms）后，`FML_OTA_TRIGGER_MS`（400 ms）内：
   收到 `Y` 进 app 串口升级，收到 `B` 进 boot 自身升级（收包到**非活动副本** → 切记录 → 复位），
   收到 `R` 直接进恢复命令行（**v1.8**：否则两槽都健康时命令行根本没有入口，
   `usbup` / `sdupdate` / `sig` 这些命令只在"已经砖了"的时候才用得上）。
5.1 **（v1.6）KEY1 按住**：`Y` 窗口结束后读 PA0（按下为高），按住就试一次 SD 卡自动升级
   （目标槽规则同串口：当前槽能跑就写另一槽）。放在 `Y` 窗口之后，是为了不让按键抖动挡掉串口升级；
   默认**不做**"插卡就刷"，量产每次上电都刷一遍会把调试节奏毁掉。
6. 读元数据（`fml_meta_load`），打印 `slot / btry / seq`；无效则按 A 槽、不做回滚。
7. 读防降级下限（`fml_floor_load`），打印 `floor: vN (anti-rollback|unset|eeprom unreadable)`。
8. 两槽逐一 `fml_image_check`，打印各自的 `v / build / size / crc / sig` 或 `invalid`；
   校验通过但 `img_ver < floor` 的槽额外打印 `below floor vM, rejected` 并按无效处理。
9. 选槽（见下），`btry+1` **先落盘再跳转**，然后蓝灭、绿亮 300 ms、`fml_jump_to_image(槽基址)`。
10. 两槽都无效 → 恢复模式：**红灯 1 Hz 闪 + 蜂鸣同频**，同时跑串口命令行（见 8.3），随时可 `upgrade` / `bootup`。
    宽限 1.5 s 内没人按键就武装 6 s IWDG，靠复位再来一次；**连续第 6 次进恢复模式起不再自动复位**（见 §8.3.1）。

选槽规则（`apl/boot_main.c`）：

| 情况 | 动作 |
| --- | --- |
| 生效槽校验通过，`btry < 3` | 继续用该槽，`btry+1` |
| 生效槽校验通过，`btry ≥ 3`，另一槽可用 | **回滚**到另一槽，`btry` 清零后再 +1 |
| 生效槽校验通过，`btry ≥ 3`，另一槽也坏 | 留在原槽并把 `btry` 清零（避免两槽互踢的无限重启） |
| 生效槽校验失败，另一槽可用 | 切到另一槽 |
| 两槽都失败 | 恢复模式 |

`btry` 的另一半在 runtime：`bsl_ota_mark_boot_ok()` 要等应用**稳定跑满 10 s**（`APP_HEALTH_BEATS` 拍
1 Hz 心跳）才清零，而不是 `osl_init()` 一过就清。没这一半，正常系统跑三次就会被判"起不来"而回滚；
只清一半（启动即清）则"能起来但站不住"的镜像永远耗不光 `btry`，回滚对它失效。

## 6. 升级通道

四条通道，**落盘与校验共用同一套代码**（`bsl_flash` + `fml_image_check_vec`），
区别只在"字节从哪来"：

| 通道 | 触发 | 载体 | 适用 |
| --- | --- | --- | --- |
| 串口 YMODEM | 上电 400 ms 内 `Y` / `B`，或恢复模式 `upgrade` / `bootup` | USART1（默认）或 USART3 | 开发期、产线治具、现场无卡 |
| **SD 卡**（v1.6） | 恢复模式 `sdupdate a\|b\|boot`，或上电按住 KEY1 | 板上 J28 microSD（SDIO 1 位） | 现场维护、批量刷机、无上位机 |
| **USB**（v1.8） | 恢复模式 `usbup a\|b\|boot`（先发 `R` 进命令行） | 板上 J83 micro-USB（OTG_HS + 片内全速 PHY，CDC-ACM） | 手边只有一根 USB 线、没有 USB 转串口 |
| boot 自身 OTA | 以上两条通道都支持 `boot` 目标 | 非活动副本（A `0x08004000` / B `0x08010000`） | 现场升级 bootloader |

> **交付形态只保留 USB + SD 两条**。串口 YMODEM 保留为**工装/开发通道**（治具、台架、
> 没有 U 盘也没有 USB 线的场景），不作为产品交付需求；日志、CLI、错误现场仍然走同一路串口。

### 6.1 串口升级（YMODEM-1K）

- 通道：**USART3 可切换**。默认 USART1（PA9/PA10），把 `bsl_board.h` 的 `BSL_LOG_UART` 改成 3 再 `build.py`，固件用 USART3（PC10/PC11，
  AF7）。PC10/PC11 是 SDIO 的 D2/D3，本板 SD 卡只跑 1 位模式（只用 D0），所以 **USART3 与 SD 卡可以同时用**；
  只有把 SD 改成 4 位模式才会撞车。波特率固定 115200 8N1，与日志同一路。
- 切换点只有一处：`bsl/bsl_board.h` 的 `BSL_LOG_UART`（1 或 3），`bsl_uart.c` 按它选外设/引脚/时钟，
  `stm32f4_regs.h` 里补了 `RCC_APB1ENR_USART3EN`。日志与升级口**必须**是同一路：
  升级时看不到日志等于瞎调。
- 触发：上电 400 ms 窗口内收到 `Y`（app 升级）或 `B`（boot 自身升级），恢复模式下随时可用。
- 目标：app 包写**非生效槽**（当前槽能跑）/ 原地重写（当前槽本来就坏）；boot 包写**非活动副本**
  （按包内 Reset 自动选，命中正在运行的那份直接拒绝）。
- **协议传的是"整包"（128 B 头 + payload），boot 不再自己造头**——这是 v1.5 的破坏性变更：
  签名必须由打包端算，boot 现场造头等于把签名作废。旧流程发的裸 bin 与 v1 包一律被拒。
- 流程（v1.11 定顺序，v1.12 把擦除再往后挪一格）：发 `C` → 收块 0（文件名 + `size ver build [force]`，
  `size` 是**整包字节数**）→ 容量与 floor 预检（§8.4.1）→ ACK 块 0 → **收首块数据、按包内 Reset
  判归属**（落在正在运行的那份区间就拒 `FML_SD_ERR_ACTIVE`）→ 通过才擦目标区 →
  把收到的字节**从目标区起始地址原样写入**（第 0 块就含 128 B 头）→ EOT 握手 →
  `fml_image_check_vec()` 做 magic/MSP/Reset 范围/CRC32/验签的**整体**校验 → 写元数据 → 软复位。
  两道闸都在擦除之前：版本不合规不擦，包投错副本也不擦（"先擦再报错"会毁掉唯一备份）。
  擦除落在"上位机等首块 ACK"的窗口里（几百 ms，上位机超时 15 s）。
- 参数：1024 B 包、单字节 3 s 超时、起始等待 60 s、坏块/乱序最多重发 10 次。
  等块 0 期间**每秒重发一次 `C`**：上位机可能在触发之后才打开串口（那一次 `C` 已丢），
  周期性重发才能接上；同时把"串口刚打开时的线路抖动"（`getc` 立即返回错误）按整体窗口处理，
  不因一次抖动就退出升级。
- 失败处理：原槽镜像仍在就直接跳回去，不让板子留在升级态；两槽都没有才进恢复模式。

上位机脚本 `scripts/transfer.py ota`（Python 标准库 + Win32 串口 API（`ctypes` 调 `CreateFileW`/`SetCommState`），不需要装 pyserial）：

> 串口 YMODEM 只是**调试/救急通道**，产品交付只走 USB 与 SD（见 §6.0 的通道表）。
> 数据口是 USART3（向 `boot_cli` 打 `Y`/`B` 走控制台 USART1，收包走 USART3）。

```powershell
# app 升级：先点脚本，再按 RESET（脚本会连发 3 s 的 'Y' 撞那个 400 ms 窗口）
python .\scripts\transfer.py ota COM5 -b ..\
# 写 B 槽的镜像（链接在 0x08080080）
python .\scripts\transfer.py ota COM5 -b ..\
# boot 自身升级：-t boot 会改发 'B'；默认发 boot_update_a.bin，要发 B 副本就显式 -b
python .\scripts\transfer.py ota COM5 -t boot -b build\boot_update_b.bin
```

`-b` 现在可以省略（按 `-t` 取默认包），报错文案也从"COM 口没响应"变成了
"本固件选定的升级口没有响应"——因为升级口可能是 USART3。

### 6.2 SD 卡升级（v1.6 裸块，v1.7 文件优先）

**两种包来源，运行期自动选，上层完全不感知**：

| 来源 | 条件 | 怎么放包 |
| --- | --- | --- |
| **文件（首选，v1.7）** | 卡是 FAT32 且根目录有 8.3 名 `RUNTIME.BIN` / `BOOT.BIN` | 在电脑上把包改名拖进卡根目录即可 |
| 裸块（回退，v1.6） | 卡不是 FAT32，或根目录没有上述文件 | 按块写：`seek=1024` |

`fml_fat32.c` 只做"只读 + 根目录 + 8.3 名"：不写、不建目录、不认长文件名（LFN 项跳过）、
不认 exFAT、不进子目录。理由很实际——现场只需要"把包拷进去"，不需要在卡上做文件管理；
而 exFAT 要多写一套目录项与簇位图，收益只是"大于 32 GB 的卡能直接拷"，不值这个预算。

裸块回退沿用 v1.6 的约定（`FML_SD_PKG_LBA`，当前 **1024**，即 512 KB 偏移）。这个值的真源是
`boot/project/boot_defconfig`：固件编译时由 `build.py` 转成 `-D` 编进去，`transfer.py sdcard` 写卡时
也从同一文件读，两边不可能各写一个数；显式 `--lba` 与它不一致会被脚本当场拒绝（固件只读那一个位置）。

| 偏移 | 内容 |
| --- | --- |
| LBA 1024 起 | `update.bin` 整包原样（128 B 头 + payload），连续存放 |
| 其它区域 | 文件模式下由 FAT32 管理；裸块模式下 boot 不看 |

写卡两种办法，任选：

```powershell
# A. 文件模式（推荐）：格式化成 FAT32，把包改名拷进根目录（8.3 名，全大写）
Copy-Item ..\
Copy-Item build\boot_update_a.bin E:\BOOT.BIN   # 交给 A 副本设备；目标自动判定
Copy-Item build\boot_update_b.bin E:\BOOT.BIN   # 交给 B 副本设备

# B. 裸块模式：仓库自带脚本，先 --list 认盘、默认只 --dry-run，真写要 -y + 管理员
python boot\scripts\transfer.py sdcard --list
python boot\scripts\transfer.py sdcard -d 2 -b ..\
# 等效裸命令（\\.\PhysicalDriveN 是物理盘，写错盘会毁数据）
dd if=..\
```

流程（`fml_sdupdate.c`，与串口通道共用校验）：

1. `bsl_sd_init()`：开 PLL48（只开 PLL、不改 SW，系统仍是 HSI 16 MHz）→ 400 kHz 认卡 →
   12 MHz 跑数据。1 位模式，只用 CLK(PC12)/CMD(PD2)/D0(PC8)。
2. 认定来源：先 `fml_fat_mount()`（先试整盘即 FAT32，再按 MBR 分区表试分区）+
   `fml_fat_open()` 找 `RUNTIME.BIN`（app 包；找不到再试旧名 `UPDATE.BIN`），
   boot 包只找 `BOOT.BIN`（不再退让到 app 名——刷错槽的包会被 Reset 落点检查拦下，
   但多扫一次目录只会让"from xxx"日志更难读）；
   都不成立就回到 `FML_SD_PKG_LBA` 读裸块。日志会打出 `from RUNTIME.BIN` / `from LBA 1024`。
3. 读第一个块取 128 B 头：`magic` / `hdr_ver==2` / `size>0` / 包头+payload 装得下目标区 /
   不越过卡尾（文件模式下比的是文件长度）。任何一条不满足立刻退出，**不动 Flash**。
4. **先核 Reset 向量再擦**：包头后面 4 字节就是 payload 的 Reset 地址，必须落在目标区范围内。
   这一步专门挡"把 `BOOT.BIN` 敲成 `sdupdate a`"——擦除不可逆，必须在擦之前拦下。
   boot 包在这一步更严：Reset 落在哪个副本区间，就写哪个副本；正好是**当前正在运行的副本**时
   直接返回 `package targets the running copy`（`FML_SD_ERR_ACTIVE`），提示换另一份包。
5. `img_ver < floor` → 拒绝（插卡刷旧版就是回滚漏洞，必须挡）。
6. boot 区被 WRP 全保护时直接报错，不浪费一次 64 KB 擦除。
7. 先**整段擦完**目标扇区，再逐块"读卡 → 写 Flash"。不能边擦边读：一次擦除（最大 128 KB 扇区）
   要 1~2 s，会把 SD 读打断，而且擦除期间取指被 Flash 拉停，SDIO 时序余量会变得很糟。
8. 写完 `fml_image_check_vec()` 从 Flash 回读做 CRC32 + HMAC-SHA256 验签 + Reset 落点检查。
9. app 目标 → `fml_meta_switch_slot()` 后复位；boot 目标 → `fml_bootslot_switch()` 后复位，
   下次复位由跳板跳进新副本（没有搬运步骤）。

CLI（恢复模式）：

```
sd                      # 卡类型 / 容量 / 来源（file RUNTIME.BIN 或 raw LBA 1024）/ 包信息（只读）
sdupdate a              # 把卡上包写进 A 槽
sdupdate b              # 写 B 槽
sdupdate boot           # 写 boot 的非活动副本（按包内 Reset 自动选，正在运行的那份会被拒）
```

失败码（`fml_sd_strerror`）：`no card` / `bad package header` / `package too big` /
`card read failed` / `VDD too low` / `flash erase failed` / `flash write failed` /
`crc/signature mismatch` / `below anti-rollback floor` / `target write-protected` /
`package targets the running copy`。
失败时日志会给出具体阶段，且**另一槽不会被碰**，能跑就回落过去。

耗时参考（12 MHz 1 位、逐块 CMD17）：**约 0.6 ms/块**读卡 + Flash 逐字节编程（PSIZE x8，约 16 µs/字节）
+ 末尾整体验签。24 KB 的 app 包约 1 s 量级，384 KB 满槽约 10 s 量级——**主要成本在 Flash 编程，不在卡**。


### 6.3 USB 升级（v1.8，CDC-ACM）

把板上的 micro-USB（J83）当一条**虚拟串口**用，YMODEM 协议、擦写、验签、灯语、元数据切换
全部复用 6.1 那套，`fml_ota.c` 里只多了一个"字节从哪来"的开关（`fml_ota_set_link`）。

为什么是 CDC-ACM 而不是 DFU：

| 方案 | 上位机要什么 | 结论 |
| --- | --- | --- |
| **CDC-ACM**（采用） | Win10/11 自带 `usbser.sys`，插上就是一个 COM 口，现成 `scripts/transfer.py ota` 一行不改 | ✅ |
| DFU | 要装 `dfu-util` + Zadig 换驱动，或 STM32CubeProgrammer；还要另定地址映射 | ❌ 预算和体积都不值 |

硬件事实（来自原理图与参考工程，**不是猜的**）：

- J83 的 D-/D+ 走 **PB14/PB15（AF12 = OTG_HS_DM/DP）**；`PA11/PA12` 在本板上是液晶的 R4/R5，**不接 USB**。
- VBUS 感知脚 PB13 被 NAND R/B 与 WIFI_EN 占着 → 必须 `GCCFG.NOVBUSSENS=1`，插拔状态改看 `GOTGCTL`。
- 只能用 **OTG_HS 核 + 片内全速串行 PHY**（`GUSBCFG.PHYSEL=0`），`FDMOD=1` 强制设备、`TRDT=9`。

时钟：USB 全速要 48 MHz ±0.25%，HSI（±1%）不够。`bsl_board_usb48_init()` 起 **HSE 25 MHz →
M=25/N=192/P=2/Q=4 → 48 MHz**，`SW` 仍指 HSI，**系统主频、UART 分频、SysTick 一个都不动**。

> ⚠️ **USB 与 SD 不能同时开**：SD 通道的 PLL48 是 HSI 推的，USB 要 HSE 推的 48 MHz，
> 同一组 PLL 寄存器。谁后起谁占，所以 `usb` 命令只读状态、不启动设备。

实现取舍（`bsl/bsl_usb.c`）：

- **全轮询**：不开 OTG 中断、不用 DMA。恢复模式本来就是"每 tick 取一个字节"，轮询语义天然对齐。
- 端点：EP0 控制 + EP1 批量双向（64 B）+ EP2 中断通知（描述符里有，但恒 NAK）——
  `usbser.sys` 要求 CDC 描述符带通知端点，缺了会装不上驱动。
- 类请求只实现 `SET/GET_LINE_CODING`、`SET_CONTROL_LINE_STATE`、`SEND_BREAK`，其余一律 STALL。
- VID/PID = **0x0483 / 0x5740**（ST 虚拟串口的惯用值，Windows 驱动匹配率最高）。
- 描述符字符串里带 `stm32-freertos` / `429 板 bootloader CDC` / `F429BOOT0001`（设备管理器里能认出是谁）。
- **日志永远走串口**：USB 那条链路上只有 YMODEM 的握手字节，掺日志会把上位机解析搞乱。

本板上两个**必须记住的寄存器坑**（都是实测，注释也写进代码了）：

| 现象 | 真相 | 处理 |
| --- | --- | --- |
| `GRSTCTL.CSRST` 置 1 后永不自清，之后所有 OTG 寄存器读回全 0 | 本板 OTG 核的软复位不收敛（备份工程 V269/V270、本工程 V1.8 各测一次，恒为 `0x80000001`） | **不写 CSRST**，直接用系统复位留下的复位态 |
| `GRSTCTL.RXFFLSH/TXFFLSH` 同样可能挂住 | FIFO 在系统复位后本来就是空的 | 清 FIFO 降级为"尽力而为"（20 ms 上限），不挡后续初始化 |
| `GCCFG.PWRDWN=1` 时设备不枚举 | 本板上这一位=1 是**掉电**，D+ 拉不起来 | 明确清 0，只留 `NOVBUSSENS` |

上层用法：

```powershell
# 1) 进恢复命令行：上电 400 ms 内发 R（脚本里连发即可），或在板子已砖时自动进
# 2) 起 USB 设备（8 s 等主机枚举）
boot> usbup a          # 也支持 b / boot；boot 目标写非活动副本后切记录（无搬运）
[usb] starting cdc device (48 mhz from hse) ...
[usb] enumerated: host shows a new COM port
# 3) 在 PC 上找到新增的 COM 口，发包（--no-trigger：触发已由 usbup 完成，不再发 'Y'）
python .\scripts\transfer.py ota COM7 --no-trigger
```

`usbup` 的失败态是可执行的：`no-clock`（HSE 没起）/ `wait-host`（线没插）/ `core`（核没响应），
失败会 `bsl_usb_stop()` 收摊后回命令行，不把板子留在半开状态。

已验证 / 待验证：台架上 `usb`、`usbup a|b` 实机跑通——HSE→48 MHz 启动、OTG 核初始化、
`wait-host` 超时返回、失败收摊、随后正常启动链全部正常；**PC 侧枚举与整包传输还没有插线验过**
（J83 未连 PC，见 §10）。

## 7. 时钟与依赖

- 系统时钟只用 **HSI 16 MHz**，`RCC_CFGR.SW` 永远指向 HSI、不依赖外部晶振（板载 HSE 为 25 MHz，
  本 bootloader 有意不用）；Flash 16 MHz 下 0 等待周期。`bsl_time_ms()` 与蜂鸣节拍都按 16 MHz 计算。
- **v1.6 的例外**：SDIO 的内核时钟固定是 PLL48CK，所以 `bsl_board_pll48_init()` 会把 PLL 跑起来
  （M=16/N=192/P=2/Q=4 → VCO 192 MHz、Q 分频 48 MHz），但**只开 PLL、不改 SW**——
  主频仍是 16 MHz，UART 分频、SysTick、所有超时常数一个都不用动。这是"加 SD 卡不影响既有代码"的关键前提。
- **v1.8 的例外**：USB 全速要准确的 48 MHz，`bsl_board_usb48_init()` 用 **HSE 25 MHz** 推
  （M=25/N=192/P=2/Q=4），同样**只开 PLL、不改 SW**。它和 SD 那条 PLL48 抢同一组寄存器，
  所以两者互斥（`usb` 只读状态；`usbup` 会先把旧 PLL 关掉再按 HSE 重配）。
  OTG_HS 的时钟门在 **`RCC_AHB1ENR` bit29**，不在 AHB2——写错位置会读回全 0。
- µs 级延时用 `DWT->CYCCNT`（`DEMCR.TRCENA` + `DWT_CTRL.CYCCNTENA`，不需要接调试器），
  给 SD 认卡命令超时用；毫秒级仍走 SysTick。
- 自写最小寄存器头（`bsl/stm32f4_regs.h`），不依赖 CMSIS / HAL / 标准外设库。
- EEPROM 用位操作 I2C（开漏 + 板上 4.7K 上拉），不引入硬件 I2C 外设：
  数据量只有 24 字节，硬件 I2C 的总线卡死恢复代码比重还大。

## 8. 启动安全与可靠性

细节与验收见 `docs/reqs/boot-safety.md`（REQ-SAFE-001）：

1. **boot 区写保护**：`scripts/secure.py protect` 三个档位——
   `secure.py protect enable` 保护 S0-S4（app 跑飞误擦 boot 会得到 `WRPERR`，但 boot OTA 也一起废掉）；
   `secure.py protect jumper` 只保护跳板 S0（**量产推荐**：跳板冻结、两个副本仍可 OTA）；
   `secure.py protect disable` 解除。boot 自己不修改选项字节，只在启动时读 OPTCR 报一句状态：
   `wrp: S0-S4 fully write-protected` / `wrp: jumper S0 frozen, copies A/B writable` /
   `warn: boot region S0-S4 not fully write-protected`。
   写选项字节必须清 `OPTCR.OPTLOCK`(bit0) 再置 `OPTSTRT`，否则只改了寄存器镜像（同会话读回"成功"、
   换会话就从 flash 重载回旧值）——这正是上板时抓到的那个坑。
2. **IWDG 正常运行归 app**：boot 正常路径不启动 IWDG，`fml_jump_to_image()` 也不碰它；
   唯一例外是故障驻留环（`bsl_wdt_start_fault()`，6 s 不喂，靠复位收场，v1.10）。
3. **复位源先说清楚**：读 `RCC_CSR` 打印 `reset cause: por|pin|iwdg|wwdg|sft|bor`，随后清标志。

### 8.1 PVD 擦写闸门（v1.4）

擦一个 128 KB 扇区要 1–2 s，这期间掉电会在目标槽留下半个镜像——A/B 双槽 + `btry` 防不住这个场景
（两槽都可能被写坏，`btry` 只能判"起不来"，判不出"为什么起不来"）。

- 阈值 **2.7 V**（`PWR_CR` PLS=5），`bsl_pvd_init()` 在 `bsl_time_init()` 之后开 PVDE。
- 检查点：擦除扇区**前**、写循环里**每 256 B** 各查一次 `PWR_CSR.PVDO`。
- 低压命中 → `bsl_flash` 返回 **-3**（-1 参数错、-2 硬件超时/错误），`fml_ota` 立即放弃整段升级并打印
  `[ota] abort: VDD below PVD threshold`，不写元数据、不切槽。
- **不做**掉电中断 + 数据抢救：boot 没有需要保存的运行态，中止擦写已经够用（REQ-SAFE-001 Q2）。
- 未启用 PVD（`bsl_pvd_enabled()==0`）时 `bsl_pvd_ok()` 一律返回 1——宁可没有闸门，也不能因为 PVD 建立失败卡死启动。

### 8.2 panic 现场记录（v1.4）

runtime 崩溃时把现场写进 EEPROM，boot 下次上电打印出来，解决"复位后只剩 `reset cause: iwdg`"。

- 位置：EEPROM **0xE0** 起 32 B（与元数据 0x00/0x80 不重叠，`scripts/parity.py` 守门）。
- 字段：`magic | kind | slot | count | pc | lr | cfsr | hfsr | rsvd | crc16`；CRC16-CCITT 覆盖前 28 B。
- `kind` 0–8：HardFault / MemManage / BusFault / UsageFault / Assert / Panic / IRQ / Stack / Heap。
- 写入方：runtime `apl/main/app_panic.c` 实现 `osl_panic_hook()`，写完记录 → 排空串口 → `HAL_NVIC_SystemReset()`。
  复位后 boot 打印 `last panic:` 并把 `btry+1`，第 3 次触发回滚——这是"A/B 槽自动救回来"的闭环。
- 两步提交：先写 body（`magic` 字段为 0），再补 `magic` 与 `crc16`；掉电只留一条 `magic=0` 的半记录，读侧直接判无效。
- boot 侧打印后 `fml_panic_clear()` 清掉，避免同一条记录反复报。

### 8.3 恢复模式串口命令行（v1.4）

`boot_recovery_enter()` 不再只认一个 `Y`，而是跑一个逐字符喂入的 shell（`apl/boot_cli.c`，`CLI_LINE_MAX=48`）：

| 命令 | 作用 |
| --- | --- |
| `help` | 列出命令 |
| `info` | 版本 / PVD 电压 / EEPROM 在位 / 元数据 / floor / 两槽校验结果（含 `sig=ok\|none`）/ 最后一条 panic |
| `slot a\|b` | `fml_meta_switch_slot()` 手动指定生效槽 |
| `clear` | 清元数据（两份副本都写 0） |
| `floor` | 查防降级下限 |
| `floor <n>` | 把下限提到 `n`（拒绝 `n` 大于两槽最高有效版本，避免一键自锁） |
| `floor 0` | 清除下限 |
| `sig` | 重算并打印两槽与两个 boot 副本的验签结果 |
| `bootup` | 进 boot 自身升级（收包到非活动副本 → 切记录 → 复位） |
| `bootinfo` | 看 boot 槽记录（active / btry / seq）与两个副本各自的版本、CRC、签名状态 |
| `bootclear` | 清 boot 槽记录（跳板回退到"按版本号选"，两份副本的内容不动） |
| `panic` / `pclear` | 查看 / 清除 panic 记录 |
| `sd` | 看 SD 卡类型、容量、包来源（文件 / 裸块）与包信息（只读，v1.6，v1.7 加来源行） |
| `sdupdate a\|b` | 把卡上的整包写进 A/B 槽，写元数据后复位（v1.6） |
| `sdupdate boot` | 把卡上的 boot 整包写进**非活动副本**，按包内 Reset 自动选，正在运行的那份会被拒（v1.6 / v1.12 改） |
| `usb` | 只看 USB 设备状态 / 协商速率 / 收发包数（**不启动**，见 6.3 的互斥说明） |
| `usbup a\|b` | 起 USB CDC 虚拟串口，用 YMODEM 把整包写进 A/B 槽（v1.8） |
| `usbup boot` | 起 USB CDC，把 boot 整包写进非活动副本并切记录（v1.8 / v1.12 改） |
| `upgrade` | 进 app 的 YMODEM 接收 |
| `faulttest` | 自检：立刻武装 IWDG 并 1 Hz 鸣叫，约 6 s 后看门狗复位（验证"响到复位"这条规则，v1.10） |
| `reboot` | 软复位 |

- 只提供**只读或低危**命令，不提供"擦某扇区""写裸 Flash"——恢复模式已经是最后一道防线。
  `floor <n>` 与 `bootup` 是仅有的两个会改 Flash/EEPROM 状态的命令，前者有上界保护，后者走完整校验。
- 设计成状态机而非阻塞读行：恢复循环每 tick 只取一个字符，红 1 Hz 闪 + 与灯同频蜂鸣的节奏不受影响（打印 `help` 那 600 B 期间灯会明显卡顿）。
- 快捷 `Y`/`y` 仍然有效，直接进 app 升级；`B`/`b` 进 boot 升级。

#### 8.3.1 自动重试上限（v1.12）

两槽都坏时每次复位都会再进恢复模式，没有上限就是"整夜闪灯 + 滴滴 + 6 s 复位"空转。所以要跨复位计数：

| 项 | 约定 |
| --- | --- |
| 计数位置 | EEPROM `0xA0`，16 B，`magic('RCVR')` + `cnt` + CRC16，坏记录按 0 处理（偏宽松，不会把人锁在外面） |
| 何时 +1 | `boot_recovery_enter(fault)` 且 `fault != 0`（两槽都坏、选槽无路可走）时 |
| 何时清零 | 成功跳转 runtime 前（`fml_recov_clear()`），所以只有"连续进不来"才会累积 |
| 上限 | `FML_RECOV_MAX = 5`；第 6 次打印 `give up auto-retry (6/5), red led keeps blinking, waiting for manual recovery` |
| 超限行为 | 不再武装 IWDG（不自动复位）、蜂鸣静音（`boot_ind_fault_mute()`），**红灯继续 1 Hz 闪**，停在 shell |
| 不受限的路径 | `faulttest`（`fault=2`）是自检手段，立刻武装 IWDG，不看计数；主动按 `R` 进来（`fault=0`）不计、不鸣 |

上板实测（擦掉两槽首扇区制造双槽无效）：`recovery attempt 1/5` … `5/5` 逐轮 6 s IWDG 复位，
第 6 次 `give up auto-retry (6/5)`；GPIO 采样 `I=0000` 恒为不响、红灯仍 500/500 ms 交替。

正常上电、A 槽有镜像时的日志：

```
===== stm32f429 bootloader v1.6 =====
[boot] reset cause: por
[boot] pvd: 3290 mV, ok
[boot] warn: boot sectors S0-S4 not fully write-protected
[boot] run
[boot] meta: slot=A btry=0 seq=7
[boot] floor: v2 (anti-rollback)
[boot] slot A: v3 build=0x6B7E1D42 size=23688 crc=0x953FE55D sig=ok
[boot] slot B: v2 build=0x5A11C3F0 size=22104 crc=0x1C9E77B4 sig=ok
[boot] boot slot A attempt 1/3
[boot] jumping to slot A
```

SD 卡升级（恢复模式 `sdupdate b`，卡上包比当前槽新）：

```
boot> sdupdate b
[sd] target slot B @0x08080000
[sd] package v4 payload=24896 crc=0x8D31A0C5
[sd] 16384/25024 B
[sd] 25024/25024 B
[sd] done, rebooting into slot B
```

卡不在位 / 包头不对（两种情况都不动 Flash）：

```
boot> sd
  card    : absent
boot> sd
  card    : sdhc/sdxc blocks=15523840 (~7580 MB, 1-bit mode)
  package : bad package header
```

被下限拦下的槽：

```
[boot] slot B: v1 build=0x2F0A9E11 size=19880 crc=0x77B1A2C8 sig=ok
[boot] slot B: v1 below floor v2, rejected
```

崩溃过、被回滚时的日志：

```
[boot] last panic: kind=HardFault count=2 slot=A pc=0x08011A2C lr=0x08010F41 cfsr=0x00008200 hfsr=0x40000000
[boot] boot slot A attempt 3/3
[boot] rollback: A -> B
```

`slot X:` 那行是"板上跑的到底是哪一版"的唯一凭证（`sig=ok|none` 是签名状态）；
`attempt n/3` 是回滚判据的现场读数。`warn` 那条在量产件上应该消失。


### 8.4 防降级下限（floor，v1.5）

需求 REQ-BOOT-012。CRC 与签名只能证明"包没坏、是我们签的"，证不了"这个版本还允许跑"——
签名密钥泄露过一次、或者产线上被刷了旧版本，就需要一条**单调不回退**的版本底线。

- 记录：EEPROM `0xC0` 起 12 B，`magic('FLOR') | ver_min | rsvd | crc16 | rsvd2`，CRC16-CCITT
  覆盖前 8 B；写完立即回读逐字节比对，不一致返回 `-4`。
- 生效点：两槽各自的 `fml_image_check` 通过后，若 `img_ver < ver_min` 则该槽置为无效并打印
  `below floor vM, rejected`。**校验通过但低于下限**的槽不参与选槽、也不参与回滚。
- **绝不自动提升**：自动把下限提到"刚跑过的版本"会把"新版本起不来 → 回滚旧槽"这条路锁死
  （旧槽版本号必然低于新下限）。所以只能人工在恢复模式 `floor <n>` 提升，而且拒绝
  `n` 大于当前两槽最高有效版本（打印 `refuse, no slot has vN (best vM)`）——
  否则一条打错的命令就能把板子锁成只能进恢复模式。
- 读不到记录（`-1`）视作下限 0，即未启用；读取失败（`-2`）也按 0 处理但日志会写
  `(eeprom unreadable)`——安全策略上宁可少拦，也不能因为 EEPROM 坏了不启动。
- 下限**不影响 boot 自己**：boot 包不看 floor，否则一次错误的 floor 会让 boot 也无法升级。

### 8.4.1 收包前预检（v1.11）

v1.10 及以前的 floor 只在**启动选槽**时生效：降级包能一路传完、擦完、写完、验签通过，
直到下次启动才被判 `below floor`。功能上没漏（旧版本最终没跑起来），但代价是白传 25 KB、
白擦 3~4 个扇区、白重启一次，日志上还很容易被误读成"升级成功了"。

现在的顺序：

```
发 'C' → 收块 0（size ver build [force]）
        → 容量检查 → floor 预检 ← 不合规：回 CAN，一个扇区都不擦
        → ACK 块 0 → 收首块 → 按包内 Reset 判归属 ← 落在运行区：回 CAN，同样不擦
        → 擦目标区 → 逐块写 → 整体校验 → 写元数据 → 软复位
```

- 只对 **app 槽**生效（`fml_ota_target_t.check_floor = 1`，由 `fml_ota_target_from_slot()` 置位）。
  boot 副本的目标置 0：boot 包与 app 是两套版本号，拿 app 的下限去卡 boot 包必然误拒。
- 版本取块 0 的**声明值**。这个值必须与包头一致，所以 `transfer.py ota` 改成直接从包头的
  `img_ver@6` / `build_id@20` 读（以前默认写 `ver=1`，实际包可能是 v9——两边不一致时
  "预检"会按错的值判断）。`-Ver` 仍可强制覆盖，但会打印不一致告警。
- `-Force`（块 0 第 4 个参数 `force=1`）跳过预检，日志打印 `warning: force=1, floor precheck skipped`。
  **它只绕过收包预检，不做别的**：boot 启动时的 floor 判定仍是最终闸门——实测时
  `floor 9` + `-Force` 发 v1 包，写入成功、`meta: slot=B`，重启后仍被判
  `slot B: v1 below floor v9, rejected` → 切回 A。真要降级只能先在恢复模式 `floor 0`。
- SD 通道（`fml_sdupdate`）从 v1.6 起就是这个顺序（`FML_SD_ERR_FLOOR` 在擦除之前返回），
  现在两条通道语义一致。

实测（COM6，`floor 9`）：

| 场景 | 设备日志 | 结果 |
| --- | --- | --- |
| 发 v1 包（`update-b.bin`） | `[ota] reject: pkg v1 < floor v9, slot untouched` | 槽 B crc 仍为 `0x74793775`，未被擦写 |
| 同上加 `-Force` | `force=1` → `floor precheck skipped` → 写入成功 | 重启后 `slot B: v1 below floor v9, rejected`，切回 A |
| `floor 0` 后再发 | `[ota] erase done` → `done: v1 ... sig=ok` | `meta: slot=B`，从 B 槽起 runtime |

### 8.5 镜像签名（HMAC-SHA256，v1.5）

需求 REQ-BOOT-013。防的是"能碰到串口的人随手刷一个自己编的固件"，算法与密钥边界见 §3.1。

- boot 侧：`fml_sign_verify(base, payload_size)`，返回 0 通过 / -1 未签名 / -2 算法不支持 / -3 验签失败；
  内部按 512 B 分块从 Flash 流式读，不占大缓冲（boot 只有 4 KB 栈 + 无堆）。
- 校验链：`fml_image_check` 在 CRC32 之后验签，`FML_SIGN_REQUIRE=1` 时未签名镜像返回 `-8`。
- 打包侧：`scripts/pack.py` 从 `fml_sign_key.h` 抠密钥、算 `HMAC(key, 头(sig 清零)+payload)`，
  并把 `sig_alg=1 / sig_len=32` 写进头；`pack.py` 打完后**强制 `--dump` 自检**，
  签名不对在 PC 上就失败，不会等到板子上才发现。
- 正确性验证方式：本机没有宿主机 C 编译器，SHA-256/HMAC 用 `verify_sha.py`
  把 `fml_sha256.c` 里的 `k_k[64]` 与初始 h 抠出来，按 C 的控制流等价复刻后与
  Python `hashlib`/`hmac` 对拍（长度 0..199 全覆盖 + 255/256/511/512/1000/5000/100000，
  key 长度 1/4/32/63/64/65/100 × 报文 0/1/55/56/63/64/65/1000/5000），全部通过。
- 边界（必须写清楚）：对称密钥在固件里可被读出，所以它防**伪造包**，不防**提取密钥**；
  真要做到后者需要 RDP + 安全启动，不在本期范围。

### 8.6 boot 自身 OTA（v1.5 起，v1.12 换结构）

需求 REQ-BOOT-014（旧结构）/ REQ-BOOT-015（现结构）。没有它，改一次 boot 就得把板子拆下来接 SWD。

**v1.12 的结构**：跳板 + boot 双副本，**升级只写非活动副本**，写完切 EEPROM 记录就生效，
下次复位由跳板跳过去。没有任何代码需要搬进 RAM——正在执行的那份副本全程不被动。

- 状态记录：`fml_bootslot.c`，EEPROM `0x10` / `0x90` 双副本各 12 B
  （`magic('BTSL') | seq | slot | btry | crc16 | rsvd`，CRC 覆盖前 8 B）。
  写法则与 `fml_meta` 一致：只覆盖较旧那份 + 回读校验，任何时刻至少留一份完整记录。
- 选哪个副本（跳板侧，见 §8.6 末与 `docs/design/boot-recovery.md` §4.2）：
  记录优先 → 记录无效按镜像版本 → 两份都不可用则停机。
- 收包：`fml_bootota_receive()` 目标 = `1 - 当前活动副本`，
  校验用 `fml_image_check_vec(base, size, &info, base+128, base+size)`——
  **Reset 必须落在目标副本自己的 payload 区间**（它就在原地执行，不搬家）。
  boot 区被写保护（`secure.py protect enable/jumper`）时先打印明确提示再返回失败。
- **擦除前先判归属**（v1.12 上板发现并修的第四个缺陷）：包头 128 B 里没有 Reset，
  Reset 在整包偏移 `0x84`，只存在于数据块中。原来的顺序"块 0 → 擦 → 收包"会让一个
  **给正在运行的那份链接的包**先把唯一备份副本擦成灰、再在校验里报 `reset out of range`。
  现在顺序是"块 0（大小/floor）→ 首块数据 → 按 Reset 判归属 → 擦 → 写"：
  Reset 落在活动副本区间直接拒 `FML_SD_ERR_ACTIVE (-11)`，落在两个区间之外拒 `-8`，
  两种都**一个字节都不擦**。1 KB 块必然覆盖 `0x84`；若发送端用 128 B 块，
  首块覆盖不到，则退化为事后校验（老行为）。
- SD 路径更聪明：`fml_sd_update_boot()` 先读包头，按 Reset 落在哪个副本决定写哪一份，
  卡上只放一个 `BOOT.BIN`；若包正好是当前运行的副本，返回 `FML_SD_ERR_ACTIVE` 并提示换另一份。
  串口/USB 现在与它同一套语义。
- `btry`（回滚计数）：跳板每次跳转前 +1 并落盘；**v1.13 起**只有跑到决策点才清——
  跳转 runtime 前与进恢复模式（`boot_recovery_enter()`）时各调一次 `fml_bootslot_clear_btry()`。
  连续 3 次没清掉 = 这份副本跑不完（初始化到一半挂、选槽或写元数据时挂），跳板换另一份。
  判据与 runtime 的 10 s 健康窗口同一思路，只是把"跑够 10 s"换成"走到决策点"；
  v1.12 及更早在 main 第一屏就清，等于只证明"副本能进 main"，跑不完的副本永远换不掉。

| 情况（旧结构，已删除） | v1.12 对应行为 |
| --- | --- |
| 无 pending 记录 | 无记录 → 跳板按版本选 A，boot 启动后不写任何标记 |
| 副本包校验失败 | 写非活动副本失败 → 返回错误，活动副本与记录都不动 |
| 运行区 CRC 已等于暂存 payload | 不存在这个状态：没有"待搬运" |
| 运行区被写保护 | 目标副本被写保护 → 收包前就报错 |
| 其余（关中断调 RAM 拷贝器） | 无拷贝器：擦的永远是另一份副本 |

**旧结构（v1.11，已删除）留档**：`fml_bootota_copy_ram()` 是 `.ramfunc` 拷贝器，
自己实现 unlock / 擦 S0-S3 / 编程 / 回读，成功后 `msr msp` + `bx pc` 进新镜像不返回；
掉电窗口"擦掉 S0 之后、写满之前"不可消除，只能 SWD 恢复——这正是换结构的原因。
`.ramfunc` 段与 `startup` 里的拷贝代码保留为空段（不影响产物），供将来需要时使用。

**跳板的代价**：S0 一旦开 WRP 就永久冻结，跳板 bug 只能 SWD 解除 WRP 重烧。
所以跳板按"冻结代码"标准写：无动态分配、无协议栈、无浮点、路径可穷举（实测 2743 B / 4 KB 预算）。
  这是接受该项需求时明确拍板的代价。



### 8.7 v1.6 代码审查与缺陷修正

对 `boot/` 全部 23 个源文件做了一轮缺陷审查（分层逐层看：bsl 外设 → fml 策略 → apl 流程），
修掉 7 处，全部落在"打包/收包/跳转"这三条最容易出错的边界上：

| # | 位置 | 缺陷 | 触发条件 | 修正 |
|---|------|------|----------|------|
| 1 | `fml_image_check_vec` | 长度判定写成 `hdr->size + 128 > region`，32 位加法回绕 | 擦到一半的 Flash 或卡上坏头读出 `0xFFFFFFxx`，反而"装得下"，随后 CRC32 在 4 GB 地址空间里跑一遍 | 改成减法 `hdr->size > region - 128`，并加 `size >= 8` 下限（小于 8 时 MSP/Reset 已经读到 payload 之外） |
| 2 | `fml_ota_receive` | 上界写成 `img_size > tgt->size`，少减了 128 B 头长 | 包声明 payload 恰好等于槽容量 → 尾部 128 B 写进**下一个槽的包头**（槽 A 末尾就是槽 B 起始） | 改成 `img_size > tgt->size - 128` |
| 3 | `fml_sdupdate` | 同一类回绕：`total = 128 + hdr.size` 先加再比 | 卡上坏包，`total` 回绕后通过容量检查，接着按回绕值逐块读卡 | 先按减法判 payload 上界，再算 `total` |
| 4 | `boot_cli_feed` | 用 `s_line[5]` / `&s_line[9]` 直接取参数 | 只敲 `slot` 或 `sdupdate` 就回车 → 下标越过字符串结尾，读到上一行残字符，命令被派发成别的意思 | 新增 `cmd_split()` 统一拆"命令名 + 参数"，参数用 `arg_is()` 整串比对（`sdupdate bogus` 不再当成 boot 升级） |
| 5 | `bsl_sd_init` | 认卡失败只清软件状态，`CLKCR/POWER` 留着 | 失败后重试（`sd` 命令敲两次）时卡可能停在上一次的传输态，第二次 CMD0 也救不回来 | 失败路径先 `CLKCR=0` 再 `POWER=0`；读块错误时作废"已认卡"缓存，拔插卡后能重新认 |
| 6 | `fml_jump_to_image` 的所有调用点 | 直接跳转不经过复位，boot 为 SD 卡打开的 PLL48 与 SDIO 时钟原样被 app 继承 | SD 升级失败回落到旧槽时跳转，app 看到的不是复位默认 RCC 状态 | 新增 `bsl_sd_deinit()` + `bsl_board_pll48_off()`，三个跳转点统一走 `release_before_jump()` |
| 7 | `boot_main` 第 6 步 | 只灭蓝灯就点绿灯 | 前面 boot 包升级失败点亮过红灯 → 红绿同亮，看起来像"半成功" | 跳转前 `bsl_led_all_off()` 再点绿灯 |

验证（本机已完成）：两个 UART 变体均 0 error 0 warning（`text 27132 / boot.bin 27148 B`，41.4%）、
`parity.py` 通过、`pack.py -t boot` 出具 `size=27148 sig=OK`；FAT32 解析器另有 host 单测（§8.9）。
第 1～3 条的判定改动用穷举对照表验证过：`0xFFFFFF90`、`0xFFFFFF80`、`size=0`、`size=4`
在旧写法下"通过"、新写法下"拒绝"；`payload = 0x70000`（等于槽容量）旧写法落盘末端 `0x08080080`
——正好压掉槽 B 的包头，新写法拒绝。

### 8.8 实机刷机验证（第一次上板，2026-12-19）

CMSIS-DAP（FireDAP-Pro，FW 2.0.0，Serial 3F5119D7615C39E0）连上后的实测数据：
`SWD DPIDR 0x2ba01477`、`device id = 0x20036419`、`flash size = 1024 KiB`、
`Single Bank 1024 kiB STM32F42x/43x/469/479`、`flash 'stm32f2x' found at 0x08000000`。

烧写序列（经 OpenOCD 脚本执行，三处全部 `** Verified OK **`）：

| 顺序 | 内容 | 地址 | 结果 |
|---|---|---|---|
| 1 | `stm32f4x mass_erase 0` | 整片 | 通过 |
| 2 | `boot.bin` 27148 B（v1.9，64 KB 运行区） | `0x08000000` | Verified OK |
| 3 | `update.bin`（A 槽，payload 24444 B） | `0x08020000` | Verified OK |
| 4 | `update-b.bin`（B 槽） | `0x08080000` | Verified OK |

串口（USART1 / COM6 / 115200 8N1）实测完整启动链：

```
===== stm32f429 bootloader v1.6 =====
[boot] reset cause: pin|sft
[boot] warn: boot sectors S0-S4 not fully write-protected
[boot] pvd: 2700 mV, ok
[boot] meta: slot=A btry=0 seq=3
[boot] floor: v0 (unset)
[boot] slot A: v7 build=0x6B260304 size=24444 crc=0x7A69CF0B
[boot] slot B: v7 build=0x6B260306 size=24444 crc=0xF4378CA9
[boot] boot slot A attempt 1/3
[boot] jumping to slot A
[HAL][bsl] board init: sysclk=168000000 Hz, vtor=0x08020080, uart=115200 8N1
[HAL][core] kernel: FreeRTOS V11.1.0 (CM4F port)
[HAL][core] kernel: tick=1000Hz heap=32768B
[HAL][bsl] ota meta: boot ok, attempt counter cleared
[HAL][bsl] [runtime] heartbeat 1..15, uptime 1000..15056 ms, ok
```

即：复位源识别、写保护自检、PVD、EEPROM 元数据双副本（`seq` 递增、`btry` 清零）、
A/B 槽逐槽验签与 CRC、选槽、跳转、runtime 侧 `VTOR` 重设、FreeRTOS 调度、
心跳节拍（1004 ms/次，与 1000 ms 配置相符）全部实物通过。

上板同时暴露并修掉 3 处只在实物上才会现形的缺陷：

| # | 位置 | 现象 | 根因 | 修正 |
|---|---|---|---|---|
| 1 | `bsl/bsl_time.c` | 打印到 `[boot] run` 之后彻底静默，灯光也不动 | 毫秒时基靠 SysTick 中断累加 `s_ms`；`PRIMASK=1` 时中断进不来，`bsl_time_delay_ms` 永远等不到 1 s | 时基改 `DWT->CYCCNT / 16000`（与中断无关），`bsp_time_init` 里 `cpsie i`；SysTick 只当参考计数器不开 `TICKINT` |
| 2 | `runtime/bsl/bsl_board.c` | 跳转后无任何输出、红灯不亮，PC 停在 `main+0xa` 的 `b .` | `HAL_Init()` 内部已按 HSE 25 MHz 配到 168 MHz，bsl 又配一遍 HSI→PLL；第二次配置要关掉"正在当 SYSCLK 的 PLL"，HAL 等待超时返回错误，`bsl_board_init` 返回 -2 | 删掉 bsl 里那份重复的 `clock_config()`（时钟单一所有者 = HAL），只保留 `rcc_prepare()`：非复位默认态先 `HAL_RCC_DeInit()` |
| 3 | `runtime/apl/main/app_main.c` + `hal/periph/src/hal_log.c` | `create led task failed` 后停机；日志多行粘成一行 | LED 任务栈 512 B < `configMINIMAL_STACK_SIZE`(256 字)=1 KB，被 `osl_task_create` 参数检查拒掉；`hal_log_mod_puts` 不补行尾 | 栈改 1536 B；`hal_log_mod_puts` 判末字符后补 `\r\n` |

第 1 条无关调试手段，冷启动同样会踩：只要有人在 boot 期间执行过一次 `cpsid i` 且没恢复，
整台设备就表现为"上电无反应"。第 2、3 条只在 `boot -> runtime` 热跳转 + 真实 FreeRTOS 配置下出现，
纯静态审查与单元级验证都发现不了。

调试期的一个注意点：`program <elf>` 会被 OpenOCD 的 ELF 段解析坑到（把文件偏移当
`0x10000000` CCM 地址，报 `no flash bank found` + `Verify Failed`），烧运行区要用裸 `boot.bin`。

### 8.9 FAT32 只读解析（v1.7）与它的 host 单测

`fml_fat32.c` 与硬件无关：只吃一个"读 512 B 块"的回调，所以在 PC 上用真镜像就能把
挂载、目录查找、簇链、越界全部跑一遍，不必上板。host 单测工程（`make_fat32.py` 造盘 +
`test_fat32.c`）原放在 `boot/tests/fat32_host/`，**2026-12-28 已随 `boot/tests` 整体删除**；
下面这份覆盖清单保留下来，作为以后重建该测试的回归口径。

单测覆盖：MBR 分区盘、超级软盘（BPB 在 LBA 0）、LFN 项/已删除项/卷标/子目录项跳过、
尾簇不满、非对齐与乱序读、越界必须报错、断链必须报 `cluster chain corrupt`、全零盘必须拒绝。

**这套测试抓到两个真缺陷，都是"看着对、其实错"的那类**：

| # | 位置 | 现象 | 根因 | 修正 |
|---|---|---|---|---|
| 1 | `fml_fat32.c` `chain_at` | 每个簇都返回上一簇，文件长度对、内容整段重复 | 顺序读用"上一簇"缓存加速，前进步数写成 `i = idx`，循环体一次都不执行 | 改成 `i = s_chain_idx`（缓存里存的是 idx-1 号簇） |
| 2 | `fml_fat32.c` `name_eq` | 调用方传小写名就找不到文件 | 只把卡上那份折叠成大写，参数那份没折叠 | 两边都折叠再比 |

第一个缺陷第一次跑测试时**没被发现**：当时的测试载荷用 `(i*31+7)&0xFF`，
周期 256 而整簇错位是 4096（256 的整数倍），错位后字节完全一样，sha256 竟然也对得上。
换成固定种子的随机流后立刻暴露。**"测试自己给出假绿"比没有测试更危险**，
这也是现在这版 README 里专门留一条记录的原因。

体积：`fml_fat32.c` 约 2.1 KB（`text`），两个 512 B 静态缓冲进 `.bss`（+1.1 KB），
不占栈。上板后在 `boot.bin 27148 B / 41.4%` 的前提下仍余 **38.8 KB**。
本模块已随新 boot 一起烧进板子并跑通完整启动链（§8.8 的链路在新固件上复现），
但**还没插真实 SD 卡跑过一次文件升级**——这一步仍列在 `roadmap.md` 的待上板清单里。

## 9. 构建与烧录

编译期可调的宏全在 `project\boot_defconfig`（一行一条 `NAME=VALUE`），`build.py` 读它转成
`-D` 传给编译器，头文件里对应项都写成 `#ifndef` 默认值 —— 所以改配置只改这一个文件，
不用翻 bsl/fml 的头文件。`build.py` 对配置做三项硬校验：格式不对、宏名不在白名单（拼错）、
缺任何一条已知宏，都直接报错停下（缺项等于让默认值偷偷生效，比报错更危险）。

| 宏 | 现值 | 含义 |
|---|---|---|
| `BSL_LED_ACTIVE_HIGH` | 0 | LED 极性：0 低电平点亮（共阳）/ 1 高电平点亮 |
| `BSL_BUZZER_ACTIVE_HIGH` | 1 | 蜂鸣器极性：1 = 高电平鸣叫（PI11 经 SS8050） |
| `BSL_LOG_BAUD` | 115200 | 控制台/日志口 USART1 波特率（PC 侧 COM6） |
| `BSL_UP_BAUD` | 115200 | 升级数据口 USART3 波特率（PC 侧 COM5） |
| `BSL_BUZZER_ALARM_MAX_MS` | 30000 | 故障报警最长鸣叫（ms），只允许往下调 |
| `FML_TRY_MAX` | 3 | 同一槽允许的连续启动尝试次数，超了切另一槽 |
| `FML_RECOV_MAX` | 5 | 连续进恢复模式上限，到了不再自动复位 |
| `FML_YMD_DATA_MAX` | 1024 | YMODEM 数据段长度（1K 包） |
| `FML_YMD_RETRY_MAX` | 10 | YMODEM 单块重传上限 |
| `FML_SD_PKG_LBA` | 1024 | SD 卡升级包裸块起始 LBA（512 B/块）；`transfer.py sdcard` 从同一处读，不会各写一个数 |
| `FML_SIGN_REQUIRE` | 1 | 必须验 HMAC-SHA256 签名；置 0 仅限产线调试 |

不在这个文件里的：`JUMPER_PROTO` / `JUMPER_JUMP`（跳板形态，由 `build.py s0` 分支钉死）、
分区基址与长度（真源 `fml\fml_image.h`，`--defsym` 传入，`parity.py` 交叉核对）、
串口分工（板上接线固定）。

改变默认值的后果要自己算：`FML_TRY_MAX` 与 `FML_RECOV_MAX` 影响自动恢复节奏，
`FML_SIGN_REQUIRE=0` 等于放弃"包被篡改 / boot 刷错源"的防线（`pack.py` 仍在签名）。
`build.py` 每次会把生效的 11 项打印在第二行，先看那行再上板。

`FML_SD_PKG_LBA` 额外被 `parity.py` 卡住：它要求 defconfig 的值、`fml_sdupdate.h` 的
`#ifndef` 默认值（host 单测用这个）、以及 `common.py` 里 `SD_LBA_DEFAULT = 0`（
即"从 defconfig 读"）三者一致，任一处漂了都退出码 1。

```powershell
cd boot
python .\scripts\build.py                                   # -> build\boot-a.bin / boot-b.bin（两份副本）
python .\scripts\build.py a                           # 只出副本 A
cd ..\runtime
.\scripts\build.ps1 -Jobs 4                   # A 槽镜像 -> runtime.bin
.\scripts\build.ps1 -Slot b -Jobs 4           # B 槽镜像 -> runtime-b.bin
cd ..\boot
python .\scripts\pack.py              # A 槽包：默认取 runtime.bin      -> update.bin
python .\scripts\pack.py -s b      # B 槽包：默认取 runtime-b.bin    -> update-b.bin
python .\scripts\pack.py -t boot -s a -v 13   # boot 副本 A 包 -> boot_update_a.bin
python .\scripts\pack.py -t boot -s b -v 13   # boot 副本 B 包 -> boot_update_b.bin
# 跳板（S0）：源码在 apl\main.c，由 boot 的构建脚本统一产出 -> boot-s0.bin
python .\scripts\build.py s0                         # -> build\boot-s0.bin（带向量表，可烧 S0）
python .\scripts\flash.py migrate --dry-run             # v1.11 -> v1.12 一次性迁移，先看命令
python .\scripts\flash.py migrate                     # 副本 B -> 跳板 -> 副本 A（不动 app 槽）
python .\scripts\flash.py all                         # 全片擦除 + 跳板 + 副本 A + B 槽镜像
python .\scripts\flash.py jumper|boota|bootb          # 只换某一段
python .\scripts\flash.py a|b                         # 只换 app 槽（0x08020000 / 0x08080000）
python .\scripts\secure.py protect query|enable|jumper|disable   # boot 区写保护
```

第一个位置参数 `mode` 是 `all` / `migrate` / `jumper` / `boota` / `bootb` / `a` / `b`。
`migrate` 走 **副本 B → 跳板 → 副本 A**：写 S4 时旧 boot 还在跑，写跳板时 S4 里已有整份 B，
写 A 半途掉电跳板还能退回 B，所以这一次性迁移本身是掉电安全的，代价是两份 boot 包都得先打好。
**`flash.py boot` 已废弃并会直接报错**：`boot.bin` 现在链接在 `0x08004080`，
烧到 `0x08000000` 会整体错位 128 B（旧脚本的习惯命令，必须拦住）。
`pack.py -t boot` 会校验 Reset 落在任一副本的 payload 区间，防止把 app 包当 boot 包打。

### 9.1 为什么每个副本各有 2 个产物

| 产物 | 形态 | 唯一用途 |
|---|---|---|
| `build\boot-a.bin` / `boot-b.bin` | 裸镜像，首 8 字节 = MSP + Reset | 不直接烧：它就是副本的 payload |
| `build\boot_update_a.bin` / `_b.bin` | 128 B 头 + 同一份 payload | 进升级通道（卡上 `BOOT.BIN`、boot OTA、串口），也用于 `flash.py boota|bootb` 整包烧写 |

副本区间是 `[128 B 头][payload]`，所以烧副本一律写**整包**（不剥头）；
剥头只在"要把 payload 单独放到别处"时才需要，v1.12 已经不需要这个动作。

两份 payload 来自同一份源码、按两个基址各链一遍（共用同一份 `stm32f429.ld`，`--defsym` 传两个基址），
所以 `boot-a.bin` 与 `boot-b.bin` 尺寸相同（当前 29812 B）但内容不同。

跳板的产物（S0 只是启动链的第一段，单独链接在 `0x08000000`，不与副本共用镜像）：

| 产物 | 构建命令 | 首 8 字节 | 用途 |
|---|---|---|---|
| `build\boot-s0.bin` | `scripts\build.py s0` | `00 00 02 20` + Reset | `flash.py` 烧到 S0，复位后 CPU 直接从这张表取 MSP |

S0 必须有向量表（`main.c` 的 `g_isr_vector`，`.isr_vector` 段固定在 `0x08000000`），
否则复位时 CPU 会把代码字节当栈顶，芯片永远起不来。`build.py s0` 收尾自检这一点，
`flash.py` 的 `Assert-Jumper` 也会再拦一次。

- `build.py` 链接成功后自动比对 `boot_update_a.bin` / `_b.bin` 的包头与对应 `boot-{a,b}.bin`：
  - 包头 `crc32` 与包内 payload 实测不符 → **ERROR 包自身损坏**；
  - 包头 `size`/`crc32` 与当前 bin 不符 → **WARN 包已过期**（改完代码忘了重打，拷上卡就是刷旧固件），
    并打印重打命令。

**写保护与烧录的先后关系**：启用 WRP 后全片擦除会报 `WRPERR`，
标准流程是"`disable` → 烧 → `jumper`（或 `enable`）"。用 `enable`（S0-S4 全保护）会让 boot OTA 失效，
因为两个副本都收不了包——这正是 `jumper` 档存在的理由。

改源文件时记得同时更新 `scripts/build.py` 的 `SOURCES`（唯一的构建入口；启动文件 `hal/startup_stm32f429xx.s`、链接脚本 `hal/stm32f429.ld` 三份镜像共用，地址由 `--defsym` 传）。

两侧共用的 EEPROM 布局（元数据 / floor / boot 槽记录 / panic）与分区地址改完必须跑一次一致性检查：

```powershell
python boot\scripts\parity.py    # 退出码 0=一致；1=差异，会打印是哪一项
```

它现在守的东西：区域不重叠、逐段不越 256 B、`CRC_SPAN <= REC_SIZE`、boot 槽记录 8 B 页对齐、
五段分区首尾相接（跳板 → bootA → bootB → A 槽 → B 槽，B 不越 1 MB）、
**`build.py` 传给链接脚本的 ORIGIN/LENGTH 与 `fml_image.h` 对齐**，
以及 `pack.py` 的 `HDR_SIZE`/`SIG_OFF` 与 C 侧 `fml_image_hdr_t` 对齐。

当前 boot 体积（v1.13，`-Os`，两份副本同尺寸）：`text 30408 B / data 16 B / bss 7096 B`，
`boot-a.bin 30424 B` = 副本 A 容量（49024 B）的 **62.1%**，`boot-b.bin` = 副本 B（65408 B）的 46.5%。
比 v1.11 的 28920 B 多 380 B：`fml_sdupdate.c` 的"按包选副本 + 拒绝自身副本"逻辑，
以及写保护日志的三态分类。
新增代码没有 `.ramfunc`（搬运器已删）。
（链接期用 `-Wl,--no-warn-rwx-segments` 消掉 `LOAD segment with RWX permissions` 噪音。）

### 9.3 v1.9 上板实测（历史记录，结构已被 v1.12 取代）

> 下面这条链路是**旧结构**（运行区 64 KB + 暂存区 S4 + RAM 拷贝器）的实测记录，
> 保留作为"为什么必须换结构"的一手证据。v1.12 的对应验证见
> `docs/design/boot-recovery.md` §10（T1–T7，尚未上板）。

旧结构下 `flash.py boot` 才是对的（那时的 `boot.bin` 就链接在 `0x08000000`），
脚步记录如下：

| 步骤 | 命令 | 实测输出 |
| --- | --- | --- |
| 1. 运行区留 v1.10（含 `bootpend`） | `flash.py boot` | banner `bootloader v1.10` |
| 2. 把 v1.11 整包直接写进暂存区 S4 | `openocd ... flash write_image erase boot_update.bin 0x08010000 bin` | `wrote 65536 bytes`，`verified 27280 bytes` |
| 3. 进恢复 shell 置 pending | `R` → `bootpend` | `bootpend: stage v11 ok, pending set, rebooting` |
| 4. 启动闸门搬 S0-S3 | —— | `[boot] boot-ota: pending v11` → `copying 27148 bytes from stage to run area ...` |
| 5. 新 boot 起来 | —— | banner `bootloader v1.11` → `run area already updated, clear pending` → `jumping to slot A` |
| 6. A/B 两槽 | `info` | `slot A @0x08020000 ok v9 ... sig=ok` / `slot B @0x08080000 ok v9 ... sig=ok` |

为什么要加 `bootpend`：串口 YMODEM 的接收态只维持几秒的 `'C'` 握手，上位机脚本分两个进程
接力几乎必然错过（本轮实测连续失败 4 次，报 `[ota] timeout waiting for sender`）。
`bootpend` 把"暂存区已有合法包 → 置 pending → 复位"拆成一条命令，让 SWD/SD 写好 S4 之后
可以立刻收尾；同时也把这次真正需要验证的搬运代码完整跑了一遍。

顺带修掉两个真缺陷（都已上板复现 → 修复 → 复测）：

1. `bsl_flash_wrp_run_area / _stage_area` 原来写成 `OPTCR & 掩码` 再和 `0x3/0xF/0xC` 比，
   实际比的是 bit4..7（恒 0），于是**永远报"已保护"**，boot 自更新第一步就 `stage S4 is
   write-protected` 失败（rc=`0xFFFFFFFE`）。现在统一 `(FLASH_OPTCR >> 16) & 0x1F` 再判。
2. 运行区/暂存区尺寸从 `0x8000` 改 `0x10000` 后，`parity.py` 增加扇区表自洽校验
   （逐区域核对"扇区跨度之和 == 声明 size"且"起始扇区累加 == 声明 base"），防止再次
   出现"宏改了、扇区没改"。

### 9.4 v1.10 上板实测（故障蜂鸣 → IWDG 复位，boot / runtime 同一逻辑）

把"限时 30 s 静音"改成"响到看门狗复位"后，两条路径都在板子上跑过一遍（COM6 @115200）：

| 路径 | 触发方式 | 实测输出 |
| --- | --- | --- |
| boot 故障态 | `R` 进 shell → `faulttest` | `[boot] fault test: beeping until watchdog reset (6 s)`（v1.10 文案；v1.12 起为 `red 1 Hz + beep, until watchdog reset (6 s)`）→ 约 6 s 后 → `[boot] reset cause: pin\|iwdg` + `[boot] note: watchdog reset` → 正常选槽、跳 A。**2026-12-21 打时间戳复测：起算到复位 5.83 s**（此前 IWDG 基准有误、实际 3.70 s，见 §8.2 注） |
| runtime 故障态 | 调试器把 `s_fault_code` 写 `0xDEADBEEF`（`mww 0x20000068`） | `runtime fault: code=0xdeadbeef, red led 1 Hz, beeping until wdt reset` → 心跳继续打 `FAULT 0xdeadbeef` 约 6 s → `reset cause: pin\|iwdg` → boot 重新跳 A、心跳恢复 `ok` |

要点：IWDG 只在故障态武装且**不再喂**；boot 正常运行路径与跳转前都不碰它，所以
"boot 开了狗、runtime 却被狗咬"这种事不会发生。运行期若要给 runtime 加常规喂狗，
必须先把 IWDG 的启动权完全交给 runtime（另开一轮，不在本次范围）。

## 10. 待确认 / 已知限制

- **基础启动链已实物验证（§8.8，2026-12-19）**：CMSIS-DAP 烧写三区均 Verified OK，boot 打印、EEPROM 元数据、A/B 验签选槽、跳转、runtime FreeRTOS 与心跳全部通过。
  仍未做实物验证的：YMODEM 串口升级、floor 手工提升、boot 自更新整链、SD 认卡与 SD 升级、写保护档位。
- **USB 通道（v1.8）的验证边界**：台架验过 HSE→48 MHz、OTG 核初始化、`usb` 状态、`usbup` 的
  `wait-host` 超时与失败收摊、以及 USB 会话结束后启动链/runtime 不受影响；
  **PC 侧枚举成 COM 口、以及整包 YMODEM 传输未验**——需要把 J83 插到 PC 上跑一次
  `usbup a` + `transfer.py ota COMx --no-trigger`。
- **签名密钥目前是明文开发密钥**（`fml/fml_sign_key.h`），量产前必须替换；
  且对称方案只防伪造、不防提取，真要防提取得上 RDP + 安全启动。
- **boot 自更新的掉电窗口**（§8.6）在现结构下无法消除，只能靠"升级时不断电"；
  换结构可消除，方案见 `docs/design/boot-recovery.md`（跳板 + boot 双副本，未实施）。
- RDP 未启用：产线收尾脚本 `boot\scripts\secure.py provision`（`--wrp run|enable|none` / `--unlock` / `--simulate` / `-y`）已就绪并在实机跑通模拟流程，但 level 1 会让 SWD 永久不可读，默认不置。PVD（8.1）、panic 记录（8.2）、恢复模式命令行（8.3）、
  floor（8.4）、签名（8.5）、boot 自更新（8.6）、SD 卡通道（6.2）分别已在 v1.4 / v1.5 / v1.6 落地。
- **SD 卡通道的限制**（v1.6 裸块 / v1.7 文件）：
  - **只认根目录的 8.3 名**（v1.7）：`RUNTIME.BIN` / `BOOT.BIN` 放在根目录即可；长文件名、子目录、exFAT 都不认，
    这类卡要回到裸块写法（`seek=1024`）。卡不是 FAT32 时自动走裸块，无需改配置。
  - **卡必须能被 SDIO 认到**：劣质卡/接触不良会报 `no card`。文件模式要求卡是 FAT32（FAT16 / exFAT 会 mount 失败并自动回落裸块）。
  - **1 位模式**：只用 CLK/CMD/D0，D1/D2/D3 不接（D2/D3 留给 USART3）。所以带宽上限低，
    满槽 384 KB 约 10 s 量级，其中大头是 Flash 逐字节编程，不是卡。
  - **SDSC（≤2 GB）不承诺容量**：CSD v1 的容量字段本驱动不复刻，`blocks` 返回 0；
    包长度检查退化为"只查目标区大小"。用 ≥4 GB 的 SDHC 卡没有这个问题。
  - **文件长度不必是 512 的整数倍**（v1.11 修）：包长 = 128 B 头 + payload，基本不会对齐 512。
    `src_read_block()` 文件分支允许末块短读并补 0xFF（只写 `total` 字节，补齐部分不进 Flash）；
    修之前这里要求"剩余 ≥ 512 B"，表现是文件拷进卡后刷到最后一块报 `read failed at block N`。
  - **包名必须落成 8.3**：`runtime.bin` / `RUNTIME.BIN` 都会存成短名 `RUNTIME BIN`，能认；旧名 `UPDATE.BIN`（短名 `UPDATE BIN`）仍作为 app 备选接受；
    但 `update-b.bin` 这种会被 Windows 写成 `UPDATE~1.BIN`，**认不到**（`sd` 里 `root has no file entry`）。
    要刷 B 槽就用 `sdupdate b`，包名仍叫 `RUNTIME.BIN`。
  - **文件升级待插卡实测**（截至 v1.11）：`sd` 已在实机跑通（认卡 / FAT32 挂载 / 根目录扫描 / 裸块标签），
    `sdupdate` 的空卡失败路径也已验（`bad package header` 后回落到可用槽，Flash 未动）。
    真包从卡刷入这一串等用户把 bin 拷进卡后验证（`roadmap.md` 待上板清单）。
- 蜂鸣器音量软件不可调：只能改硬件（R25 基极电阻/串限流）或把 `BSL_BUZZER_ON_MS` 调短。
- EEPROM 缺失时退化：只认 A 槽、不回滚、floor 视作未启用，日志会打 `meta: none`。
- 参考工程把 PH10/11/12 复用成 TIM5_CH1/2/3 做调光；本 bootloader 只做亮/灭，不接 PWM。

## 11. v1.10 验收轮发现并修掉的三个链路缺陷（2026-12-20）

这三个都属于"流程走完、日志报成功、实际没生效"的静默失败，验收前从未暴露。

| 编号 | 缺陷 | 后果 | 修法 |
| --- | --- | --- | --- |
| D-1 | `fml_ota.c` 是全仓唯一没调 `bsl_flash_unlock()` 的擦写路径 | `FLASH_CR` 写不进 LOCK 状态，擦除/编程被硬件丢弃，`flash_wait_done()` 也不报错；串口/USB 升级"擦除完成"后槽内容一字未变 | `fml_ota_receive()` 拆成解锁包装 + `ota_receive_body()`，出口统一上锁 |
| D-2 | `link_flush()` 的 UART 分支写成自调用（应为 `bsl_uart_rx_flush()`） | 进升级即可能死循环，收不到第一包 | 改调 `bsl_uart_rx_flush()`（现为 `fml_ymd_flush()`，见 §12.1） |
| D-3 | 头部 ACK 后多发一个 `'C'`；`recv_block()` 超时早退留残字节 | 上位机把 `'C'` 当"重发本块"，块号错位，块 2 起永久 NAK，最后 `short image: got 1024 of 24996` | 头部只回 ACK；每条失败路径先 flush（现为 `fml_ymd_recv_block()`）；`transfer.py ota` 块 0 后无 `'C'` 时按 ACK 直接发数据 |

修完的实测（COM6，`update-b.bin` 24996 B）：`[ota] done: v1 payload=24868 crc=0x74793775 sig=ok`
→ `upgrade ok, rebooting` → `meta: slot=B` → 从 B 槽正常起 runtime。
随后擦空 B 槽复位，`slot B: invalid` → `boot slot A attempt 1/3` → 跑 A，`attempt counter cleared`，
回滚链同样成立。完整台账见 `reqs/acceptance-ledger.md`。

## 12. apl 层内部结构（v1.10 重构）

原来 `apl/boot_main.c` 一个文件 726 行，同时管启动顺序、灯语、四条升级通道、
恢复命令行和故障蜂鸣。现在按"改哪类事动哪个文件"拆开，`boot_main.c` 只剩
启动顺序与选槽策略：

| 文件 | 职责 | 不该做的事 |
| --- | --- | --- |
| `apl/boot_main.c` | 自检 → 触发窗口 → 选槽 → 落 btry → 跳转 | 不写灯语颜色、不收包 |
| `apl/boot_ind.c` | 灯语：蓝 1 Hz / 蓝常亮 / 绿常亮 / 红常亮 / **红 1 Hz 闪 + 同频蜂鸣** | 不判断业务状态 |
| `apl/boot_log.c` | 槽摘要、panic 现场、升级进度格式 | 不决定控制流 |
| `apl/boot_update.c` | 四条通道的驻留段、失败回退、自动选槽 | 不定义颜色与日志格式 |
| `apl/boot_recovery.c` | 恢复环、CLI 动作派发、驱动故障灯语与 IWDG | 不实现具体通道、不自算灯相位 |
| `apl/boot_cli.c` | 逐字符解析，只回报 `BOOT_CLI_ACT_*` | 不直接操作硬件 |
| `apl/boot_version.h` | 版本号唯一出处 | — |

跳转前的板级收尾也从 `boot_main` 的静态函数搬成 `bsl_board_release_all()`
（闭嘴、停 USB、关 SDIO 与 PLL48）——它本来就是 bsl 层的事，四条通道都会用。

拆分前后行为等价：`text 27452 / boot.bin 27468`（拆分前 27512 / 27528），
`-Wall -Wextra` 0 告警。上板回归：启动链、`R` 恢复 shell、`faulttest` 到 IWDG 复位、
串口 YMODEM 升级到 B 槽并跳转，逐项与拆分前日志一致。

### 12.1 fml 层的 YMODEM：传输层与会话层分开（v1.10）

`fml_ota.c` 原来 466 行里混着两件事：字节怎么进出（链路选择、CRC16、块收发）
和一次升级的完整会话（块 0 解析、擦除、写 Flash、EOT 收尾、整包校验）。
后者才需要知道槽和镜像头，前者跟"升级"没有半点关系。现在拆成：

| 文件 | 职责 | 对外符号 |
| --- | --- | --- |
| `fml/fml_ymodem.c` | 链路选择（串口 / USB CDC）、带超时读写、flush、XMODEM CRC16、块收发与抗错位 | `fml_ymd_*` |
| `fml/fml_ota.c` | 会话层：块 0（文件名 + `size ver build`）→ 首块判归属（Reset 落错副本就拒，不擦）→ 擦目标 → 逐块写入 → EOT → `fml_image_check_vec` | `fml_ota_*` |

- 常量全部搬到 `fml_ymodem.h`（`FML_YMD_DATA_MAX` / `FML_YMD_BYTE_MS` /
  `FML_YMD_START_MS` / `FML_YMD_RETRY_MAX` 与控制字节），`fml_ota.c` 不再自带一份。
- `fml_ota_set_link()` / `fml_ota_link()` 保留为转发壳，`boot_update.c` 的调用点不改。
- 日志仍然只走串口：USB 链路上只有握手字节，混进日志会把上位机解析搞乱——这条约束
  现在落在 `fml_ymodem.c` 的注释里，因为它才是唯一知道"当前是哪个链路"的地方。
- 代价是 3 个跨编译单元的调用：`boot.bin` 27468 → 27516 B（42.0%），仍零告警。

上板回归（COM6）：`update.bin` 24932 B → `[ota] done: v9 payload=24804 crc=0xE2861B66 sig=ok`
→ `upgrade ok, rebooting` → `meta: slot=A` → `boot slot A attempt 1/3` → 起 runtime。
顺带验到反向保护：把 B 槽镜像误发到 A 槽，`[ota] verify failed after write: reset out of range`
→ `fallback to slot B`，不会把跑不起来的镜像留在主槽。

## 13. v1.11 上板验证轮（2026-12-20）

本轮把功能清单里 42 项"未上板"逐项上板，验掉 23 项；剩下 19 项需要额外硬件或人工介入，
逐项理由见 `docs/reqs/bootloader-features.xlsx` 的"上板验证"列。

### 13.1 验证中发现的两个真缺陷

1. **板上镜像 ≠ 构建产物**：`help` 里没有 `faulttest`，但 `build\boot.bin` 有该串。
   OpenOCD `dump_image 0x08000000 0x10000` 回读板上 flash 同样没有——板上跑的是更早的
   v1.11 构建（版本号对、内容不对）。重烧 v1.12 的 boot 副本（`flash.py migrate` / `boota`）后正常。
   教训：版本号相同不代表内容相同，验证前先回读确认。
2. **`runtime/apl/main/app_fault.c` 的 `s_fault_code` 是死代码**：全 runtime 只有它自己
   set/clear/get，没有消费者调用 `app_fault_pending()`。原先记为"已验证"的
   "注入 `s_fault_code` → 蜂鸣到 WDT"在 `app_main.c` 重构后已失效。

### 13.2 新增的调试注入点（runtime，CCM 段）

| 地址 | 语义 |
| --- | --- |
| `0x1000FFF0` | panic 计数：写 n → 连续 n 次启动期 panic，每次减 1 |
| `0x1000FFF4` | LED 故障码：写非 0 → 置故障灯语 + 蜂鸣，随后清零 |

放 CCM 而不是 `.bss`：`.bss` 复位清零，无法"先写、再复位"制造启动期崩溃。写入用
OpenOCD `mww`（AHB-AP 直写，不需要停机；本板 `halt` 常报 unknown state，但 `mww` 有效）。

踩过的坑：注入字最初放 `0x2001FFF0`（SRAM 顶端），恰在初始 SP-16 处，主函数 prologue
push 一压就变成栈噪声，板子反复以 `runtime fault: code=0x200080a0` 循环故障。

### 13.3 本轮实测

| 项 | 动作 | 板上证据 |
| --- | --- | --- |
| boot 侧故障蜂鸣到 IWDG | CLI `faulttest` | `fault test: beeping until watchdog reset (6 s)`（v1.12 起文案为 `red 1 Hz + beep, …`）→ `reset cause: pin\|iwdg`；2026-12-21 复测 5.83 s |
| runtime 故障灯语 + 蜂鸣 | 写 `0x1000FFF4=0xFA000001` | `runtime fault: code=0xfa000001, red led 1 Hz, beeping until wdt reset` → `pin\|iwdg` |
| panic 记录落盘 | 写 `0x1000FFF0=1` | `PANIC: fault injection: panic path` → 下次 boot `last panic: count=1 slot=B pc=0x08080539` |

### 13.4 v1.7 故障灯语实测（2026-12-20，运行态直读 GPIO）

采样方式：OpenOCD `init` 后**不 halt**，每 100 ms 用 AHB-AP 读 `GPIOH->ODR(0x40021C14)` 与 `GPIOI->ODR(0x40022014)`；
灯低电平点亮，所以 `bit=0` 是亮；蜂鸣高电平响，`bit11=1` 是响。

| 项 | 动作 | 板上证据 |
| --- | --- | --- |
| boot 故障红闪 + 同频蜂鸣 | 恢复 shell 发 `faulttest` | `H=1800`（红亮）/`H=1C00`（全灭）各约 500 ms 交替；`I=0800` **只在红亮段第一个采样点**出现；日志 `[boot] fault test: red 1 Hz + beep, until watchdog reset (6 s)`，约 6 s 后 IWDG 复位 |
| runtime 故障黄闪 + 同频蜂鸣 | 写 `0x1000FFF4=1` | `H=1000`（bit10/bit11 同时为 0 = R+G = 黄）/`H=1C00` 交替；`I=0800` 与黄亮同相；日志 `runtime fault: code=0x00000001, yellow led 1 Hz + beep, until wdt reset`，约 6 s 后 IWDG 复位（当时量到 3 s，是 IWDG 基准 bug，2026-12-21 修正后 5.84 s）、跳板 `rec slot=A` 重启后心跳 `ok` |

> 13.3 表里 v1.10 的两条日志文案已被 v1.7 取代：`red led 1 Hz` → `yellow led 1 Hz + beep`；`beep 1Hz` → `red 1 Hz + beep`。
| 崩溃计入回滚 | 写 `0x1000FFF0=3` | btry 0→1→2→3 → `rollback: slot B tried 3 times without clearing btry` → A 起 runtime → `counter cleared` |
| CRC 篡改 | `t-crc.bin`（payload 翻字节、头 crc 不动） | `verify failed after write: crc32 mismatch` → `upgrade failed=0xFFFFFFFB` |
| 签名篡改 | `t-sig.bin`（payload 翻字节 + 头 crc 重算） | `verify failed after write: signature mismatch`；证明 CRC 与 HMAC 是两道独立闸门 |
| 恢复模式驻留 | 进 `R` 后静置 110 s | 仍在 `boot>`，无自动重启 |
| shell 内 upgrade | 发 `upgrade` | `upgrade: entering ymodem` → `upgrade mode, target slot A` → `[ota] waiting for package header ...` |
| 元数据清除 | CLI `clear` | `clear: done` → `meta: none (EEPROM missing or blank), default to slot A`，seq 从 1 重建 |
| 槽恢复 | `update.bin` 写 `0x08020000` | `mdw` 读到 `544f4f42 00090002 000060e4 e2861b66` → `slot A: v9 ok` |

### 13.4 烧写的两个硬约束（重复确认）

- 直接 `flash write_image` 写裸 `runtime-b.bin` 到 `0x08080000` 会让槽变 `invalid`——槽基址
  必须先是 128 B 镜像头。

  `build\update.bin` 到 `0x08020000`。
- OTA 永远刷"另一个"槽：meta 指向 B 时 `Y` 目标就是 A。要更新 B 只能直接烧 `update-b.bin`。

### 13.5 USART3 升级通道实测（2026-12-20）

硬件：USART3（PC10/PC11，AF7）经 USB-TTL 接到 PC，占用 **COM5**（FTDI FT232）；USART1 仍是 COM6（CH340）。

| 项 | 结论 |
| --- | --- |
| 构建 | `BSL_LOG_UART=3` + `scripts\build.py` → `boot.bin 27916 B`，日志与升级口同在 USART3 |
| 日志口 | COM5 上直接出 `===== stm32f429 bootloader v1.11 =====`，与 USART1 版本行为一致 |
| 400 ms 窗口触发 | 窗口内发 `Y` → `upgrade mode, target slot B`（目标槽由当前槽反推） |
| 恢复模式触发 | `R` → shell → `upgrade` → `upgrade: entering ymodem` → `[ota] waiting for package header ...` |
| 端到端刷 A 槽 | `[ota] done: v9 payload=24804 crc=0xE2861B66 sig=ok` → `upgrade ok, rebooting` → 从 A 起 runtime |
| 端到端刷 B 槽 | `[ota] done: v5 payload=24960 crc=0x6E301474 sig=ok` → `upgrade ok, rebooting` |

**上位机脚本的两个修正（`scripts/transfer.py ota`）**

1. `-ResetVia openocd`：FTDI 的 DTR 只到 FT232 自己的脚，复位不了 MCU（CH340 板子能靠 DTR），
   原来"先点脚本再按复位"在 USART3 上撞不进 400 ms 窗口。现在可以在**串口已打开**的前提下用
   OpenOCD 复位，触发字节必然被本进程收到。`$env:OPENOCD_BIN` / `$env:OPENOCD_SCRIPTS` 可覆盖路径，
   默认取 PATH 里的 `openocd`。
2. **不再无条件报 `ok`**：原先只看最后 10 s 的尾巴，设备早在 EOT 阶段就打印了 `verify failed`，
   脚本仍然绿着退出。现在把全程 `[dev]` 行收进 `$script:devlog`，只有出现 `[ota] done:` / `sig=ok`
   才报成功，出现 `failed|reject|mismatch` 直接 `exit 1`，什么都没有则报"未确认"。

**踩到的两个坑（现象与对策）**

- 串口一关，FTDI 的 DTR 电平跳变会经复位电容打一下 NRST：触发脚本关串口后板子就重启，
  之后再 `transfer.py ota … --no-trigger` 必然"没等到 C"。要么一次进程做完复位+触发+发码，要么用 `-ResetVia openocd`。
- 槽写错会连环套：B 链接的包写进 A → `verify failed ... reset out of range` → A 变 invalid →
  boot 切到 B → 此后"另一个槽"又变成 A，越刷越回不去。恢复靠直接把 `update.bin` 烧到
  `0x08020000`，再用 `slot a` / `slot b` 把 meta 摆正。

### 13.6 故障态 IWDG 超时基准修正（2026-12-21）

复核功能清单时用串口逐行时间戳量 `faulttest`，发现"6 s"实际只有 **3.70 s**。两个独立错误叠加：

| 错处 | 旧写法 | 实际含义 |
| --- | --- | --- |
| `IWDG_PR` | `4`，注释按"PR=32 → 1 kHz" | `PR` 是**分频编码**：0=/4、1=/8、2=/16、3=/32、4=/64 → 500 Hz，2 ms/tick |
| `IWDG_RLR` | `6000-1`，按 1 ms/tick | `RLR` 只有 12 位（≤4095），写入被截断成 **1903** → 1903 × 2 ms ≈ 3.8 s |

修法：保留 `/64`（500 Hz），按 2 ms/tick 重算 `RLR = 6000/2-1 = 2999`，并加两条 `_Static_assert`
（`BSL_WDT_FAULT_MS % WDT_TICK_MS == 0`、`BSL_WDT_FAULT_MS / WDT_TICK_MS <= 4096`），
以后再改超时值会被编译期拦住。`runtime/bsl/bsl_wdt.c` 同错同改。

复测（boot v22 / runtime v12，均 `reset cause: pin|iwdg` 并自动恢复）：

| 侧 | 起算 | 复位 | 结果 |
| --- | --- | --- | --- |
| boot（`faulttest`） | `+52 ms`（banner 出现） | `+5882 ms` | 5.83 s ✓ |
| runtime（`0x1000FFF4=1`） | 注入后首个 `FAULT` 心跳 | 约 5.84 s | 5.84 s ✓ |

同轮另修两处与大版本无关的问题：`project/Makefile` 的 `SRCS` 漏 `fml/fml_bootslot.c`
（走 make 会 `undefined reference to fml_bootslot_*`）、删除已无引用的 `fml/fml_loader.c/.h`。

### 13.7 boot 副本健康窗口（2026-12-21，v1.13）

清零点从 `main()` 第一屏挪到两个决策点（跳转 runtime 前、进恢复模式时）。验证方法：
用 OpenOCD 在 `fml_meta_commit`（副本 A：`0x0800763C`）下硬件断点，每次 `reset halt` +
`bp` + `resume`，让这一份副本停在"选槽已完成、元数据未落盘"的位置——正好是"进得来但跑不完"。

| 用例 | 操作 | 板上证据 |
| --- | --- | --- |
| 正常路径会清 | 复位一次 | boot 打印 `jumping to slot B` 后清；下一次复位跳板读到 `rec slot=A btry=0 seq=135` |
| 跑不完会累积 | 上述断点手法重复 3 次（每次都在 `meta_commit` 入口被拦下） | 第 4 次复位：`rec slot=A btry=3 seq=140` → `pick B reason=2 btry->1 seq->141` → `jump 0x08015571`，banner 由副本 B 打印 `v1.13`。v1.12 及更早同一手法下 btry 始终是 0，跳板永远换不到 B |
| 换过去后能稳住 | 再复位一次 | `rec slot=B btry=0 seq=142` → `pick B reason=1` → boot B 正常跳 runtime，`health check armed` → 心跳 1…2 |
| app 层不受牵连 | 同轮观察 | 断点选在 `meta_commit` 之前，三次拦截期间 app 元数据 btry 一直是 0，没有误触 A/B 回滚 |

恢复模式那条路径也清（`boot_recovery_enter()` 开头）：能进恢复模式说明副本跑完了整个校验流程，
不该再让跳板把它当坏副本换掉——否则"两槽都坏、靠 shell 救砖"的场景会在 6 次复位后被跳板切到
另一份、甚至两份都判死。这条与 §8.3.1 的 5 次 give up 是两层保护，互不替代。

### 13.8 免人工上板轮：17 项里的 10 项（2026-12-21）

功能清单的 17 项"未上板"按"是否必须有人在板前参与"拆开：6 项纯自动、3 项需临时改码或重烧、
8 项必须人工。前 10 项（含序号 59）本轮全部跑完并通过。逐项数据见
`docs/reqs/acceptance-ledger.md` §2.5，这里只记与实现相关、会影响文档口径的结论。

**一、板上其实有卡。** 此前把序号 28–33 一律记为"不可验：板上未插 SD 卡"。实测进恢复 shell 敲
`sd` 返回 `card : sdhc/sdxc blocks=15613952`（约 7624 MB，1-bit mode）：SDIO 1 位链路
（CMD0→8→55/41→2→3→9→7）与 CMD17 读 FAT32 引导区（`fat32 ok part=2048 spc=8 root_cl=2`）都是通的，
只是根目录没有 `RUNTIME.BIN` / `BOOT.BIN`，裸块 LBA 1024 报 `bad package header`。
28/29/33 因此由"未上板"改为"已上板"，剩下的 30/31/32 只差卡上镜像或有人按 KEY1。

**二、三处口径与实际不符，按实测改。**

| 位置 | 原表述 | 实测与改法 |
| --- | --- | --- |
| 序号 50 | 跳转前绿灯常亮 3 s | 采样到 314 ms，代码 `FML_GREEN_SHOW_MS=300`，改为 300 ms |
| 序号 44 | 关中断死循环 + 红灯 | `pc=0x08080522`（`panic_stop` 的 `b .`）成立，但 `GPIOH->ODR=0x1C00` 三灯全灭——"红灯"不成立 |
| 序号 55 | runtime 初始化完成后自行启动并持续喂狗 | boot 全程 `IWDG->RLR=0x0FFF`；runtime 只在故障态武装（`PR=4` / `RLR=2999`）且武装后不喂 |

**三、两个可复用的验证手法。**

- **两步提交（序号 42）不必上逻辑分析仪**：反汇编定位写 magic 的那条 `bsl_i2c_write`
  （B 槽 `0x080833B6`，A 槽 `0x080233B6`——**与当前运行槽强相关**，槽不对断点永不命中），
  在那里下断点、命中即 `reset`，等价于两步之间掉电；重启看记录是否被判无效即可。
- **boot 自身 OTA 掉电（序号 59）用中途 `reset` 就够**：`bootup` 向非活动副本传 4 块后复位，
  跳板把写了一半的那份判 `invalid (crc32)`、继续用正在跑的一份正常启动——"要 SWD 救砖"的场景确实消失。
  这里只做了单点（约 13% 处），`boot-recovery.md` §10 的八点掉电矩阵仍未做。

取证脚本均为一次性 PowerShell / Tcl（`GPIOH->ODR` 定时采样、断点注入、COM5 传输），跑完即弃，未入库。
