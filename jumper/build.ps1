# 构建跳板（原型 / 正式两种形态）
#
#   .\build.ps1                 # 原型：跑在 RAM，副本用 S4/S11，不真跳 -> jumper-ram.bin
#   .\build.ps1 -Jump           # 原型 + 真跳（只在对的副本布局下用）
#   .\build.ps1 -Real           # 正式形态：进 S0（0x08000000），带向量表 -> jumper.bin
#
# 两种形态的产物**不共用文件名**：原型给 proto.ps1 用（OpenOCD load 到 0x20000000），
# 正式版给 scripts/flash.ps1 用。早先共用 jumper.bin，结果跑过原型之后再迁移，
# flash.ps1 拿到的是一份没有向量表的 RAM 镜像（首字是 reset_handler 的指令），
# 被 Assert-Jumper 当成"MSP 不在 SRAM"拦下——拦是对的，但报错让人摸不着头脑。
#
# 为什么单独一个工程、不并进 boot：跳板的全部价值在于"boot 坏掉时它还能跑"，
# 所以它不能依赖 boot 的任何代码（bsl/fml/apl 一行都不 include），
# 只能自己用裸寄存器实现串口输出、EEPROM 读、CRC 校验。
param(
    [switch]$Jump,
    [switch]$Real
)
$ErrorActionPreference = 'Stop'

$JumperRoot = $PSScriptRoot
$BootRoot   = Split-Path -Parent $JumperRoot
# 产物统一落 boot\build\，不在 jumper\ 下另建 build 子目录
$BuildDir   = Join-Path $BootRoot 'build'
$Toolchain  = 'D:\ExPrograms\DevelopTool\gcc-arm\bin'

function Resolve-Tool([string]$name) {
    $inPath = Get-Command $name -ErrorAction SilentlyContinue
    if ($inPath) { return $inPath.Source }
    $local = Join-Path $Toolchain "$name.exe"
    if (Test-Path $local) { return $local }
    throw "找不到 $name，请把 arm-none-eabi 工具链加入 PATH 或修改 `$Toolchain"
}

$Gcc     = Resolve-Tool 'arm-none-eabi-gcc'
$Objcopy = Resolve-Tool 'arm-none-eabi-objcopy'
$Size    = Resolve-Tool 'arm-none-eabi-size'

New-Item -ItemType Directory -Force -Path $BuildDir | Out-Null

$Proto = if ($Real) { 0 } else { 1 }
# 正式版就是要真跳：进 S0 的跳板选了副本却不跳，等于一块砖。所以 -Real 隐含真跳。
$JumpFlag = if ($Jump -or $Real) { 1 } else { 0 }

$LdScript = if ($Real) {
    # 正式版进 S0：ORIGIN 0x08000000、16 KB。文件与本文一起提交，先只做编译验证。
    Join-Path $JumperRoot 'stm32f429_jumper.ld'
} else {
    Join-Path $JumperRoot 'stm32f429_jumper_ram.ld'
}

if (-not (Test-Path $LdScript)) {
    throw "缺少链接脚本 $LdScript"
}

$Cflags = @(
    '-mcpu=cortex-m4', '-mthumb', '-mfloat-abi=soft'
    '-std=c11', '-Os', '-g3', '-Wall', '-Wextra', '-Werror'
    '-ffreestanding', '-fno-builtin', '-fno-common'
    '-ffunction-sections', '-fdata-sections'
    "-DJUMPER_PROTO=$Proto", "-DJUMPER_JUMP=$JumpFlag"
)

$Elf = Join-Path $BuildDir $(if ($Real) { 'jumper.elf' } else { 'jumper-ram.elf' })
$Bin = Join-Path $BuildDir $(if ($Real) { 'jumper.bin' } else { 'jumper-ram.bin' })
$Map = Join-Path $BuildDir $(if ($Real) { 'jumper.map' } else { 'jumper-ram.map' })
Write-Host ("[jumper] build proto={0} jump={1} ld={2}" -f $Proto, $JumpFlag, (Split-Path -Leaf $LdScript)) -ForegroundColor Cyan
& $Gcc @Cflags (Join-Path $JumperRoot 'main.c') `
    -T $LdScript -nostdlib -nostartfiles '-Wl,--gc-sections' `
    "-Wl,-Map=$Map" '-Wl,--no-warn-rwx-segments' `
    -lgcc -o $Elf
if ($LASTEXITCODE -ne 0) { throw "编译失败（exit $LASTEXITCODE）" }

& $Objcopy -O binary $Elf $Bin
& $Size $Elf

$binLen = (Get-Item $Bin).Length
Write-Host ("[jumper] {0} = {1} bytes (Flash 形态预算 4 KB 的 {2:P1})" -f (Split-Path -Leaf $Bin), $binLen, ($binLen / 4KB))
if ($binLen -gt 4KB) {
    Write-Host "[jumper] WARN: 超过 4 KB 代码预算，正式版 S0(16 KB) 仍放得下，但验证签名的余量会被吃掉" -ForegroundColor Yellow
}

# 正式形态自检：复位时 CPU 从 0x08000000 取 MSP、+4 取 Reset，缺向量表就是一块砖。
if ($Real) {
    $b = [IO.File]::ReadAllBytes($Bin)
    $msp   = [BitConverter]::ToUInt32($b, 0)
    $reset = [BitConverter]::ToUInt32($b, 4)
    if (($msp -lt 0x20000000) -or ($msp -gt 0x20020000)) {
        throw ("正式版首字 0x{0:X8} 不是 SRAM 栈顶——向量表没放进来（检查 .isr_vector 段与 g_isr_vector）" -f $msp)
    }
    if (($reset -lt 0x08000000) -or ($reset -ge 0x08004000) -or (($reset -band 1) -eq 0)) {
        throw ("正式版 Reset 0x{0:X8} 不在 S0 内或不是 Thumb 地址" -f $reset)
    }
    Write-Host ("[jumper] 向量表 ok: MSP=0x{0:X8} Reset=0x{1:X8}" -f $msp, $reset) -ForegroundColor Green
}
Write-Host "[jumper] ok -> $Bin" -ForegroundColor Green
