# 用 OpenOCD + CMSIS-DAP 烧录 bootloader / 升级包
#
#   .\scripts\flash.ps1 -Mode all      # 全片擦除 -> 烧 boot -> 烧升级包 -> 复位运行
#   .\scripts\flash.ps1 -Mode boot     # 只烧 bootloader
#   .\scripts\flash.ps1 -Mode update   # 只烧 staging 区升级包（不擦 app 区）
#   .\scripts\flash.ps1 -Mode all -DryRun   # 只打印将要执行的 OpenOCD 命令
#
# 地址约定（见 docs\bootloader.md）：
#   boot    -> 0x08000000（扇区 0-3）
#   staging -> 0x080E0000（扇区 11）
param(
    [ValidateSet('all', 'boot', 'update')][string]$Mode = 'all',
    [string]$BootElf,
    [string]$UpdateBin,
    [switch]$DryRun
)
$ErrorActionPreference = 'Stop'

$BootRoot = Split-Path -Parent $PSScriptRoot
$OpenOcd  = 'D:\ExPrograms\DevelopTool\Openocd\bin\openocd.exe'
$OcdBase  = 'D:\ExPrograms\DevelopTool\Openocd\openocd\scripts'

if (-not $BootElf)   { $BootElf   = Join-Path $BootRoot 'build\boot.elf' }
if (-not $UpdateBin) { $UpdateBin = Join-Path $BootRoot 'build\update.bin' }

if ($Mode -in @('all', 'boot') -and -not (Test-Path $BootElf)) {
    throw "找不到 $BootElf，先运行 .\scripts\build.ps1"
}
if ($Mode -in @('all', 'update') -and -not (Test-Path $UpdateBin)) {
    throw "找不到 $UpdateBin，先用 .\scripts\pack.ps1 -Bin <app.bin> 打包"
}
if (-not (Test-Path $OpenOcd)) { throw "找不到 OpenOCD: $OpenOcd" }

$lines = @()
switch ($Mode) {
    'boot' {
        $lines += "program {$BootElf} 0x08000000 verify"
        $lines += 'reset run'
    }
    'update' {
        # 只写 staging 扇区；boot 下次启动时才会搬到 app 区
        $lines += "program {$UpdateBin} 0x080E0000 verify"
        $lines += 'reset run'
    }
    'all' {
        $lines += 'reset halt'
        $lines += 'stm32f4x mass_erase 0'
        $lines += "program {$BootElf} 0x08000000 verify"
        $lines += "program {$UpdateBin} 0x080E0000 verify"
        $lines += 'reset run'
    }
}

$ocdArgs = @(
    '-s', $OcdBase
    '-f', 'interface/cmsis-dap.cfg'
    '-f', 'target/stm32f4x.cfg'
    '-c', 'init'
) + ($lines | ForEach-Object { @('-c', $_) }) + @('-c', 'shutdown')

if ($DryRun) {
    Write-Host 'OpenOCD 命令：' -ForegroundColor Cyan
    Write-Host ("& `"$OpenOcd`" " + ($ocdArgs -join ' '))
    return
}

Write-Host "[flash] mode=$Mode" -ForegroundColor Cyan
& $OpenOcd @ocdArgs
if ($LASTEXITCODE -ne 0) {
    throw "烧录失败（exit $LASTEXITCODE）。常见原因：板子未上电、SWDIO/SWCLK/GND 未接、芯片被复位拉住。"
}
Write-Host '[flash] ok' -ForegroundColor Green
