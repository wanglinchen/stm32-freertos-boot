# boot 掉电自恢复设计：跳板 + boot 双副本

> 状态：**代码与脚本已落地（v1.12），静态全绿，尚未上板；一次性迁移等用户在场**。
> v1.11 的"64 KB 运行区 + 64 KB 暂存区"结构已从代码里删除，
> 升级途中掉电只能 SWD 恢复的那个窗口也随之消失（见 `bootloader.md` §7）。
>
> 已完成：
> - `boot/apl/main.c`：跳板（链在 `0x08000000`，16 KB），六个决策场景真机跑通（§4.4），
>   正式形态 2743 B / 4 KB 预算。
> - boot 侧代码：`fml_image.h` 新分区宏、`fml_bootslot.c` 记录、`fml_bootota.c` 重写
>   （删 `copy_ram` / `boot_guard` / pending）、`fml_sdupdate.c`、`bsl_flash.c`、`boot_cli.c`、
>   `boot_main.c`。
> - boot 变**两份镜像**：同一源码按 `0x08004080` / `0x08010080` 各链一遍
>   （共用同一份 `stm32f429.ld`，按两个基址各传一组 `--defsym`），产 `boot-a.bin` 与 `boot-b.bin`（当前各 29812 B）。
>   这是本方案里唯一在原型阶段没暴露出来的必要改动：副本在原位执行，
>   向量表与字面池全是绝对地址，一份 bin 装不进两个副本。
> - 脚本：`build.ps1 -Slot a|b`、`pack.ps1 -Target boot -Slot a|b`、
>   `flash.ps1 -Mode migrate|jumper|boota|bootb`（`-Mode boot` 已拒绝）、
>   `protect.ps1 -Action jumper`、`check_parity.py` 加 ld ORIGIN/LENGTH 断言。
> - 包在卡上仍只叫一个 `BOOT.BIN`：`sdupdate boot` 先读包头，
>   按包内 Reset 落在哪个副本决定写哪一份；**落在当前正在运行的那份会被拒绝**
>   （`FML_SD_ERR_ACTIVE`），提示换另一份包。这解决"用户不知道该拷 A 还是 B"的问题。
>
> 已完成：真机迁移（§8）、上板验证 T1/T1b/T3/T5/T6/T7 + boot 自更新 + WRP jumper 档 + 恢复模式
> CLI + 错副本包拒绝（§10.1）、`bootloader-features.xlsx` 回写。
> 未完成：T2 连崩三次回退、T4 双副本同时坏 + DFU、八点掉电注入、SD 真卡、
> USB CDC、PVD 欠压、灯语人眼确认。

## 1. 为什么现在做不到

三条硬事实，前两条实测、第三条是器件结构：

1. `0x1FFF7A22`（FLASH_SIZE）读回 `0x0400` = 1024 KB；`0x08100000` 读回 `0xFFFFFFFF`
   —— 这颗 F429IGT6 是 **1 MB 单 bank**，没有第二 bank 可做 RWW。
2. 复位后 PC 从 `0x08000000` 取 MSP/Reset。当前擦的正是 `0x08000000..0x0800FFFF`，
   擦除一开始，这段代码就在消失，**"从介质里恢复自己"在这个结构上不可能**。
   `fml_bootota_copy_ram` 把拷贝器搬进 RAM 解决了"擦的时候自己还能跑"，
   但解决不了"擦到一半掉电，复位后没人执行恢复逻辑"。
3. `fml_bootota.h` 里那句"F429 没有双 bank，这个窗口无法彻底消除"是对的**前提是保持现结构**；
   换结构就能消除，代价是跳板。

## 2. 目标与不变量

设计只在下面五条同时成立时才算达标，验收按这五条逐条打勾：

| 编号 | 不变量 | 怎么验 |
| --- | --- | --- |
| I1 | `0x08000000` 处永远是一段完整可执行的代码 | 跳板独占 S0，且 S0 永久 WRP |
| I2 | 任何擦写只针对"当前没有在执行"的副本 | 代码审查：擦除调用点只接受非活动副本地址 |
| I3 | 选哪个副本只由 EEPROM 双副本记录决定 | 掉电测试 T3 八点 |
| I4 | 升级全程不改选项字节 | 升级流程无 `OPTCR` 写操作 |
| I5 | 任一时刻至少一份 boot 副本是"已知好"的 | 升级只写非活动副本 |

**跳板永不更新**。这是 I1 的代价，也是整个方案的地基。跳板有 bug 只能 SWD + 解除 WRP
重烧，所以要按"冻结代码"的标准写：无动态分配、无协议栈、无浮点、路径可穷举。

## 3. 新分区表

总量 128 KB 不变，把 `运行区 64 KB + 暂存区 64 KB` 改切为 `跳板 16 KB + boot A 48 KB + boot B 64 KB`：

| 扇区 | 地址范围 | 大小 | 用途 | 执行地址 | 约束 |
| --- | --- | --- | --- | --- | --- |
| S0 | `0x08000000`–`0x08003FFF` | 16 KB | **跳板**（jumper） | `0x08000000` | 代码 ≤ 4 KB，永久 WRP |
| S1–S3 | `0x08004000`–`0x0800FFFF` | 48 KB | boot 副本 A（基址） | `0x08004080` | boot.bin ≤ 48 KB − 128 B |
| S4 | `0x08010000`–`0x0801FFFF` | 64 KB | boot 副本 B（基址） | `0x08010080` | boot.bin ≤ 64 KB − 128 B |
| S5–S7 | `0x08020000`–`0x0807FFFF` | 384 KB | runtime A | `0x08020080` | 不变 |
| S8–S11 | `0x08080000`–`0x080FFFFF` | 512 KB | runtime B | `0x08080080` | 不变 |

三条几何约束，都要进 `check_parity.py`：

- 跳板必须**独占整个 S0**。不能"跳板占 4 KB、boot A 从 `0x08001000` 起"——
  F4 的擦除单位是整扇区，擦 boot A 会把跳板一起擦掉。
- `jumper_base+16K == boot_a_base`、`boot_a_base+48K == boot_b_base`、`boot_b_base+64K == slot_a_base`，首尾相接无空洞。
- boot A 只有 48 KB，是新的硬上限。当前 boot-a.bin 29812 B（29.1 KB），余 18.8 KB；
  构建时断言 `size(boot-a.bin) ≤ 48K−128`。

boot 副本和 runtime A/B 一样是**带 128 B 头的包**（`mkupdate.py` 格式不变），
头部 128 B 存在副本基址，payload 从基址 +0x80 开始，所以镜像的链接地址是
`0x08004080` / `0x08010080`，不是基址。`boot-a.bin` @`0x08004000`、`boot-b.bin` @`0x08010000` 是"写到哪"，
链接时传给 `stm32f429.ld` 的 `__FLASH_ORIGIN` 是"链到哪"，两者差 128 B。向量表、字面池全是绝对地址，两份不能互烧。

## 4. 跳板

### 4.1 职责边界

跳板只做四件事：读记录、验副本、选副本、跳。**不做**：收包、擦写 Flash、跑协议栈、
响应用户命令。理由：跳板一旦 WRP 就改不了，任何一行多余代码都是永久风险面。

代码预算（上限 4 KB）——下表是原型已实测的 `-Os` 结果，不再是估算：

| 模块 | 实测 |
| --- | --- |
| 启动/时钟/最小 UART1 打印/十六进制与十进制打印 | 原型整体 3195 B，正式形态 2743 B |
| I2C 读 AT24C02（PB6/PB7，0x50，位操作时序） | 含在上一行 |
| CRC32 逐位（**不用** 1 KB 查表）+ CRC16 | 含在上一行 |
| 选副本 + `msr msp` / `bx` | 含在上一行 |
| 原型专用的 4 条串口命令 | 452 B（`JUMPER_PROTO=0` 时被裁掉） |

正式形态 2743 B，4 KB 预算余 1353 B。签名验证（HMAC-SHA256）实测在 boot 侧约 3.5 KB，
**放不进这 1353 B**——这就是"1 MB 上安全启动解不掉"的定量依据，不是估算。

签名验证（HMAC-SHA256，约 +3.5 KB）默认**不开**，理由：副本是收包链路验签后才写进去的，
跳板再做一次 CRC32 已能兜住"写坏/掉电半写"。开着会顶到 4 KB 上限。
若要防"用 SWD 直接写一个 CRC 正确的恶意副本"，再开 `JUMPER_VERIFY_SIG` 并把 S0 扩到
S0+S1（32 KB，boot A 降为 32 KB，放不下当前 boot，故不可选）—— 换句话说**这条路在 1 MB 上走不通**，
真要安全启动得换 2 MB 器件或外挂安全元件。此处如实记录，不假装能解决。

### 4.2 启动流程

```
上电/复位
  │
  ├─(1) 读 EEPROM 双副本记录，取 seq 大且 CRC 有效的一份 → rec
  │     两份都无效 → rec 视为 {slot=A, btry=0, seq=0}
  │
  ├─(2) 探两份副本：magic / hdr_ver==2 / size≤区大小 / CRC32(payload)
  │
  ├─(3) 选目标
  │     rec 有效 且 btry < 3  → target = rec.slot
  │     rec 有效 且 btry ≥ 3  → target = 1-rec.slot；rec.btry=0；commit    ← 回退
  │     rec 无效              → target = 两份都有效 ? (ver 高者) : (有效的那份)
  │     target 无效但另一份有效 → target = 另一份
  │     两份都无效             → 进 (6)
  │
  ├─(4) rec.btry += 1；commit（**必须先落盘再跳**，否则新副本起不来时无法计数）
  │
  ├─(5) SCB->VTOR = target；msr msp；bx reset_vector          → 交给 boot
  │
  └─(6) 停机：蓝灯 4 Hz + USART1 打印两份副本各自的失败原因（magic/size/crc），
        不擦不改，等 BOOT0 进 ROM DFU 或 SWD
```

`btry` 必须由跳板加：boot 自己要能被回退，就不能让"可能起不来的 boot"负责计数。
这与现有 app 侧语义一致（boot 跳 app 前 +1、runtime 起来后清 0），只是主体从 boot 换成跳板。

### 4.3 谁清 btry

新 boot 初始化完成后、跳 runtime **之前**清 `btry=0`。语义是"boot 已完成自己的职责"。
若 boot 在初始化或跳转前 fault，`btry` 保持 1/2，第三次跳板回退。
runtime 崩溃与 boot 无关，走 app 侧自己的 `btry`（`fml_meta`），两套计数互不干扰。

### 4.4 原型验证（已做）

`boot/apl/main.c` 是本文 §4.2 决策逻辑的同一份实现，当初先用 RAM 原型验过，三个刻意的减法：

| 项 | 正式版 | 原型 |
| --- | --- | --- |
| 副本位置 | boot A `0x08004000` / boot B `0x08010000` | S4 `0x08010000` / S11 `0x080E0000`（两个空闲区，不动运行区） |
| 运行位置 | Flash S0 `0x08000000`，永久 WRP | RAM `0x20000000`，OpenOCD 灌入后 resume |
| 跳转 | 真跳 | `JUMPER_JUMP=0` 只打印决策，把结论写 `0x2001F000` 供 SWD 读 |

副本探测、记录读写、btry 语义、回退规则**与正式版完全同一份代码**（`JUMPER_PROTO` 只切地址常量和那 4 条测试命令）。

板上实测六种组合（两份副本都用同一份 `boot.bin` 打的两个包，只有版本号不同）：

| # | 输入 | 期望 | 实测 |
| --- | --- | --- | --- |
| 1 | 清记录，A=v12、B=v13 | 选版本高的 B | `pick B reason=3 btry->1 seq->1 rec=ok` |
| 2 | 记录 A/btry=0 | 选 A，btry 加一 | `pick A reason=1 btry->1 seq->3` |
| 3 | 记录 A/btry=3 | 用尽，回退 B，btry 归 1 | `pick B reason=2 btry->1 seq->5` |
| 4 | 记录 B/btry=0 | 选 B，btry 加一 | `pick B reason=1 btry->1 seq->7` |
| 5 | 擦掉 A，记录清空 | 只剩 B，选 B | `pick B reason=5`，A 报 `invalid (magic)` |
| 6 | A、B 都擦掉 | 停机 | `STOP: both copies invalid, need ROM DFU / SWD` |

顺带验证到的三件事：

- 12 B 记录跨 AT24C02 的 8 B 页边界（`0x10`、`0x90` 都跨页），必须分两次页写 + 每次等 6 ms 写周期，否则第二帧被 NACK。
- `seq` 在两副本间交替累加、每次 +1，`CRC16` 覆盖前 8 字节，回读校验通过——写法则与 `fml_meta_commit` 一致。
- 原型跑在 RAM 时，`VTOR` 仍是 boot 的值、`.bss` 由 `reset_handler` 自己清；正式版进 Flash 后这段逻辑不变。

复现（历史）：原型形态已不在构建链里——`apl/main.c` 仍保留 `JUMPER_PROTO=1` 分支，
但 `scripts/build.ps1 -Slot s0` 只产正式形态，原 `proto.ps1` 与 RAM 链接脚本已随原型阶段结束删除。
（当时流程：`build.ps1 -Real` 之外再用 RAM 形态 → `proto.ps1 -Action setup` → `-Action demo` → `-Action clean`。）

## 5. EEPROM 记录

AT24C02（256 B）现有占用：`0x00`/`0x80` app 元数据、`0xC0` floor、`0xD0` boot-pending、`0xE0` panic。
`0x0C–0x7F` 与 `0x8C–0xBF` 都是空的，新增 boot 槽记录放 `0x10` / `0x90`，与 app 元数据完全对称：

| 地址 | 长度 | 内容 |
| --- | --- | --- |
| `0x00` | 12 | app 元数据 #0（不变） |
| `0x10` | 12 | **boot 槽记录 #0（新增）** |
| `0x80` | 12 | app 元数据 #1（不变） |
| `0x90` | 12 | **boot 槽记录 #1（新增）** |
| `0xC0` | 8 | 版本下限 floor（不变） |
| `0xD0` | 8 | ~~boot-pending~~ **废弃**（见下） |
| `0xE0` | 16 | panic（不变） |

boot 槽记录 12 B，与 `fml_meta` 同构，直接复用 `fml_meta_crc16` 与"只覆盖较旧副本"的写法则：

```
u32 magic = 0x4C535442 ('B''T''S''L')
u16 seq         递增序号
u8  slot        活动副本：0 = A，1 = B
u8  btry        已尝试次数（跳板跳前 +1，boot 起来清 0）
u16 crc16       覆盖前 8 字节（magic+seq+slot+btry，与 fml_meta 的 CRC_SPAN 一致）
u16 rsvd
```

`0xD0` 的 boot-pending **删掉**：新方案里"新副本已写、记录未切"不需要额外标记——
跳板按"记录优先、版本兜底"就能选对，多一个状态只多一个掉电点。
（`check_parity.py` 里 boot-pending 的重叠与越界检查随之改为检查 boot 槽记录。）

## 6. 升级流程（与现有实现的差异）

| 步骤 | 现在（stage 方案） | 新方案（双副本） |
| --- | --- | --- |
| 收包目标 | S4 暂存区 | **非活动副本**（`0x08004000` 或 `0x08010000`） |
| 收包校验 | magic/size/CRC/签名 | 同左，不变 |
| 收完动作 | 置 pending（`0xD0`） | 切 boot 槽记录（`0x10`/`0x90`）+ `btry=0` |
| 下次启动 | boot 自己擦 S0–S3、从 S4 搬、回读、跳 | **跳板**直接跳新副本，boot 不做任何擦写 |
| 掉电后果 | 擦 S0–S3 窗口内掉电 = 砖 | 只损失一个非活动副本，另一份照跑 |

`fml_bootota.c` 的改动是"删多增少"：

- `fml_bootota_receive`：`tgt.base/first_sector/last_sector` 从 stage 换成非活动副本；
  `tgt.vec_lo/hi` 从"运行区"换成"该副本自身地址范围"。
- `fml_bootota_boot_guard` 与 `fml_bootota_copy_ram` **整段删除**（含 `.ramfunc` 段与
  `startup` 里的拷贝代码）。这是最大的一笔减法：约 190 行，以及"擦自己"这个固有的复杂点。
- 新增 `fml_bootslot_load/commit/clear_btry/switch`（可直接复用 `fml_meta.c` 的实现骨架，
  只换 magic 与地址）。
- boot 在 `boot_main` 跳 runtime 前调 `fml_bootslot_clear_btry()`。

## 7. 掉电点穷举

八种断点，每一种复位后都还能启动；没有任何一行"擦正在执行的扇区"。

| # | 掉电时刻 | 介质状态 | 复位后跳板 | 结果 |
| --- | --- | --- | --- | --- |
| 1 | 写非活动副本途中 | 活动副本完好，非活动半写 | 记录未变、btry=0 → 跳活动副本 | 旧版启动，重试即可 |
| 2 | 非活动副本写完、记录未切 | 两份完整，记录指旧的 | 按记录跳旧副本 | 旧版启动 |
| 3 | 写记录副本 #0 途中 | #0 半写，#1 指旧 | seq/CRC 取 #1 | 旧版启动 |
| 4 | 记录切完、未复位 | 记录指新副本 | 跳新副本，btry=1 | 新版启动 |
| 5 | 跳板 `btry+1` 落盘途中 | 一次计数丢失 | 取另一份旧记录（btry 少 1） | 最多多重试一轮，不会误回退 |
| 6 | 新 boot 初始化中 fault | 记录指新副本 | btry 递增直到 3 | 第三次回退旧副本 |
| 7 | 新 boot 清 btry 时 | 双副本之一半写 | 取另一份（btry=1/2） | 多跳一次后收敛 |
| 8 | 升级后 runtime 崩 | boot 完好 | 不涉及跳板 | 走 app 侧 btry 换槽 |

**边界，必须写清**：跳板能自动恢复的是"单副本损坏"。两份同时坏只可能来自外部破坏
（SWD 误擦、Flash 老化、量产误操作），这种情况跳板停机，靠 ROM DFU 兜底，**不声称能自愈**。

## 8. 迁移步骤（一次性，旧板不可原地升级）

旧 boot 不认识新布局，因此这不是 OTA，是一次 SWD 重刷。顺序刻意设计成"每一步之后板子都能启动"：

**一条命令**：`.\scripts\flash.ps1 -Mode migrate`（顺序 **副本 B → 跳板 → 副本 A**，每步 `verify`，
不碰 app 槽、不 mass_erase）。这个顺序让迁移本身也掉电安全：

- 写副本 B（S4）：旧布局里 S4 是空闲暂存区，写它不影响正在跑的旧 boot，掉电只是白写。
- 写跳板（S0）：这一刻旧 boot 没了，但 S4 里已有整份副本 B，跳板校验后必然选它。
- 写副本 A（S1-S3）：写一半掉电，跳板校验 A 失败会退回 B。

反过来"先 A 后跳板"最危险：写 A 已经把旧 boot 的 S1-S3 盖掉，此时掉电，S0 还是旧 boot 的头、
身体却烂了，直接砖。所以 `migrate` 强制要求 `boot_update_a.bin` 和 `boot_update_b.bin` 两份包都在。

手工等价步骤，以及与旧文的差异：

1. 备份 EEPROM：SWD 读 `0x50` 的 256 B，存档到 `out\tmp\`。
2. **不要 mass_erase**：app 槽里有能跑的 runtime 就别清，否则第 7 步之前板子是黑的。
   （要干净重来才 `-Action disable` + `-Mode all`，那条路会连 app 一起清掉。）
3. 确认 app 槽可用；不可用就先 `-Mode b` 烧一份 `update-b.bin`。
4. 烧 **boot B** 到 `0x08010000`（`boot_update_b.bin`，整包含 128 B 头）。S4 在旧布局里空闲，写入无害。
5. SWD 读回 `0x08010000` 校验，确认副本 B 是好的——它是第 6 步之后唯一能跑的东西。
6. 烧 **跳板** 到 `0x08000000`。跳板落地的瞬间板子就能启动，且必然选 B。
   跳板是 `scripts\build.ps1 -Slot s0` 的产物 `build\boot-s0.bin`，首 8 字节 = 向量表（MSP `0x20020000` + Reset）；
   没有向量表的镜像**绝不能烧进 S0**（`flash.ps1` 的 `Assert-Jumper` 会拦）。
7. 烧 **boot A** 到 `0x08004000`（`boot_update_a.bin`），读回校验。此后跳板按版本号/记录选 A。
8. 清 EEPROM 的 boot 槽记录（`bootclear`）。旧记录格式不同，会被 magic/CRC 挡掉，
   跳板走"记录无效→按版本号选"分支，也能启动，但显式清掉更干净。
9. 复位，确认：跳板打印 `pick A`，boot banner 出现，`bootinfo` 显示 `active: A (no record...)`。

第 6 步是唯一"烧完就不可回头"的动作，之前必须完成第 5 步的读回校验。
S0 的 WRP 在第 6 步之后单独使能（`protect.ps1 -Action jumper`，先跑通再锁，
避免"锁了才发现跳板有问题"）。

**回退到 v1.11**：`-Action disable` 后用 v1.11 的 `flash.ps1 -Mode all`（旧脚本在 git 历史里），
或直接 SWD 烧旧 `boot.bin` 到 `0x08000000` + mass_erase。旧固件不认识新布局，反向也要重刷。

## 9. 改动清单

| 文件 | 动作 | 状态 |
| --- | --- | --- |
| `boot/fml/fml_image.h` | 新增 `FML_JUMPER_BASE/SIZE`、`FML_BOOT_A_BASE/SIZE/SECTOR_*`、`FML_BOOT_B_*`；删 `FML_BOOT_STAGE_*` 与 `FML_BOOT_RUN_*` | 已做 |
| `boot/fml/fml_bootslot.h/.c` | 新增：boot 槽记录双副本，骨架抄 `fml_meta.c` | 已做 |
| `boot/apl/main.c` + `boot/project/stm32f429.ld` | `apl/main.c`（跳板全部代码，不 include boot 任何头，不在 build.ps1 的 `$Sources` 里）/ `project/stm32f429.ld`（ORIGIN `0x08000000`，LENGTH 16K，`.isr_vector` 在最前）；构建入口在 `boot/scripts/build.ps1 -Slot s0`，产物 `build/boot-s0.bin` | 已做（`g_isr_vector` 提供 16 项向量表，构建自带 MSP/Reset 自检） |
| `boot/fml/fml_bootota.c` | `receive` 目标改非活动副本；删 `boot_guard` 与 `copy_ram`、pending 三件套 | 已做 |
| `boot/project/stm32f429.ld`（`-Slot a`） | `--defsym` 的 ORIGIN `0x08004080`（不是 `0x08004000`，前面 128 B 是副本头），LENGTH 48K−128 | 已做 |
| 同上（`-Slot b`） | 不再单独成文件：与 A 只差 `--defsym` 的 ORIGIN `0x08010080` / LENGTH 64K−128 | 已做 |
| `boot/apl/`（CLI） | `bootinfo` 显示两份副本 + 记录；`bootup` 写非活动副本；`bootpend` 删除；`bootclear` 改为清 boot 槽记录 | 已做 |
| `boot/apl/boot_main.c` | `boot_guard` 调用点改为 `fml_bootslot_clear_btry()` | 已做 |
| `boot/bsl/bsl_flash.c` | 三个 `wrp_*` 合成 `bsl_flash_wrp_boot_region()`（S0-S4 全保护判定） | 已做 |
| `boot/scripts/build.ps1` | `-Slot a\|b\|both`，按副本分别链接、分别限长，末尾对两份包做一致性检查 | 已做 |
| `boot/scripts/pack.ps1` | `-Target boot -Slot a\|b` 出 `boot_update_a.bin` / `boot_update_b.bin` | 已做 |
| `boot/scripts/flash.ps1` | `-Mode migrate\|jumper\|boota\|bootb`；`-Mode boot` 直接抛错（旧命令会错位 128 B）；`migrate` 顺序 B→跳板→A，要求两份包齐全 | 已做 |
| `boot/scripts/protect.ps1` | `-Action jumper`：只保护 S0；顺手修掉旧的 OPTCR 计算缺陷（AND 会把 RDP 一起清零） | 已做 |
| `boot/tools/mkupdate.py` | boot 包向量判定改"任一副本 payload 区间" | 已做 |
| `boot/tools/check_parity.py` | 分区断言改五段首尾相接；EEPROM 断言改 boot 槽记录；新增 ld ORIGIN/LENGTH 与头文件的一致性断言 | 已做 |
| `boot/docs/reqs/bootloader-features.xlsx` | 新增/改写相关条目 | 已做 |
| `docs/arch/01-partition-and-image.md` | 按新分区表更新 | 已同步 |

包格式（128 B 头）、`mkupdate.py` 的头结构、签名方案全部不变——**这次只改布局，不改格式**。

## 10. 验证

静态（已通过，每次构建自动跑）：

- `python boot\tools\check_parity.py`：五段首尾相接、扇区与地址自洽、EEPROM 记录不重叠不越界、
  boot 槽记录 8 B 页对齐、**`build.ps1` 传给 `stm32f429.ld` 的 ORIGIN/LENGTH 与 `fml_image.h` 一致**。
- 链接期：`boot-a.bin ≤ 48 KB−128`、`boot-b.bin ≤ 64 KB−128`（超限由 `build.ps1` 判死）。
- 产物核对：`boot-a.bin` / `boot-b.bin` 各 29812 B（Reset `0x08009385` / `0x08015385`）；
  `boot_update_a.bin` / `boot_update_b.bin` 各 29940 B，`mkupdate --dump` 验签通过。
  比初版 29300 B 多 512 B，全部来自 §10.1 第 4 条那个"擦除前判归属"的预检与它的提示文案。
- 跳板：`scripts/build.ps1 -Slot s0` 收尾自检首 8 字节必须是 `0x20020000` + S0 内的 Thumb Reset。

### 10.1 上板实测（2026-12-20，野火 F429 挑战者 V2 + CMSIS-DAP）

| 用例 | 结果 | 实测证据 |
| --- | --- | --- |
| M 迁移 v1.11 → v1.12 | **通过** | `-Mode migrate` 三步全部 `Verified OK`（B@0x08010000 → 跳板@0x08000000 → A@0x08004000）；复位后 `[jumper] S0 resident` + `pick A` + `jump 0x0800928D`，boot 起来跳 app，runtime heartbeat 正常 |
| T1 记录优先 | **通过** | `rec slot=B btry=0` → `pick B reason=1` → 跳 `0x080152A9` |
| T1b 无记录按版本选 | **通过** | `bootclear` 后 `rec none` → `pick A reason=3`（同版本取 A） |
| T3 非活动副本写坏 | **通过** | 擦掉副本 A 的 S2 扇区（payload 中间挖洞）→ `[jumper] A base=0x08004000 invalid (crc32)` → `pick B` → 启动链完整 |
| T5 单副本头部损坏 | **通过** | 擦掉 S1（整段 A 头）→ `invalid (magic)` → 回退 B，板子照常启动 |
| T6 旧记录 | **通过** | 迁移前 EEPROM 里的旧 boot-pending 格式被 magic/CRC 挡掉，跳板走"记录无效"分支 |
| boot 自更新（写非活动副本） | **通过** | 跑在 A 时串口推送 B 包：`target copy B @0x08010000 (active is A)` → `done: v15 crc/sig ok` → `new copy committed, rebooting` → 跳板 `B v15` → `pick B`，**A 全程未被擦** |
| WRP jumper 档 | **通过** | `protect.ps1 -Action jumper` → 新会话复查 `nWRP[4:0]=0x1E`；此后 `-Mode jumper` 烧 S0 失败（WRPERR），`-Mode boota` 仍成功 |
| 恢复模式 CLI | **通过** | `bootinfo` 正确显示 active + 两份副本的 v/crc/sig；`sig` 列出四个镜像；`bootclear` 清记录 |
| T7 拿错副本的包 | **通过** | 跑在 A 上推 A 包：`[ota] reject: package is linked for the RUNNING image (reset 0x08009384), target untouched` → `failed=FML_SD_ERR_ACTIVE (-11)`；跑在 B 上推 B 包同样拒（`reset 0x08015384`）。**两次都是一个扇区都没擦** |
| 正向回归（正确副本包） | **通过** | 跑在 B 推 A 包：`erasing A`（首块判归属之后才擦）→ `done: v19 payload=29812 crc=0xE2FA2215 sig=ok` → `copy A v19 ready` → 切记录 → 复位 `rec slot=A` → `pick A reason=1` |
| T4 双副本失效 | 未测 | 需同时破坏 A、B 并确认停机 + BOOT0 DFU 可救 |
| T2 连续三次失败 | 未测 | 需要一个上来就 HardFault 的副本 |
| 八点掉电注入 | 未测 | 需继电器/手动切电；已用"擦扇区挖洞"近似覆盖第 1、2、5 点的介质状态 |

**上板过程中新发现并修掉的四个缺陷**（都很致命，静态检查发现不了）：

1. 跳板正式版**没有向量表**：`stm32f429_jumper.ld` 里没有 `.isr_vector` 段，`main.c` 也没定义向量数组，
   `-Real` 的产物首 8 字节是 `reset_handler` 的指令。这样的镜像烧进 S0，复位时 CPU 把代码字节当栈顶，
   永远起不来。→ 已加 `g_isr_vector[16]` + ld 的 `.isr_vector` 段 + `-Real` 产物自检。
2. `-Real` **不隐含真跳**：`JUMPER_JUMP` 只受 `-Jump` 控制，于是正式版进 S0 后"选好副本却不跳"，
   板子停在跳板里。→ `-Real` 现在一律置 `JUMPER_JUMP=1`。
3. `protect.ps1` **写选项字节没生效**：Tcl 里没清 OPTLOCK(bit0)，`mww OPTCR` 只写进了寄存器镜像，
   同一会话读回"看起来成功"，换新会话就变回 `0x1F`。→ 写前显式清 bit0，写后检查 `FLASH_SR.WRPERR` 与目标 nWRP。
4. **boot 自身 OTA 先擦后判**（T7 当场踩到）：块 0 里只有文件名和长度，Reset 要到首块数据才出现，
   而 `fml_ota` 原来在块 0 之后就擦目标副本。于是一个"给正在运行的那份链接的包"会先把**唯一备份副本**
   擦成灰、再在整包校验里报 `reset out of range`——备份没了，功能却没生效。→ 擦除下移到首块数据到手之后：
   先按包内 Reset（payload+4，清 Thumb 位）判归属，落在活动副本区间直接拒 `FML_SD_ERR_ACTIVE (-11)`，
   落在两个区间之外拒 `-8`，两种都**一个字节都不擦**；SD 路径本来就是这个语义，现在三条链路一致。

生产/调试的差异：跳板的产物名当时从 `jumper.bin` 分出原型版（现统一为 `build/boot-s0.bin`，原型形态已移除），
`flash.ps1 -Mode migrate` 顺序改为 **副本 B → 跳板 → 副本 A**（见 §8），迁移过程本身掉电安全。

## 11. 风险与取舍

- **跳板冻结**：S0 开 WRP 后跳板不可改，所以顺序是"先跑通 T1、T1b、T3、T5、T6，再
  `protect.ps1 -Action jumper` 上锁"——这两步都在 2026-12-20 完成了。剩下的 T2/T4/T7
  **不需要改跳板一行代码**，在已锁档下就能做：
  - T2：往 Slot A 烧一个起不来的 runtime，让 boot 的 `btry` 连累三次后回退到 B；
  - T4：同时擦掉 A、B，确认跳板停机并打印两份副本各自的失败原因（S0 不在破坏范围内，
    BOOT0 DFU 也只用来救 S1–S4）；
  - T7：跑在 A 上推一份 A 的包，确认被拒 `FML_SD_ERR_ACTIVE (-11)`。
  真正必须先 `-Action disable` 的只有"重刷跳板 S0"这一个动作，而这个动作本身有把选项
  字节写坏的风险，所以量产板不该有这条路径。
- **boot 上限降到 48 KB**：当前 29812 B，余量 18.8 KB。boot 后续若要加功能（比如更大的
  恢复模式、USB DFU），会先撞这个上限而不是 1 MB 总容量。
- **产物变多**：`boot-s0.bin` + `boot-a.bin` + `boot-b.bin`，再加两个包。卡上仍只放一个 `BOOT.BIN`：
  写哪个副本由包内 Reset 决定，落在当前运行的副本会被拒——用户不用记"我现在是 A 还是 B"。
- **安全启动走不通**：跳板验签名会顶破 4 KB，扩 S0 又会让 boot A 小于 28.5 KB。1 MB 单 bank
  上这个需求解不掉，要解决得换 2 MB 双 bank 器件（`STM32F429IIT6`，同 LQFP176）。
- **收益**：boot 升级与 runtime 升级从此同一套语义——都靠"双副本 + 记录 + 计数回退"，
  boot 区不再有"擦自己"这个特殊路径，`fml_bootota.c` 净删约 190 行。
