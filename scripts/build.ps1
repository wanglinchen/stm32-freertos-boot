# 构建 bootloader（Windows / PowerShell，不依赖 make）
#
#   .\scripts\build.ps1
#
# 产物：build\boot.elf / boot.bin / boot.hex / boot.map
$ErrorActionPreference = 'Stop'

$BootRoot = Split-Path -Parent $PSScriptRoot
$BuildDir = Join-Path $BootRoot 'build'
$Toolchain = 'D:\ExPrograms\DevelopTool\gcc-arm\bin'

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

$Sources = @(
    'apl\boot_main.c'
    'bsl\bsl_board.c'
    'bsl\bsl_led.c'
    'bsl\bsl_time.c'
    'bsl\bsl_uart.c'
    'bsl\bsl_flash.c'
    'fml\fml_image.c'
    'fml\fml_loader.c'
    'fml\fml_jump.c'
    'project\startup_stm32f429xx.s'
) | ForEach-Object { Join-Path $BootRoot $_ }

$Cflags = @(
    '-mcpu=cortex-m4', '-mthumb', '-mfloat-abi=soft'
    '-std=c11', '-O2', '-g3', '-Wall', '-Wextra'
    '-ffunction-sections', '-fdata-sections'
    "-I$(Join-Path $BootRoot 'apl')"
    "-I$(Join-Path $BootRoot 'bsl')"
    "-I$(Join-Path $BootRoot 'fml')"
    "-I$(Join-Path $BootRoot 'project')"
)

$LdFlags = @(
    '-mcpu=cortex-m4', '-mthumb', '-mfloat-abi=soft'
    "-T$(Join-Path $BootRoot 'project\stm32f429_boot.ld')"
    '-nostartfiles', '-Wl,--gc-sections'
    "-Wl,-Map=$(Join-Path $BuildDir 'boot.map')"
    '-specs=nano.specs', '-specs=nosys.specs'
)

$Elf = Join-Path $BuildDir 'boot.elf'
Write-Host "[build] compiling $($Sources.Count) sources ..." -ForegroundColor Cyan
& $Gcc @Cflags @Sources @LdFlags -o $Elf
if ($LASTEXITCODE -ne 0) { throw "编译失败（exit $LASTEXITCODE）" }

& $Objcopy -O binary $Elf (Join-Path $BuildDir 'boot.bin')
& $Objcopy -O ihex   $Elf (Join-Path $BuildDir 'boot.hex')

& $Size $Elf
$binLen = (Get-Item (Join-Path $BuildDir 'boot.bin')).Length
Write-Host ("[build] boot.bin = {0} bytes (占用扇区 0-3 的 {1:P1})" -f $binLen, ($binLen / 64KB))
Write-Host "[build] ok -> $BuildDir\boot.elf" -ForegroundColor Green
