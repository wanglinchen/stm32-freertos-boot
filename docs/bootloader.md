# STM32F429IGT6 Bootloader 设计说明

## 1. 目标与指示灯语义

| 阶段 | 蓝灯 (PB0) | 绿灯 (PB1) |
| --- | --- | --- |
| bootloader 正常运行（运行态，含无升级包直接跳转） | **1 Hz 闪烁** | 灭 |
| 检测到升级包、加载前提示（3 s） | 常亮 | 灭 |
| 正在把升级包从 staging 搬到 app 区 | 常亮（全程不闪） | 灭 |
| 加载完成、即将跳转 | 灭 | 常亮 300 ms |
| 出错（升级包无效 / 搬运失败 / app 校验失败） | 5 Hz 闪烁（死循环，便于肉眼定位） | 灭 |
| runtime 运行中 | 灭 | 1 Hz 闪烁 |

灯的实际引脚与极性全在 `bsl/bsl_board.h` 四个宏 + `BSL_LED_ACTIVE_HIGH` 里，**当前 PB0/PB1、高电平点亮是占位默认值**，必须按自己板子的原理图核对后修改。

## 2. Flash 分区（STM32F429IGT6，1 MB）

| 区域 | 起始地址 | 大小 | 扇区 | 说明 |
| --- | --- | --- | --- | --- |
| boot | `0x08000000` | 64 KB | 0-3（16+16+16+16 KB） | 本 bootloader，只在这里跳转执行 |
| app | `0x08010000` | 832 KB | 4-10（64 KB + 6×128 KB） | 正式应用；前 128 B 是升级包头 |
| staging | `0x080E0000` | 128 KB | 11 | 待安装的升级包，boot 校验后搬到 app |

app 区实际运行地址是 `0x08010080`（`0x08010000` + 128 B 头），因为 `SCB->VTOR` 要求向量表 128 字节对齐，把包头放在 payload 之前正好满足。

## 3. 升级包格式

128 字节小端头 + payload（payload 开头就是 app 的向量表）：

| 偏移 | 字段 | 类型 | 说明 |
| --- | --- | --- | --- |
| 0x00 | magic | u32 | `0x544F4F42`（'BOOT'） |
| 0x04 | hdr_ver | u16 | 当前为 1 |
| 0x06 | img_ver | u16 | 镜像版本 |
| 0x08 | size | u32 | payload 字节数 |
| 0x0C | crc32 | u32 | payload 的 CRC32（zlib 多项式 0xEDB88320） |
| 0x10 | entry_off | u32 | 入口相对 payload 的偏移，正常 0 |
| 0x14 | build_id | u32 | 构建序号/时间戳，仅追溯 |
| 0x18 | reserved | 104 B | 置 0 |

`tools/mkupdate.py` 生成与校验该格式（CRC 与 Python `zlib.crc32` 一致，boot 内部的查表实现结果相同）。

## 4. 启动流程

1. `bsl_board_init()`：HSI 16 MHz、APB1/APB2 不分频、开 GPIO/USART 时钟；SysTick 1 ms；LED、串口 115200。
2. 蓝灯进入 1 Hz 闪烁（运行态）并串口打印 banner，保持 `FML_BOOT_BLINK_MS`（1000 ms，可设 0 关闭）一个最小展示窗口。
3. `fml_image_check(STAGING)` 校验 staging 区升级包：
   - magic / hdr_ver / size 边界 / MSP 落在 `0x20000000..0x20020000` / Reset 的 Thumb 位 / Reset 指向 Flash / CRC32。
4. 校验通过则蓝灯转常亮、保持 `FML_PRELOAD_HOLD_MS`（3 s）作为加载前提示，然后 `fml_loader_apply(0)`：
   - 逐扇区擦除 app 区（扇区 4-10）；
   - 按 4 KB 块把 staging 的 payload 写进 app 区；
   - 回读 app 区再校验一次，通过则作废 staging（写 0 冲掉 magic，不需要擦除）。

   擦写搬运全程蓝灯保持常亮，不闪烁（见 `docs/requirements/led-indicator.md` v1.2 / R-LED-11、R-LED-12）。
5. `fml_image_check(APP)`：无效 → 出错闪烁死循环；有效 → 蓝灯灭、绿灯亮 300 ms。
6. `fml_jump_to_image()`：关中断、关 SysTick、清 NVIC 全部使能与挂起位、设 `SCB->VTOR`、`msr msp` + `bx` 跳到 app 的 Reset_Handler。

staging 区没有有效包时直接跳到已有的 app（纯校验跳转），所以"只烧 boot + 只烧 app"也能跑。

## 5. 时钟与依赖

- 只用 **HSI 16 MHz**，不启用 PLL、不依赖外部晶振；Flash 在 16 MHz 下 0 等待周期即可。
- 自写最小寄存器头（`bsl/stm32f4_regs.h`），不依赖 CMSIS / HAL / 标准外设库，`arm-none-eabi-gcc` + newlib-nano 即可构建。
- 串口日志：USART1，PA9(TX)/PA10(RX)，115200 8N1。

## 6. 构建与烧录

```powershell
cd boot
.\scripts\build.ps1                                  # -> build\boot.elf / boot.bin
cd ..\runtime
.\scripts\build.ps1                                  # -> build\runtime.bin（链接在 0x08010080）
cd ..\boot
.\scripts\pack.ps1 -Bin ..\runtime\build\runtime.bin  # -> build\update.bin（128 B 头 + payload）
.\scripts\flash.ps1 -Mode all -DryRun                # 先看要执行的 OpenOCD 命令
.\scripts\flash.ps1 -Mode all                        # 全片擦除 + 烧 boot + 烧升级包 + 复位
.\scripts\flash.ps1 -Mode update                     # 只换升级包，模拟一次 OTA
```

`Makefile`（`project/Makefile`）是等价的手工构建入口，需要 `arm-none-eabi-gcc` 在 PATH 中。

烧录使用 OpenOCD + CMSIS-DAP（FireDAP-Pro），脚本里写死了本机路径：

- `D:\ExPrograms\DevelopTool\Openocd\bin\openocd.exe`
- `-s D:\ExPrograms\DevelopTool\Openocd\openocd\scripts`
- `interface/cmsis-dap.cfg` + `target/stm32f4x.cfg`

## 7. 待确认 / 已知限制

- **LED 引脚与极性是占位值**（PB0 蓝、PB1 绿、高电平点亮），需按原理图改 `bsl/bsl_board.h`。
- 升级入口目前只有"staging 区预置升级包"一条路径，没有串口 YMODEM / SD 卡 / USB DFU 接收端；要加的话在 `apl/boot_main.c` 里增加"写入 staging 区"的分支即可，loader 与格式都不用改。
- bootloader 未做固件回滚（只有单 app 槽），若需要 A/B 双槽要重新划区。
- runtime 侧 `fml/` 与 `osl/` 是预留分层，最小应用未使用，接入 RTOS 后从 `osl` 补充调度与 IPC。
