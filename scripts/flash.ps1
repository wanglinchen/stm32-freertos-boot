# 用 OpenOCD + CMSIS-DAP 烧录 bootloader / 升级包
#
#   .\scripts\flash.ps1 -Mode all      # 全片擦除 -> 烧 boot -> 烧升级包到 B 槽 -> 复位运行
#   .\scripts\flash.ps1 -Mode boot     # 只烧 bootloader
#   .\scripts\flash.ps1 -Mode a        # 只把升级包写到 A 槽（0x08020000），不擦 boot
#   .\scripts\flash.ps1 -Mode b        # 只把升级包写到 B 槽（0x08080000）
#   .\scripts\flash.ps1 -Mode all -DryRun   # 只打印将要执行的 OpenOCD 命令
#   .\scripts\flash.ps1 -Mode boot -FromPackage
#                                          # 不吃裸 boot.bin，改吃 build\boot_update.bin：
#                                          # 先验头（magic/size/crc/签名），再剥掉 128 B
#                                          # 写到 out\tmp，烧写前就把坏包挡掉
#
# 地址约定（REQ-OTA-001，见 docs\reqs\ota-upgrade\ota-upgrade.md）：
#   boot -> 0x08000000（扇区 0-3，64 KB 运行区；扇区 4 是自更新暂存区，不在此烧）
#   A    -> 0x08020000（扇区 5-7，384 KB）  升级包 = 128 B 头 + runtime.bin
#   B    -> 0x08080000（扇区 8-11，512 KB） 升级包 = 128 B 头 + runtime-b.bin
#
# 单槽时代的 staging（0x080E0000）已被 B 槽占用，不再有"先烧暂存区再搬运"。
param(
    [ValidateSet('all', 'boot', 'a', 'b')][string]$Mode = 'all',
    [string]$BootElf,
    [string]$UpdateBin,
    [string]$BootPkg,
    [switch]$FromPackage,      # boot 部分改从升级包剥头烧写（默认仍烧裸 boot.bin）
    [switch]$DryRun
)
$ErrorActionPreference = 'Stop'

$BootRoot = Split-Path -Parent $PSScriptRoot
$OpenOcd  = 'D:\ExPrograms\DevelopTool\Openocd\bin\openocd.exe'
$OcdBase  = 'D:\ExPrograms\DevelopTool\Openocd\openocd\scripts'

# 槽基址 / 大小（与 boot/fml/fml_image.h 一致）
$SlotInfo = @{
    a = @{ Base = 0x08020000; Size = 0x60000; Pkg = 'update.bin' }
    b = @{ Base = 0x08080000; Size = 0x80000; Pkg = 'update-b.bin' }
}

# 绑运行区要用裸 boot.bin，不能给 boot.elf：OpenOCD 解析 ELF 段时会把文件偏移
# 当成地址（报 no flash bank found for address 0x10000000，随后 Verify Failed），
# 实机第一次烧写就是这么失败的。boot.bin 就是运行区 S0-S3 的原始镜像。
if (-not $BootElf) { $BootElf = Join-Path $BootRoot 'build\boot.bin' }

# -FromPackage：不吃裸 boot.bin，改吃升级包，剥掉 128 B 头再烧。
# 好处是烧写前就把 magic/size/CRC32/HMAC 签名全验一遍——裸 bin 直烧没有这个能力；
# 代价是多一次临时文件落地（out\tmp），所以救砖默认仍走裸 bin。
if ($FromPackage -and ($Mode -in @('boot', 'all'))) {
    if (-not $BootPkg) { $BootPkg = Join-Path $BootRoot 'build\boot_update.bin' }
    if (-not (Test-Path $BootPkg)) { throw "找不到 $BootPkg，先跑 .\scripts\pack.ps1 -Target boot" }

    $Python = (Get-Command python -ErrorAction SilentlyContinue).Source
    if (-not $Python) { $Python = 'D:\ExPrograms\DevelopTool\Python314\python.exe' }
    Write-Host "[flash] 校验升级包 $BootPkg" -ForegroundColor Cyan
    & $Python (Join-Path $BootRoot 'tools\mkupdate.py') $BootPkg --dump
    if ($LASTEXITCODE -ne 0) { throw '升级包自检失败（头/CRC/签名不对），拒绝烧写' }

    $pb = [IO.File]::ReadAllBytes($BootPkg)
    if ($pb.Length -le 128) { throw "$BootPkg 只有 $($pb.Length) B，不是整包" }
    $plSize = [BitConverter]::ToUInt32($pb, 8)
    if (([int64]128 + $plSize) -ne $pb.Length) {
        throw ("包头 size={0} 与文件长度 {1} 不符（包被截断或多出尾巴）" -f $plSize, $pb.Length)
    }
    $plReset = [BitConverter]::ToUInt32($pb, 0x84)
    if (($plReset -lt 0x08000000) -or ($plReset -ge 0x08010000)) {
        throw ("payload 复位向量 0x{0:X8} 不在运行区 0x08000000-0x0800FFFF 内" -f $plReset)
    }
    if ($plSize -gt 64KB) { throw ("payload {0} B 超过 64 KB 运行区" -f $plSize) }

    $tmpDir = Join-Path (Split-Path -Parent $BootRoot) 'out\tmp'
    New-Item -ItemType Directory -Force -Path $tmpDir | Out-Null
    $payload = Join-Path $tmpDir 'boot_payload.bin'
    $fs = [IO.File]::Create($payload)
    try { $fs.Write($pb, 128, [int]$plSize) } finally { $fs.Dispose() }
    Write-Host ("[flash] 剥头 -> {0}（{1} B，v{2}，crc=0x{3:X8}）" -f $payload, $plSize,
        [BitConverter]::ToUInt16($pb, 6), [BitConverter]::ToUInt32($pb, 12)) -ForegroundColor DarkGray
    $BootElf = $payload
}

# 每个模式只接受链接在该槽的包：A 槽用 runtime.bin 打的 update.bin，
# B 槽（含 all，因为 all 写 B 槽）用 runtime-b.bin 打的 update-b.bin。
if (-not $PSBoundParameters.ContainsKey('UpdateBin')) {
    $wanted = if ($Mode -eq 'a') { $SlotInfo['a'].Pkg } else { $SlotInfo['b'].Pkg }
    $UpdateBin = Join-Path $BootRoot "build\$wanted"
}

if ($Mode -in @('all', 'boot') -and -not (Test-Path $BootElf)) {
    throw "找不到 $BootElf，先运行 .\scripts\build.ps1"
}
if ($Mode -ne 'boot' -and -not (Test-Path $UpdateBin)) {
    throw "找不到 $UpdateBin，先用 .\scripts\pack.ps1 -Bin <app.bin> [-Slot a|b] 打包"
}
if (-not (Test-Path $OpenOcd)) { throw "找不到 OpenOCD: $OpenOcd" }

# 包内复位向量（头 128 B 之后第 2 个字）必须落在目标槽内，拦下“A 包写进 B 槽”
function Assert-PackageSlot([string]$Pkg, [string]$Slot) {
    $info = $SlotInfo[$Slot]
    $fs = [System.IO.File]::OpenRead($Pkg)
    try {
        $fs.Position = 0x84
        $buf = New-Object byte[] 4
        [void]$fs.Read($buf, 0, 4)
    } finally { $fs.Dispose() }
    $reset = [BitConverter]::ToUInt32($buf, 0)
    $lo = $info.Base + 0x80
    $hi = $info.Base + $info.Size
    if ($reset -lt $lo -or $reset -ge $hi) {
        throw ("$Pkg 的复位向量 0x{0:X8} 不在槽 {1}（0x{2:X8}–0x{3:X8}）内，疑似拿错槽的包" -f $reset, $Slot, $lo, $hi)
    }
}
if ($Mode -eq 'a') { Assert-PackageSlot $UpdateBin 'a' }
if ($Mode -eq 'b') { Assert-PackageSlot $UpdateBin 'b' }
if ($Mode -eq 'all') { Assert-PackageSlot $UpdateBin 'b' }

$lines = @()
switch ($Mode) {
    'boot' {
        $lines += "program {$BootElf} 0x08000000 verify"
        $lines += 'reset run'
    }
    { $_ -in @('a', 'b') } {
        $addr = '0x{0:X8}' -f $SlotInfo[$Mode].Base
        $lines += "program {$UpdateBin} $addr verify"
        $lines += 'reset run'
    }
    'all' {
        $lines += 'reset halt'
        $lines += 'stm32f4x mass_erase 0'
        $lines += "program {$BootElf} 0x08000000 verify"
        $addr = '0x{0:X8}' -f $SlotInfo['b'].Base
        $lines += "program {$UpdateBin} $addr verify"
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
