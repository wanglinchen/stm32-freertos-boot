# jumper：boot 掉电自恢复的跳板

`0x08000000` 处那段永不更新、只负责"验两份 boot 副本并跳过去"的代码。
设计见 `boot/docs/design/boot-recovery.md`，本目录是它的可运行原型。

## 为什么单独一个工程

跳板的全部价值在于 **boot 坏掉时它还能跑**。所以它不能 include `bsl/`、`fml/`、`apl/` 的任何一行——
那些代码正是它要兜底的对象。串口输出、EEPROM 读、CRC 校验在这里全部是裸寄存器重新实现的。

代价是重复代码，收益是"boot 仓编译挂了，跳板仍然编得出来、仍然能验"。

## 三种形态

| 形态 | 入口 | 副本位置 | 产物 | 用途 |
| --- | --- | --- | --- | --- |
| 原型（默认） | RAM `0x20000000` | S4 / S11 两个空闲区 | `jumper-ram.bin` | 不写 Flash 就能反复验决策逻辑 |
| 原型 + 真跳 | RAM | 同上 | `jumper-ram.bin` | 联调跳转（假副本向量不对，会跑飞，仅限调试） |
| 正式 | Flash S0 `0x08000000` | boot A `0x08004000` / boot B `0x08010000` | `jumper.bin` | 进 S0，由 `flash.ps1 -Mode jumper/migrate/all` 烧写 |

原型不碰运行区：由 OpenOCD 把 `jumper-ram.bin` 灌进 SRAM 后 resume，全程不写 `0x08000000` 起的 16 KB。

两种形态**产物文件名不同**，不会互相覆盖：正式版首 8 字节是向量表（MSP `0x20020000` + Reset `0x08000041`），
原型版首 8 字节是 `reset_handler` 的指令。把 `jumper-ram.bin` 当正式版烧进 S0，
复位时 CPU 取的"栈顶"会是代码字节，芯片起不来——`build.ps1 -Real` 与 `flash.ps1` 都会拦这种情况。

## 怎么跑

```powershell
cd D:\Users\Local\stm32-freertos\boot\jumper
.\build.ps1                  # 原型，约 3.2 KB
.\build.ps1 -Real            # 正式形态（只编译，不烧），约 2.7 KB

.\proto.ps1 -Action setup    # 打 v12/v13 两个包，烧到 S4(A)、S11(B)
.\proto.ps1 -Action demo     # 连跑四个决策场景，打摘要表
.\proto.ps1 -Action run -ClearRec                 # 清记录后直接决策
.\proto.ps1 -Action run -RecSlot a -RecBtry 3     # 记录指 A 且 btry 用尽 → 应回退 B
.\proto.ps1 -Action clean    # 擦 S4/S11，恢复现场
```

串口固定 USART1 = `COM6`（115200），跳板起来先等 3 s 命令，超时自己决策。

产物统一落在 `boot\build\`（`jumper.bin` / `jumper-ram.bin` 与各自的 `.elf`/`.map`），本目录下不建 `build` 子目录。

## 原型专用命令

上电后 3 s 内可以从 USART1 发：

| 命令 | 作用 |
| --- | --- |
| `W<0\|1><0-9>` | 写 boot 槽记录（槽 0=A 1=B，第二个字符是 btry） |
| `C` | 清记录（两份都写 0） |
| `I` | 打印当前记录 |
| `G` | 立即决策 |

`JUMPER_PROTO=0` 时这 4 条命令整段被裁掉（省 452 B），正式版没有用户交互入口。

## 实测结论

六种组合在板上全通（明细见设计文档 §4.4）：无记录选版本高、记录优先、btry 三次回退、
只有一份有效、两份都坏停机。`seq` 双副本交替递增、`CRC16` 回读自洽。

代码体积（`-Os`）：正式形态 **2858 B**（带 64 B 向量表），16 KB 的 S0 里余 13.5 KB。HMAC-SHA256 约 3.5 KB，
**装不进去**——所以"要不要在跳板里验签名"这个问题，在 1 MB 的 F429IGT6 上是"不能"，
不是"先不做"。要安全启动只能换 2 MB 双 bank 器件或外挂安全元件。

## 两个踩过的坑

1. **AT24C02 是 8 B 页**。12 B 的记录写在 `0x10`/`0x90` 都会跨页，必须拆成 8 B + 4 B 两帧，
   每帧后等 6 ms 内部写周期；一次性写 12 B 会让第二帧被 NACK，但前 8 B 已经写进去了——
   也就是"看起来写成功、读回来 magic 对、CRC 不对"。
2. **原型里的假副本向量不指向自己**。包是用编给 `0x08000000` 的 `boot.bin` 打的，
   Reset 落在 `0x08004F95`，不在测试区范围内。所以 `JUMPER_PROTO=1` 时向量检查放宽成
   "落在片内 Flash 即可"，正式版才要求"落在本副本自己区间内"。

## 还没做的

- 把跳板烧进 S0 并开 WRP（`flash.ps1 -Mode migrate` 已就绪，等上板执行）
- 真跳联调：两份真正链在 `0x08004080`/`0x08010080` 的 boot 副本已产出，文件级校验通过，尚未上板
