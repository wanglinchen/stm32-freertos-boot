# 构建跳板（原型 / 正式两种形态）
#
#   .\build.ps1                 # 原型：跑在 RAM，副本用 S4/S11，不真跳
#   .\build.ps1 -Jump           # 原型 + 真跳（只在对的副本布局下用）
#   .\build.ps1 -Real           # 正式形态：副本用 S1-S3 / S4（还没接线，仅编译验证）
#
# 原型不碰 Flash：产物是 jumper.bin，由 proto.ps1 用 OpenOCD load 到 0x20000000 后 resume。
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
$BuildDir   = Join-Path $JumperRoot 'build'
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
$JumpFlag = if ($Jump) { 1 } else { 0 }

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

$Elf = Join-Path $BuildDir 'jumper.elf'
Write-Host ("[jumper] build proto={0} jump={1} ld={2}" -f $Proto, $JumpFlag, (Split-Path -Leaf $LdScript)) -ForegroundColor Cyan
& $Gcc @Cflags (Join-Path $JumperRoot 'main.c') `
    -T $LdScript -nostdlib -nostartfiles '-Wl,--gc-sections' `
    "-Wl,-Map=$(Join-Path $BuildDir 'jumper.map')" '-Wl,--no-warn-rwx-segments' `
    -lgcc -o $Elf
if ($LASTEXITCODE -ne 0) { throw "编译失败（exit $LASTEXITCODE）" }

& $Objcopy -O binary $Elf (Join-Path $BuildDir 'jumper.bin')
& $Size $Elf

$binLen = (Get-Item (Join-Path $BuildDir 'jumper.bin')).Length
Write-Host ("[jumper] jumper.bin = {0} bytes (Flash 形态预算 4 KB 的 {1:P1})" -f $binLen, ($binLen / 4KB))
if ($binLen -gt 4KB) {
    Write-Host "[jumper] WARN: 超过 4 KB 代码预算，正式版 S0(16 KB) 仍放得下，但验证签名的余量会被吃掉" -ForegroundColor Yellow
}
Write-Host "[jumper] ok -> $BuildDir\jumper.elf" -ForegroundColor Green
