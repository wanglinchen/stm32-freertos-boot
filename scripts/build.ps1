# 构建 bootloader（Windows / PowerShell，不依赖 make）
#
#   .\scripts\build.ps1              默认升级口 USART1（PA9/PA10）
#   .\scripts\build.ps1 -Uart 3      升级口切到 USART3（PC10/PC11，与板上 SDIO 复用）
#
# 产物：build\boot.elf / boot.bin / boot.hex / boot.map
param(
    [ValidateSet('1', '3')]
    [string]$Uart = '1'
)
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
    'apl\boot_ind.c'
    'apl\boot_log.c'
    'apl\boot_update.c'
    'apl\boot_recovery.c'
    'bsl\bsl_board.c'
    'bsl\bsl_led.c'
    'bsl\bsl_time.c'
    'bsl\bsl_uart.c'
    'bsl\bsl_flash.c'
    'bsl\bsl_buzzer.c'
    'bsl\bsl_reset.c'
    'bsl\bsl_wdt.c'
    'bsl\bsl_eeprom.c'
    'bsl\bsl_pvd.c'
    'bsl\bsl_sd.c'
    'bsl\bsl_usb.c'
    'apl\boot_cli.c'
    'fml\fml_panic.c'
    'fml\fml_image.c'
    'fml\fml_meta.c'
    'fml\fml_ota.c'
    'fml\fml_ymodem.c'
    'fml\fml_jump.c'
    'fml\fml_sha256.c'
    'fml\fml_sign.c'
    'fml\fml_floor.c'
    'fml\fml_bootota.c'
    'fml\fml_sdupdate.c'
    'fml\fml_fat32.c'
    'project\startup_stm32f429xx.s'
) | ForEach-Object { Join-Path $BootRoot $_ }

$Cflags = @(
    '-mcpu=cortex-m4', '-mthumb', '-mfloat-abi=soft'
    '-std=c11', '-Os', '-g3', '-Wall', '-Wextra'
    '-ffunction-sections', '-fdata-sections'
    "-DBSL_LOG_UART=$Uart"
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
    # .ramfunc 的 VMA 在 RAM、LMA 在 Flash，RWX 段是这套做法的正常结果
    '-Wl,--no-warn-rwx-segments'
)

$Elf = Join-Path $BuildDir 'boot.elf'
Write-Host "[build] compiling $($Sources.Count) sources ..." -ForegroundColor Cyan
& $Gcc @Cflags @Sources @LdFlags -o $Elf
if ($LASTEXITCODE -ne 0) { throw "编译失败（exit $LASTEXITCODE）" }

& $Objcopy -O binary $Elf (Join-Path $BuildDir 'boot.bin')
& $Objcopy -O ihex   $Elf (Join-Path $BuildDir 'boot.hex')

& $Size $Elf
$binLen = (Get-Item (Join-Path $BuildDir 'boot.bin')).Length
Write-Host ("[build] boot.bin = {0} bytes (运行区 S0-S3 64 KB 的 {1:P1}, uart=USART{2})" -f $binLen, ($binLen / 64KB), $Uart)
if ($binLen -gt 64KB) {
    Write-Host "[build] ERROR: boot.bin 超过运行区 64 KB，自更新搬运会截断" -ForegroundColor Red
    throw "boot image too large for run area"
}
Write-Host "[build] ok -> $BuildDir\boot.elf" -ForegroundColor Green
