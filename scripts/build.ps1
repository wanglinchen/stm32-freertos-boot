# 构建 bootloader（Windows / PowerShell，不依赖 make）
#
#   .\scripts\build.ps1
#
# 串口分工是固定的，没有编译开关（见 bsl/bsl_board.h "串口分工"）：
#   USART1 PA9/PA10   控制台/日志，只出日志、只收命令，不搬升级数据
#   USART3 PC10/PC11  升级数据口，YMODEM 整包 / SD 预置包走这里
#
# 产物：build\boot.elf / boot.bin / boot.hex / boot.map
param()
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
Write-Host ("[build] boot.bin = {0} bytes (运行区 S0-S3 64 KB 的 {1:P1}, log=USART1 up=USART3)" -f $binLen, ($binLen / 64KB))
if ($binLen -gt 64KB) {
    Write-Host "[build] ERROR: boot.bin 超过运行区 64 KB，自更新搬运会截断" -ForegroundColor Red
    throw "boot image too large for run area"
}
Write-Host "[build] ok -> $BuildDir\boot.elf" -ForegroundColor Green

# 升级包与 boot.bin 的一致性检查（两种失败各有不同的后果）：
#   1) 包头声明的 size/crc 与当前 boot.bin 不同 → 包是上一轮打的"过期包"，
#      拷到卡上/串口发出去就会刷进旧固件（而且版本号可能还更高）；
#   2) 包头声明的 crc 与包内 payload 实测不符 → 包文件本身坏了/被改过。
function Get-Crc32([byte[]]$Bytes) {
    $tbl = New-Object 'uint32[]' 256
    for ($i = 0; $i -lt 256; $i++) {
        [uint32]$c = [uint32]$i
        for ($k = 0; $k -lt 8; $k++) {
            if ($c -band 1) { $c = [uint32]([int64]3988292384 -bxor ([int64]$c -shr 1)) }
            else { $c = [uint32]([int64]$c -shr 1) }
        }
        $tbl[$i] = $c
    }
    [int64]$acc = 4294967295
    foreach ($by in $Bytes) {
        $acc = [int64]$tbl[[int](($acc -bxor $by) -band 0xFF)] -bxor ([int64]$acc -shr 8)
    }
    return [uint32]([int64]$acc -bxor 4294967295)
}

$Pkg = Join-Path $BuildDir 'boot_update.bin'
if (Test-Path $Pkg) {
    $pb = [IO.File]::ReadAllBytes($Pkg)
    if ($pb.Length -gt 128) {
        $pkgSize = [BitConverter]::ToUInt32($pb, 8)
        $pkgCrc = [BitConverter]::ToUInt32($pb, 12)
        $pkgVer = [BitConverter]::ToUInt16($pb, 6)
        $binCrc = Get-Crc32 ([IO.File]::ReadAllBytes((Join-Path $BuildDir 'boot.bin')))
        $plCrc = Get-Crc32 ($pb[128..($pb.Length - 1)])

        if ($pkgCrc -ne $plCrc) {
            Write-Host ("[build] ERROR: build\boot_update.bin 自身损坏" ) -ForegroundColor Red
            Write-Host ("        包头 crc=0x{0:X8}，payload 实测 0x{1:X8}（重打：.\scripts\pack.ps1 -Target boot）" -f $pkgCrc, $plCrc) -ForegroundColor Red
        }
        elseif (($pkgSize -ne $binLen) -or ($pkgCrc -ne $binCrc)) {
            Write-Host ("[build] WARN: build\boot_update.bin 已过期" ) -ForegroundColor Yellow
            Write-Host ("        包内 v{0} size={1} crc=0x{2:X8}，当前 boot.bin size={3} crc=0x{4:X8}" -f `
                    $pkgVer, $pkgSize, $pkgCrc, $binLen, $binCrc) -ForegroundColor Yellow
            Write-Host ("        要出卡上的 BOOT.BIN 就重打：.\scripts\pack.ps1 -Target boot -Ver <n>" ) -ForegroundColor Yellow
        }
        else {
            Write-Host ("[build] 升级包与 boot.bin 一致（v{0}, crc=0x{1:X8}）" -f $pkgVer, $pkgCrc) -ForegroundColor DarkGray
        }
    }
}