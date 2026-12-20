# 指示灯与蜂鸣提示行为需求

| 项 | 内容 |
| --- | --- |
| 文档编号 | REQ-LED-001 |
| 版本 | v1.9 |
| 日期 | 2026-12-21 |
| 适用对象 | `boot`（bootloader）、`runtime`（应用镜像） |
| 状态 | 已实现、已上板；v1.7 把故障灯语从"红常亮"改为"**boot 红闪 / runtime 黄闪**，蜂鸣与灯同频"，见下方变更说明 |
| 相关实现 | `boot/apl/boot_ind.c`、`boot/apl/boot_recovery.c`、`boot/bsl/bsl_led.c`、`boot/bsl/bsl_buzzer.c`、`runtime/apl/main/app_main.c`、`boot/bsl/bsl_board.h`、`runtime/bsl/bsl_board.h` |

> **v1.7 变更（2026-12-20，故障灯语二分 + 蜂鸣同频）**
> - **boot 阶段故障**：由"红灯常亮"改为**红灯 1 Hz 闪烁**（亮 500 ms / 灭 500 ms）。
> - **runtime 阶段故障**：由"红灯 1 Hz 闪烁"改为**黄灯 1 Hz 闪烁**。本板只有一颗 RGB 灯、没有独立黄灯珠，**黄 = R+G 同亮**。
> - **蜂鸣与灯同频**：boot 与 runtime 的故障态都从"独立 1 Hz 节拍"改为**与灯同一相位**——灯亮的前 100 ms 鸣响、其余静音；1 s 周期里只响 0.1 s（**占空比 10%**，音量压到最低可用档）。
> - 两阶段颜色分离后，"红闪 = boot 故障、黄闪 = runtime 故障"仅凭肉眼即可区分，不必再看串口。
> - R-HW-4（红灯只用于异常）扩充为"红/黄只用于异常"；R-HW-7 从"只用于 boot 异常"改为"只用于异常提示（boot 红闪 / runtime 黄闪）"。

> **v1.6 变更（随 REQ-OTA-001 A/B 双槽实施）**
> - R-LED-11 的“检测到 staging 升级包 → 蓝灯常亮 3 s”在 A/B 布局下**不再存在**（已无 staging 区）：
>   改为“**进入串口升级/恢复模式 → 蓝灯常亮**，直到接收结束或失败退出”。
> - R-LED-12 的“搬运全程常亮”改为“**YMODEM 接收与擦除期间蓝灯常亮不闪**”。
> - 状态表新增两行：**升级中**（蓝常亮）、**恢复模式**（红常亮 + 蜂鸣 1 声/秒，与 boot 异常同灯语，靠串口日志区分）。
> - AC-1/AC-2 中依赖 staging 的判据同步作废，替代判据见 `ota-upgrade.md` 第 9 节 AC-1/AC-2。
> - 其余条款（R-LED-05/15/16、runtime 绿 1 Hz / 红 1 Hz）不变。
## 1. 背景与目标

板上有一颗 RGB 三色灯（蓝/绿/红三个通道）和一个有源蜂鸣器，是现场不依赖串口的可见/可听状态通道。本需求规定 bootloader 与 runtime 在各运行阶段的亮灯与鸣叫行为，使维护人员仅凭肉眼与听觉即可判断：

1. bootloader 是否正常运行；
2. 是否即将开始加载 runtime（有升级包待安装）；
3. 加载是否成功完成、runtime 是否接管；
4. 加载失败/运行异常时能立即发现（boot 阶段含听觉提示）；
5. boot 阶段与 runtime 阶段各自出现异常时，能立刻与“正常运行”区分开。

串口日志（USART1，115200）是辅助手段，不作为本需求的验收依据。

> v1.2 变更：boot 常态由“蓝灯常亮”改为“**蓝灯 1 Hz 闪烁**”；加载前新增“**蓝灯常亮 3 s**”提示窗口；runtime 由“绿灯常亮 2 s 后 2 Hz 闪”改为“**绿灯 1 Hz 闪烁**”。详见第 10 节。
>
> v1.3 变更：引入**红灯**专用于异常——boot 阶段异常为**红灯常亮**（取代原“蓝灯 5 Hz 闪烁”），runtime 阶段异常为**红灯 1 Hz 闪烁**。详见第 10 节。
>
> v1.4 变更：boot 阶段异常**增加蜂鸣提示**——蜂鸣器**每秒响一次**（每周期鸣响 100 ms），鸣响载波 **PWM 占空比 20%** 以压低音量；文档范围从“仅指示灯”扩展为“指示灯 + 蜂鸣提示”，标题随之调整。详见第 10 节。**（其中的“载波 / 20% 占空比”在 v1.5 已取消，见下条）**

> v1.5 变更：按实际板卡（野火 F429 挑战者 V2）与参考工程 `project/dts/fire_board.dtsi` 改正硬件描述——指示灯是**一颗 RGB 三合一**（R=PH10 / G=PH11 / B=PH12，共阳、低电平点亮），不是三颗独立 LED；蜂鸣器是**有源器件**（PI11，经 Q2 三极管，高电平响），只能 GPIO 开关，因此**取消载波与"占空比 20%"**，并删除 `BSL_BUZZER_TONE_HZ` / `_DUTY_PCT`、AC-10 的示波器载波判据。详见第 10 节。

## 2. 术语

| 术语 | 含义 |
| --- | --- |
| boot | 位于 Flash `0x08000000`（64 KB）的 bootloader |
| runtime | 位于 app 区 `0x08020000 + 0x80` 的应用镜像 |
| 加载（升级） | boot 在串口升级/恢复模式下接收 YMODEM 镜像、擦除目标槽并写入 payload 的过程 |
| 跳转 | boot 放弃控制权、把 MSP 与 PC 交给 runtime 的过程 |
| 常亮 / 灭 | 稳定输出，不做周期性变化 |
| N Hz 闪烁 | 每 1/N 秒翻转一次状态，即亮暗周期为 1/N 秒 |
| 异常（boot 视角） | 升级包无效、擦写失败、app 回读校验失败、app 镜像无效等导致无法跳转的故障；表现为**红灯 1 Hz 闪 + 蜂鸣同频** |
| 异常（runtime 视角） | runtime 业务自判的故障（具体判据见 Q5），表现为**黄灯 1 Hz 闪 + 蜂鸣同频**，而非绿灯闪 |
| 黄灯 | 本板没有黄色灯珠，**黄 = R+G 同时点亮**（两个 GPIO 分两次写，间隔微秒级，肉眼视为一色） |
| 蜂鸣（与灯同频） | 每 1000 ms 一个周期，**只在灯亮的前 100 ms 鸣响**，其余 900 ms 静音；占空比 10% |
| 有源蜂鸣器 | 自带振荡电路的蜂鸣器，给直流电平即发声；音量由器件与限流电阻决定，软件无法用占空比调节 |

## 3. 硬件前提

| 编号 | 要求 |
| --- | --- |
| R-HW-1 | 系统具备一颗 RGB 三色灯：蓝/绿/红三个通道各自独立可控，共阳极接 3V3、**低电平点亮** |
| R-HW-2 | 引脚编号与有效电平必须集中在一处配置（`bsl_board.h` 的 `BSL_LED_{RED,GREEN,BLUE}_{PORT,PIN}` 与 `BSL_LED_ACTIVE_HIGH`），改动不得涉及业务代码 |
| R-HW-3 | 上电复位后、软件初始化前，三路均不得出现长亮（RGB 引脚复位为输入态，不会点亮） |
| R-HW-4 | **红、黄只用于异常**：任何正常流程（boot 运行、加载提示、加载中、跳转前、runtime 运行）都不得点亮红灯或黄灯（= R+G）。红灯在 boot 故障时承担指示，黄灯在 runtime 故障时承担指示 |
| R-HW-5 | 蜂鸣器为**有源器件**，由 GPIO 经三极管开关驱动（PI11，高电平响）；引脚与极性集中于 `BSL_BUZZER_*` 宏。**不要求** PWM 载波与占空比调节 |
| R-HW-6 | 上电复位后、软件初始化前蜂鸣器不得长鸣；boot 初始化时先写“不响”电平、再切成输出 |
| R-HW-7 | 蜂鸣器**只用于异常提示**：boot 故障（红灯闪）与 runtime 故障（黄灯闪）时与灯同频鸣响；boot 正常流程、runtime 正常运行与故障清除后全程静音 |

> 当前配置（v1.5 按实际板卡确认，与参考工程 `project/dts/fire_board.dtsi` 一致）：红 = **PH10**、绿 = **PH11**、蓝 = **PH12**，共阳低电平点亮；蜂鸣器 = **PI11**，经 R25 10K 驱动 Q2(SS8050)，高电平响。参考工程把 PH10/11/12 复用成 TIM5_CH1/2/3（AF2，20 kHz）做调光，本需求只要亮/灭，用推挽 GPIO 直驱即可。

## 4. 功能需求

### 4.1 bootloader 阶段

| 编号 | 需求 | 优先级 |
| --- | --- | --- |
| R-LED-01 | bootloader 正常运行时，**蓝灯以 1 Hz 闪烁**（绿灯灭） | 必须 |
| R-LED-11 | 进入串口升级/恢复模式后，**蓝灯转为常亮并保持**，直到接收结束或失败退出；常亮期间不闪烁 | 必须 |
| R-LED-12 | 进入接收后即开始擦除 app 区并写入 payload，**擦写写入全程蓝灯保持常亮、不闪烁**，绿灯保持灭（v1.12 起无搬运步骤） | 必须 |
| R-LED-03 | 加载**成功完成**时，**绿灯常亮**，蓝灯灭 | 必须 |
| R-LED-04 | 绿灯常亮后延时（当前 300 ms）即跳转 runtime，跳转前不得熄灭绿灯 | 必须 |
| R-LED-05 | boot 运行期出现**异常**（两槽镜像均无效、擦除/写入失败、接收后整体校验失败）时，**红灯以 1 Hz 闪烁**（亮 500 ms / 灭 500 ms）、蓝灯灭、绿灯灭，并驻留（不跳转） | 必须 |
| R-LED-15 | boot 运行期出现上述异常时，**蜂鸣器与红灯同频同相**：每 1000 ms 周期内，只在灯亮的前 100 ms 鸣响，其余静音（占空比 10%，声音"能听见但不吵"）；蜂鸣与红灯闪烁同时开始、同步驻留，异常持续则一直鸣叫 | 必须 |
| R-LED-16 | 除 R-LED-15（boot 红闪）与 R-LED-17（runtime 黄闪）的异常提示外，boot 任何阶段（含启动、加载提示、擦写、跳转前）与 runtime 正常运行蜂鸣器必须静音（输出不响电平） | 必须 |
| R-LED-06 | 闪烁/鸣叫节奏由软件时基产生，不依赖外部中断或串口输入；串口无输出时灯与蜂鸣行为不变 | 必须 |
| R-LED-02 | ~~加载时蓝灯 1 Hz 闪烁~~（v1.1 取消，v1.2 明确由 R-LED-12 取代） | 作废 |

补充约定：

- R-LED-01 的 1 Hz 闪烁需要一个最小展示窗口（`FML_BOOT_BLINK_MS`，当前 1000 ms，即至少一个完整亮灭周期）；窗口结束后 boot 才继续判断升级包与跳转。把该常量设为 0 可恢复“最快跳转”，但此时 1 Hz 闪烁肉眼不可见。
- 无升级包时，boot 走完展示窗口后直接校验并跳转已有 app，蓝灯在跳转前保持闪烁状态；跳转前同样执行 R-LED-03/04 的绿灯 300 ms 提示。
- 异常灯语（R-LED-05）自 v1.3 起统一由红灯承担，v1.7 起改为**红闪**：**红灯 1 Hz 闪烁 + 蓝、绿灯全灭 + 与灯同频的蜂鸣**。原“红灯常亮”的实现已被取代（`boot_ind_fault()` / `boot_ind_fault_poll()`）。
- 失败"瞬间"（升级失败、镜像校验不过）到进入恢复模式的这一段，灯用 `boot_ind_red()` 保持常亮，避免"闪一下就看不出是失败还是刚上电"；进入恢复模式驻留后立即改为 1 Hz 红闪。
- 异常驻留期间的自动重试是**有界**的（v1.8）：进入恢复模式后 1.5 s 宽限内没人按键，就武装 6 s IWDG，靠复位再来一次；连续进恢复模式超过 5 次（`FML_RECOV_MAX`）就停止自动复位——蜂鸣静音、**红灯继续 1 Hz 闪**，停在 shell 等人处理，避免无人时整夜"闪灯 + 滴滴 + 复位"空转。恢复模式命令行里**有人按任意键即静音**（灯转常亮驻留），现场不会一直响。

### 4.2 runtime 阶段

| 编号 | 需求 | 优先级 |
| --- | --- | --- |
| R-LED-08 | runtime 接管后**立即以 1 Hz 闪烁绿灯**，表示应用主循环正在运行 | 必须 |
| R-LED-09 | runtime 运行期间蓝灯保持灭 | 必须 |
| R-LED-14 | runtime 运行期出现**异常**（应用自检失败、关键任务/外设故障等由 runtime 业务定义的故障）时，**黄灯（R+G 同亮）以 1 Hz 闪烁**，绿灯灭、蓝灯灭；**蜂鸣器与黄灯同频同相**（每周期前 100 ms，占空比 10%）；故障恢复且业务自判正常后可切回绿灯 1 Hz 闪烁并静音 | 必须 |
| R-LED-17 | runtime 故障的黄闪必须与 boot 故障的红闪**在颜色上区分开**：现场只凭肉眼就能判断"是 boot 起不来"还是"runtime 挂了"，不依赖串口 | 必须 |
| R-LED-07 | ~~接管后绿灯常亮 2 s 再转为闪烁~~（v1.2 取消，“跳转成功”改由 boot 侧 300 ms 绿灯 + runtime 立即 1 Hz 闪衔接体现） | 作废 |
| R-LED-10 | 跳转完成后若 runtime 未能启动（绿灯不再变化、无心跳日志），应能由现场判为“跳转失败”，即 boot 不得在跳转后继续驱动指示灯 | 必须 |

补充约定：

- runtime 的“异常”判据不在本需求内定义（属 runtime 业务），本需求只规定**表现**：黄灯 1 Hz 闪 + 同频蜂鸣、绿灯灭。runtime 需暴露统一的故障置位/清除接口（如 `app_led_fault_set()` / `app_led_fault_clear()`），由业务调用。
- 黄灯 1 Hz 闪表示“还活着但故障”；若 runtime 彻底死掉（黄灯也不动、无心跳日志），现场应判为“挂死”，与 R-LED-10 的跳转失败区分开。
- 红灯在 runtime 阶段**不再使用**：runtime 故障改用黄灯后，红闪专属于 boot 阶段，这正是 R-LED-17 的可分辨性来源。

### 4.3 状态总览

| 状态 | 蓝灯 | 绿灯 | 红灯 | 蜂鸣器 |
| --- | --- | --- | --- | --- |
| 上电、boot 初始化中 | 灭（初始化完成后转 1 Hz 闪烁） | 灭 | 灭 | 静音 |
| boot 正常运行（运行态，含无升级包直接跳转前） | 1 Hz 闪烁 | 灭 | 灭 | 静音 |
| 检测到升级包、加载前提示（3 s） | 常亮 | 灭 | 灭 | 静音 |
| 正在擦除 app 区 / 搬运 payload | 常亮（全程不闪） | 灭 | 灭 | 静音 |
| 加载完成、即将跳转 | 灭 | 常亮（300 ms） | 灭 | 静音 |
| boot 阶段异常 | 灭 | 灭 | **1 Hz 闪烁（驻留）** | **与红闪同频（每周期前 100 ms）** |
| runtime 正常运行 | 灭 | 1 Hz 闪烁 | 灭 | 静音 |
| runtime 阶段异常 | 灭 | **与红灯同亮灭（合成黄）** | **与绿灯同亮灭（合成黄）** | **与黄闪同频（每周期前 100 ms）** |

```mermaid
%%{init: {'theme':'dark', 'themeVariables': {'background':'#0d1117','primaryColor':'#1f2937','primaryTextColor':'#e6edf3','lineColor':'#8b949e'}}}%%
stateDiagram-v2
    [*] --> BootBlink: 上电复位（蓝 1 Hz 闪）
    BootBlink --> PreloadHold: 收到 Y 进入升级/恢复模式（蓝常亮）
    BootBlink --> Handoff: 无升级包且 app 有效
    PreloadHold --> Loading: 接收开始（蓝保持常亮）
    Loading --> Handoff: 搬运完成且回读校验通过
    Loading --> BootFault: 擦写失败 / 校验失败
    BootBlink --> BootFault: app 镜像无效
    BootFault --> BootFault: 红灯 1 Hz 闪 + 蜂鸣同频（驻留）
    Handoff --> Runtime: 跳转（绿灯常亮 300 ms）
    Runtime --> Runtime: 绿灯 1 Hz 闪烁 + 串口心跳
    Runtime --> RuntimeFault: 业务报异常
    RuntimeFault --> Runtime: 故障清除（静音）
    RuntimeFault --> RuntimeFault: 黄灯(R+G) 1 Hz 闪 + 蜂鸣同频
```

> 状态示意图（v1.4 版 `led-states-v1.4.svg`）已随文档重组删除，待按 v1.5 的引脚与“无载波”描述重绘；状态以上表与上面的状态机为准。

## 5. 参数要求

| 参数 | 符号（实现中） | 取值 | 允许偏差 |
| --- | --- | --- | --- |
| boot 运行态闪烁频率 | `FML_BLINK_HALF_MS` | 1 Hz（半周期 500 ms） | ±10% |
| boot 运行态最小展示窗口 | `FML_BOOT_BLINK_MS` | 1000 ms | ≥500 ms（至少一个完整亮灭周期） |
| 升级/恢复模式蓝常亮 | — （无定时，靠 `Y` 触发与传输结束） | — | — |
| 加载完成绿灯保持 | `FML_GREEN_SHOW_MS` | 300 ms | ≥200 ms 且 ≤1 s |
| boot 异常红灯闪烁频率 | `IND_FAULT_PERIOD_MS` / `IND_FAULT_ON_MS`（`boot/apl/boot_ind.c`） | 1 Hz（周期 1000 ms、亮 500 ms） | ±10% |
| boot 异常蜂鸣周期 | `IND_FAULT_PERIOD_MS`（与灯共用同一相位） | 1000 ms | ±10% |
| boot 异常鸣响时长 | `BSL_BUZZER_ON_MS` | 100 ms（占空比 10%） | 50–200 ms（越短越“小声”） |
| runtime 绿灯闪烁频率 | `APP_BLINK_HALF_MS` | 1 Hz（半周期 500 ms） | ±10% |
| runtime 异常黄灯闪烁频率 | `APP_FAULT_PERIOD_MS` / `APP_FAULT_ON_MS`（`runtime/apl/main/app_main.c`） | 1 Hz（周期 1000 ms、亮 500 ms） | ±10% |
| runtime 异常鸣响时长 | `BSL_BEEP_ON_MS`（与黄灯同一相位） | 100 ms（占空比 10%），最长 30 s 兜底 | 50–200 ms |

> `FML_ERROR_HALF_MS`（原 boot 出错 5 Hz）在 v1.3 中删除：boot 异常改由红灯常亮表达，不再需要闪烁参数。

所有时长由 1 ms SysTick 时基计算，不得使用空循环计数（擦写耗时会随芯片状态变化）。

## 6. 验收标准

| 编号 | 验证方法 | 通过判据 |
| --- | --- | --- |
| AC-1 | 烧写 boot + A 槽镜像，上电 | 蓝灯 1 Hz 闪烁一个完整亮灭周期以上，随后绿灯亮 300 ms 并跳转；串口有 boot banner 与 `slot A:` 版本行 |
| AC-2 | 上电 400 ms 窗口内发 `Y` | 蓝灯在 1 Hz 闪一段后**转为常亮且不再闪**，串口出现 `[boot] upgrade mode, target slot B`；接收完成后绿灯 300 ms 并复位跳新槽 |
| AC-3 | 接 AC-2，等待加载结束 | 蓝灯灭、绿灯亮起并保持 ≥200 ms，随后跳转；runtime 接管后绿灯转为 1 Hz 闪烁 |
| AC-4 | 用被截断的升级包（CRC 错误）上电 | **红灯 1 Hz 闪烁**并驻留，蓝灯、绿灯全灭，不跳转；**蜂鸣器与红闪同频**（每周期前约 100 ms 响）；串口打印对应错误 |
| AC-5 | 拔掉串口（无日志输出）重复 AC-2 | 灯行为与有串口时完全一致 |
| AC-6 | 连续上电 20 次 | 每次灯序列一致，无“卡在某灯常亮”的异常态（正常流程中红灯一次都不亮、蜂鸣器一声不响） |
| AC-7 | runtime 正常运行 10 s | 绿灯稳定 1 Hz 闪烁（10 s 内亮灭各约 10 次），蓝灯、红灯始终灭，蜂鸣器静音 |
| AC-8 | 人为触发 runtime 故障条件（`app_led_fault_set()` 置位 / 调试注入 `0x1000FFF4`） | 绿灯灭、**黄灯（R+G）1 Hz 闪烁**，串口有 `yellow led 1 Hz` 故障日志；**蜂鸣器与黄闪同频**（每周期前约 100 ms）；故障清除后恢复绿灯 1 Hz 闪并静音 |
| AC-9 | 仅擦除 app 区（镜像无效）上电 | boot 不跳转，**红灯 1 Hz 闪 + 蜂鸣同频**，蓝、绿灯灭 |
| AC-10 | 示波器/逻辑分析仪同时测 PH10（红）、PH11（绿）、PI11（蜂鸣）（boot 异常态） | 红 500 ms 高-亮 / 500 ms 灭，周期 1000 ms±10%；PI11 在每个周期开头 100 ms 高电平（50–200 ms 内），与红灯点亮**同相**；绿灯全程灭 |
| AC-12 | 同 AC-10，但测 runtime 异常态 | PH10 与 PH11 **同相翻转**（同亮同灭 = 视觉黄），周期 1000 ms±10%；PI11 在每个周期开头 100 ms 高电平且与黄亮同相；蓝灯全程灭 |
| AC-11 | 上电全程观察/录音（正常流程，无异常） | 从复位到 runtime 运行期间蜂鸣器**完全静音**，无上电“咔哒”长鸣 |

验收时需同时记录：观感（肉眼判断 1 Hz 闪与跳转前 300 ms 绿灯、人耳判断蜂鸣是否刺耳）、串口日志时间戳（交叉核对展示窗口与加载耗时）。硬件测量条件不具备时，至少完成 AC-1、AC-4、AC-6、AC-9、AC-11。

## 7. 非目标

- 不规定用 LED 表示具体错误码（如闪烁 N 次的编码），异常原因仍靠串口日志区分；
- 不规定 RGB 混色、呼吸灯、亮度调节等效果；
- 不规定运行期业务状态（如通信连接、告警等级）的细分灯光编码，本需求只区分“正常 / 异常”两种；
- 不规定 runtime 的具体故障判据，该判据由 runtime 业务需求给出；
- 不规定蜂鸣器播放音乐、不同错误用不同音调/音数编码，本需求只规定“异常时与灯同频、每周期 100 ms、音量受控”。

## 8. 待确认项

| 编号 | 问题 | 影响 | 当前假设 |
| --- | --- | --- | --- |
| Q1 | 蓝、绿、红 LED 的实际 GPIO 与有效电平 | 引脚错则全部灯语失效 | **已闭环**：RGB 三合一，R=PH10 / G=PH11 / B=PH12，共阳低电平点亮（参考工程 `fire_board.dtsi`） |
| Q2 | 红灯方案确认：v1.3 用“红灯常亮 / 1 Hz 闪”取代原“蓝灯 5 Hz 闪”，是否接受（若板上无红灯则须回退为闪烁编码） | 决定 R-LED-05/R-LED-14 是否可实现 | 接受，按三灯实现 |
| Q3 | `FML_BOOT_BLINK_MS`（1 Hz 展示窗口）取 1000 ms 是否合适，是否接受启动多 1 s | 影响启动时间与灯语可见性 | 取 1000 ms |
| Q4 | 是否需要在 boot 启动早期做一次“三灯同亮 100 ms”的自检灯语，证明 LED 通路正常 | 影响 R-HW-3 的验证方式，也能避免“异常是因为红灯坏了而看不出来” | 暂不做 |
| Q5 | runtime “异常”的判定条件（自检哪几项、是否可自动恢复） | 决定 R-LED-14 的触发点 | 先留接口占位，由 runtime 业务补充 |
| Q6 | 蜂鸣器类型与硬件连接（有源/无源、GPIO 还是 TIM PWM 通道、哪个引脚） | 决定 R-LED-15 能否实现及音量是否可控 | **已闭环**：有源蜂鸣器，PI11 经 Q2(SS8050) 驱动，高电平响；参考工程 `bsl_beep.c` + `fml_beep.c` 也只做 GPIO 开关，因此不做载波 |
| Q7 | boot 异常时红灯是否与蜂鸣并存 | 决定状态表现 | 并存，且 v1.7 起两者**同频同相**（视觉 + 听觉双通道，单元可只留蜂鸣） |
| Q8 | 有源蜂鸣器音量能否接受 | 影响现场听感 | 软件只控时长（每周期 100 ms = 占空比 10%）；仍嫌吵就改硬件（R25 基极电阻加大或串限流），软件无调节手段 |

## 9. 追溯

| 需求 | 实现位置 |
| --- | --- |
| R-HW-2 / R-HW-4 | `boot/bsl/bsl_board.h`、`runtime/bsl/bsl_board.h`（`BSL_LED_{RED,GREEN,BLUE}_*` + `BSL_LED_ACTIVE_HIGH 0`）、`boot/bsl/bsl_led.c`、`runtime/bsl/bsl_led.c` |
| R-HW-5/6/7 | `boot/bsl/bsl_board.h`（`BSL_BUZZER_*` 引脚/极性/节拍参数）、`boot/bsl/bsl_buzzer.c` |
| R-LED-01 | `boot/apl/boot_main.c`（`blink_window` / `blink_poll`）、`boot/bsl/bsl_time.c` |
| R-LED-11/12 | `boot/apl/boot_main.c`（`upgrade_hold()` 蓝常亮 + `recovery_hold()` 红常亮/蜂鸣）、`boot/fml/fml_ota.c` |
| R-LED-03/04 | `boot/apl/boot_main.c`、`boot/bsl/bsl_led.c`、`boot/fml/fml_jump.c` |
| R-LED-05 | `boot/apl/boot_ind.c`（`boot_ind_fault()` + `boot_ind_fault_poll()`：红 1 Hz、蜂鸣同相；`boot_ind_red()` 只做失败瞬间常亮）、`boot/apl/boot_recovery.c`（驻留环调用 poll，有人按键即 `boot_ind_fault_stop()`） |
| R-LED-15/16 | `boot/apl/boot_ind.c`（相位驱动红闪与 `bsl_buzzer_set()`）、`boot/bsl/bsl_buzzer.c`（`BSL_BUZZER_PERIOD_MS` / `BSL_BUZZER_ON_MS`） |
| R-LED-08/09 | `runtime/apl/main/app_main.c`（`APP_BLINK_HALF_MS`） |
| R-LED-10 | `boot/fml/fml_jump.c` |
| R-LED-14/17 | `runtime/apl/main/app_main.c`（`app_yellow_set()`：R+G 同相；故障态由 `APP_FAULT_PERIOD_MS` 相位统一驱动灯与蜂鸣）、`runtime/apl/main/app_fault.c`、`runtime/bsl/bsl_led.c`（`bsl_led_set()`）、`runtime/bsl/bsl_beep.c` |
| 闪烁/鸣叫时基 | `boot/bsl/bsl_time.c`、`runtime/hal/hal_time.c` |

## 10. 变更记录

| 版本 | 日期 | 变更内容 |
| --- | --- | --- |
| v1.0 | 2026-12-16 | 首版：boot 蓝常亮 / 加载蓝 1 Hz 闪 / 完成绿常亮，含 runtime 衔接灯语与验收标准 |
| v1.1 | 2026-12-16 | 取消加载期间蓝灯 1 Hz 闪烁（R-LED-02 作废），新增 R-LED-11 要求加载全程蓝灯常亮 |
| v1.2 | 2026-12-16 | boot 常态改为蓝灯 1 Hz 闪烁（R-LED-01，新增 `FML_BOOT_BLINK_MS` 展示窗口）；新增加载前蓝灯常亮 3 s（R-LED-11）与擦写全程常亮（R-LED-12）；runtime 改为绿灯 1 Hz 闪烁（R-LED-08），R-LED-07 的 2 s 常亮作废 |
| v1.3 | 2026-12-16 | 引入红灯专用于异常：boot 异常改红灯常亮（重写 R-LED-05，删除 `FML_ERROR_HALF_MS`，原蓝 5 Hz 闪被取代），runtime 新增 R-LED-14 红灯 1 Hz 闪；硬件前提扩为三灯（R-HW-1/R-HW-2 加红灯、新增 R-HW-4“红灯只用于异常”）；状态表加红灯列、状态图加两条故障路径；新增 AC-8/AC-9、Q5。**本版仅入需求，代码未改** |
| v1.4 | 2026-12-16 | boot 异常新增**蜂鸣提示**：R-LED-15 每秒 1 声（周期 1000 ms、鸣响 100 ms），载波 PWM **占空比 20%** 控制音量；新增 R-LED-16 明确其余阶段静音；硬件前提加 R-HW-5/6/7（PWM 驱动、上电不长鸣、仅 boot 异常鸣叫）；状态表加“蜂鸣器”列、状态图与示意图更新；参数加 `FML_BEEP_PERIOD_MS`/`FML_BEEP_ON_MS`/`FML_BEEP_TONE_HZ`/`FML_BEEP_DUTY_PCT`；新增 AC-10/AC-11、Q6–Q8；runtime 异常仍为红灯 1 Hz 闪且**不鸣叫**。**本版仅入需求，代码未改** |
| v1.5 | 2026-12-19 | 按实际板卡与参考工程 DTB 改正硬件：指示灯为 **RGB 三合一**（R=PH10/G=PH11/B=PH12，共阳低电平），蜂鸣器为**有源器件**（PI11 经 Q2，高电平响）；取消载波与“占空比 20%”，删除 `BSL_BUZZER_TONE_HZ`/`_DUTY_PCT` 与 AC-10 的载波判据；Q1/Q6 闭环、Q8 改为硬件结论；代码同步（boot 三灯改 GPIOH 低有效、蜂鸣器改 GPIO 开关） |
| v1.6 | 2026-12-20 | 蜂鸣"终止条件"定稿：故障态 1 Hz「滴滴滴」**响到 IWDG 复位（6 s）**，boot 与 runtime 同一逻辑；boot 故障态 1.5 s 内有人按串口则静音、不武装看门狗（把恢复 shell 留给人）；新增 `faulttest` 自检命令；30 s 静音上限降级为 IWDG 失效兜底。R-LED-15 补"响到复位"判据，代码与清单同步（已上板） |
| v1.7 | 2026-12-20 | 故障灯语二分：**boot 故障红 1 Hz 闪**（原红常亮）、**runtime 故障黄 1 Hz 闪**（原红闪；黄 = R+G 同亮，本板无黄灯珠）；两者蜂鸣都改为**与灯同频同相**（每周期前 100 ms，占空比 10%），取代原来的独立 1 Hz 节拍；新增 R-LED-17（红/黄可分辨）、AC-12（runime 相位测量）；R-HW-4/7、术语、状态表、状态机、参数表、追溯表同步。代码已改并上板实测（见 §11） |
| v1.8 | 2026-12-20 | 补"超限静音驻留"：连续进恢复模式超过 `FML_RECOV_MAX`(5) 次后停止自动复位，蜂鸣静音、红灯继续 1 Hz 闪、停在 shell；§4.1 说明里原来那句"异常驻留期间不做自动恢复/重试"改为"自动重试有界"的口径。GPIO 采样确认超限后 `I` 恒 `0000`、红灯仍 500/500 ms 交替 |
| v1.9 | 2026-12-21 | 免人工上板轮按实测校准三处口径：①R-LED-12 去掉已不存在的"3 s 提示"前置（A/B 布局下进入接收即擦写、无搬运）；②验收记录要求由"3 s 常亮"改为"跳转前 300 ms 绿灯"（GPIO 采样实测 314 ms，`FML_GREEN_SHOW_MS=300`）；③§11.1 的 runtime 故障复位"3 s"标注为 v1.7 时期实测值，修正 PR/RLR 基准后为 5.8 s（见 `bootloader.md` §13.6） |

## 11. 实现记录（v1.5）

| 需求 | 实现要点 | 位置 |
| --- | --- | --- |
| R-HW-1/2 | 三个通道各自一个宏，极性由 `BSL_LED_ACTIVE_HIGH 0` 统一折算；boot 用寄存器直写，runtime 用 HAL | `boot/bsl/bsl_board.h`、`runtime/bsl/bsl_board.h` |
| R-HW-4 | `BSL_LED_RED` 只在故障路径（`boot_ind_red()` / `boot_ind_fault()`）被点亮；正常流程只有蓝/绿；runtime 侧 R 只与 G 同亮成黄 | `boot/apl/boot_ind.c`、`runtime/apl/main/app_main.c` |
| R-HW-5/6 | `bsl_buzzer_init()` 先写“不响”电平再配成输出，`bsl_board_init()` 紧随 LED 之后调用 | `boot/bsl/bsl_buzzer.c`、`boot/bsl/bsl_board.c` |
| R-LED-05 | `recovery_hold()`：三灯全灭 → 红灯常亮 → 驻留 + 蜂鸣每秒 1 声；`FML_ERROR_HALF_MS` 与蓝灯 5 Hz 报错已删除 | `boot/apl/boot_main.c` |
| R-LED-15 | `bsl_buzzer_alert_poll()`：用 `bsl_time_ms()` 对齐 1000 ms 周期，每周期前 100 ms 拉高 PI11；非阻塞 | `boot/bsl/bsl_buzzer.c` |
| R-LED-16 | 正常流程只调 `bsl_buzzer_init()`（静音），非异常路径没有任何地方打开蜂鸣 | `boot/bsl/bsl_board.c`、`boot/apl/boot_main.c` |
| R-LED-14 | runtime 的 led 任务按 `app_led_fault_active()` 在绿 1 Hz / 黄(R+G) 1 Hz + 同频蜂鸣之间切换 | `runtime/apl/main/app_main.c`、`runtime/apl/main/app_fault.c` |

### 11.1 v1.7 实现记录（故障灯语二分 + 蜂鸣同频）

| 需求 | 实现要点 | 位置 |
| --- | --- | --- |
| R-LED-05 | `boot_ind_fault()` 记锚点、点红；`boot_ind_fault_poll()` 每轮按 `(now-anchor) % 1000 < 500` 摆红灯；驻留环（`boot_recovery_enter`）在 `fault!=0` 时每轮调用一次 | `boot/apl/boot_ind.c`、`boot/apl/boot_recovery.c` |
| R-LED-15 | 同一个相位再判 `ph < BSL_BUZZER_ON_MS`(100) 决定 PI11 —— 灯和声同源，不会各走各的；`bsl_buzzer_alert_poll()` 不再用于故障驻留 | `boot/apl/boot_ind.c`、`boot/bsl/bsl_buzzer.c` |
| R-LED-16 | 现场按键即 `boot_ind_fault_stop()`（静音 + 红灯常亮驻留），`faulttest` 的 hard 模式不可取消 | `boot/apl/boot_recovery.c` |
| R-LED-14/17 | `app_yellow_set(on)` 同时写 R 与 G；故障态每 20 ms 按同一相位刷灯与蜂鸣，`rel < BSL_BEEP_MAX_MS` 保留 30 s 静音兜底 | `runtime/apl/main/app_main.c`、`runtime/bsl/bsl_led.c`、`runtime/bsl/bsl_beep.c` |

**上板实测（2026-12-20，OpenOCD 在 CPU 运行态直读 `GPIOH->ODR` / `GPIOI->ODR`，100 ms 一点）**

- boot：恢复模式发 `faulttest` → `H=1800`（红亮）与 `H=1C00`（全灭）交替、每段约 500 ms；`I=0800` 只在红亮段的第一个采样点出现（`S08`、`S17`），即每周期只响开头 100 ms；约 6 s 后 IWDG 复位、日志 `[boot] fault test: red 1 Hz + beep, until watchdog reset (6 s)`。
- runtime：调试注入 `0x1000FFF4=1` → `H=1000`（bit10=0 红亮 + bit11=0 绿亮 = 黄）与 `H=1C00`（全灭）交替；`I=0800` 出现在黄亮段开头（`S26`）；日志 `runtime fault: code=0x00000001, yellow led 1 Hz + beep, until wdt reset`，3 s 后 IWDG 复位（v1.7 时期实测；2026-12-21 修正 PR/RLR 基准后为 5.8 s，见 §13.6）、跳板 `rec slot=A` 重启后心跳恢复 `ok`。
- 结论：灯语频率、颜色、蜂鸣相位与占空比均符合本需求；**声音大小仍需人耳确认**（软件只能给到 10% 时长占比）。

**v1.5 修正的两个事实错误**

1. **指示灯不是三颗独立 LED**：本板是一颗 RGB 三合一，三个通道在 PH10/PH11/PH12，共阳接 3V3、**低电平点亮**。v1.4 代码里的 `PB0/PB1/PB2 + 高电平点亮` 是占位值，照它上板会一个灯都不亮（或常亮）。
2. **蜂鸣器是有源器件**：参考工程 `bsl_beep.c`（GPIO 开关）与 `fml_beep.c`（只做开关与短鸣）都没有载波，`fire_board.dtsi` 里也是 `gpios = <&gpioi 11 0>` 的普通 GPIO。v1.4 用 DWT 软件 PWM 造 2.7 kHz/20% 载波属于按错误假设实现，已删除；现在只剩"每 1000 ms 拉高 100 ms"。

**验证状态**：PC 侧通过——boot 与 runtime 均 0 error 0 warning，反汇编/只读数据核对：boot 的 `k_led_map` = `{0x40021C00, 12/11/10}`（蓝/绿/红 → PH12/PH11/PH10）、runtime 的 `s_leds` 同样是 `0x40021C00 + PIN_12/11/10`；boot 蜂鸣引脚初值写 `GPIOI->BSRR` 的复位位（低 = 不响）。**上板验收见 §11.1**（boot 红闪 / runtime 黄闪 / 蜂鸣同频已用 GPIO 采样实测；AC-1～AC-3、AC-5～AC-7、AC-11 等纯观感项仍需人眼复查）。
