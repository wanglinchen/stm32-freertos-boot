# 用 OpenOCD + CMSIS-DAP 烧录跳板 / boot 副本 / app 升级包
#
# v1.12 起 Flash 头部是"跳板 + boot 双副本"，不再有 64 KB 单运行区：
#   S0     0x08000000  16 KB  跳板（永不擦，两个 boot 副本都坏时靠它出手）
#   S1-S3  0x08004000  48 KB  boot 副本 A（前 128 B 是镜像头，payload 从 +0x80 起）
#   S4     0x08010000  64 KB  boot 副本 B（同上）
#   S5-S7  0x08020000 384 KB  app 槽 A
#   S8-S11 0x08080000 512 KB  app 槽 B
#
#   .\scripts\flash.ps1 -Mode migrate  # v1.11 -> v1.12 一次性迁移（需 A、B 两份 boot 包）
#   .\scripts\flash.ps1 -Mode jumper   # 只烧跳板（S0）。跳板一旦烧上，旧布局 boot 就没了
#   .\scripts\flash.ps1 -Mode boota    # 只烧 boot 副本 A（整包，含 128 B 头）
#   .\scripts\flash.ps1 -Mode bootb    # 只烧 boot 副本 B（整包）
#   .\scripts\flash.ps1 -Mode all      # 全片擦除 -> 跳板 -> 副本 A -> app 包到 B 槽
#   .\scripts\flash.ps1 -Mode a|b      # 只把 app 升级包写到对应槽
#   .\scripts\flash.ps1 -Mode all -DryRun
#
# -Mode boot 已被拒绝：新 boot.bin 链接在 0x08004080，烧到 0x08000000 会整体错位 128 B。
#
# boot 副本一律烧"整包"（128 B 头 + payload），不剥头：
# 副本区间本身就是 [头][payload] 结构，剥头写进去等于把 payload 前移 128 B。
param(
    [ValidateSet('all', 'migrate', 'jumper', 'boota', 'bootb', 'boot', 'a', 'b')][string]$Mode = 'all',
    [string]$JumperBin,
    [string]$BootPkg,
    [string]$UpdateBin,
    [switch]$DryRun
)
$ErrorActionPreference = 'Stop'

$BootRoot = Split-Path -Parent $PSScriptRoot
$OpenOcd  = 'D:\ExPrograms\DevelopTool\Openocd\bin\openocd.exe'
$OcdBase  = 'D:\ExPrograms\DevelopTool\Openocd\openocd\scripts'

# 与 boot/fml/fml_image.h 严格一致（check_parity.py 会核对头文件，这里只做烧写护栏）
$BootCopy = @{
    jumper = @{ Base = 0x08000000; Size = 0x4000;  VecLo = 0x08000000; VecHi = 0x08004000; Name = '跳板 S0' }
    boota  = @{ Base = 0x08004000; Size = 0xC000;  VecLo = 0x08004080; VecHi = 0x08010000; Name = 'boot A S1-S3' }
    bootb  = @{ Base = 0x08010000; Size = 0x10000; VecLo = 0x08010080; VecHi = 0x08020000; Name = 'boot B S4' }
}
$SlotInfo = @{
    a = @{ Base = 0x08020000; Size = 0x60000; Pkg = 'update.bin' }
    b = @{ Base = 0x08080000; Size = 0x80000; Pkg = 'update-b.bin' }
}

if ($Mode -eq 'boot') {
    throw ("-Mode boot 已废弃：boot.bin 现在链接在 0x08004080，烧到 0x08000000 会整体错位 128 B。" +
           "只烧副本用 -Mode boota / bootb，首次迁移用 -Mode migrate。")
}

if (-not $JumperBin) { $JumperBin = Join-Path $BootRoot 'build\boot-s0.bin' }
# 副本 A 的包叫 boot_update_a.bin、副本 B 的叫 boot_update_b.bin（pack.ps1 -Slot a|b）。
if (-not $BootPkg) {
    $bootLeaf = if ($Mode -eq 'bootb') { 'boot_update_b.bin' } else { 'boot_update_a.bin' }
    $BootPkg  = Join-Path $BootRoot "build\$bootLeaf"
}
$BootPkgB = Join-Path $BootRoot 'build\boot_update_b.bin'

# 每个模式只接受链接在该槽的包：A 槽用 runtime.bin 打的 update.bin，
# B 槽（含 all，因为 all 写 B 槽）用 runtime-b.bin 打的 update-b.bin。
if (-not $PSBoundParameters.ContainsKey('UpdateBin')) {
    $wanted = if ($Mode -eq 'a') { $SlotInfo['a'].Pkg } else { $SlotInfo['b'].Pkg }
    # app 包跟它的来源 bin 一起放在 runtime 的 build 里；boot\build 只放 boot 自己的产物
    $UpdateBin = Join-Path (Split-Path -Parent $BootRoot) "runtime\build\userdebug\objects\target\bin\$wanted"
}

if (-not (Test-Path $OpenOcd)) { throw "找不到 OpenOCD: $OpenOcd" }

# ---- 校验：烧写前把错包挡掉，擦除不可逆 ----
function Assert-BootCopy([string]$Path) {
    if (-not (Test-Path $Path)) { throw "找不到 $Path，先跑 .\scripts\build.ps1" }
    $b = [IO.File]::ReadAllBytes($Path)
    if ($b.Length -le 128) { throw "$Path 只有 $($b.Length) B，不是整包（副本必须带头）" }
    $magic = [BitConverter]::ToUInt32($b, 0)
    if ($magic -ne 0x544F4F42) { throw ("$Path magic=0x{0:X8} 不是 0x544F4F42，不是 boot 包" -f $magic) }
    $plSize = [BitConverter]::ToUInt32($b, 8)
    if (([int64]128 + $plSize) -ne $b.Length) {
        throw ("包头 size={0} 与文件长度 {1} 不符（截断或多出尾巴）" -f $plSize, $b.Length)
    }
    $reset = [BitConverter]::ToUInt32($b, 0x84)
    foreach ($k in @('boota', 'bootb')) {
        $c = $BootCopy[$k]
        if (($reset -ge $c.VecLo) -and ($reset -lt $c.VecHi)) { return $k }
    }
    throw ("payload 复位向量 0x{0:X8} 不落在任何 boot 副本内（A 0x08004080-0x0800FFFF / B 0x08010080-0x0801FFFF）" -f $reset)
}

function Assert-Jumper([string]$Path) {
    if (-not (Test-Path $Path)) { throw "找不到 $Path，先跑 .\scripts\build.ps1 -Slot s0" }
    $b = [IO.File]::ReadAllBytes($Path)
    if ($b.Length -gt $BootCopy['jumper'].Size) {
        throw ("跳板 {0} B 超过 S0 的 {1} B" -f $b.Length, $BootCopy['jumper'].Size)
    }
    $msp   = [BitConverter]::ToUInt32($b, 0)
    $reset = [BitConverter]::ToUInt32($b, 4)
    if (($msp -lt 0x20000000) -or ($msp -gt 0x20020000)) {
        throw ("跳板 MSP 0x{0:X8} 不在 SRAM 内。这多半是原型形态（jumper-ram.bin 改名成 boot-s0.bin 了），" +
               "跑 .\scripts\build.ps1 -Slot s0 重新生成带向量表的正式版" -f $msp)
    }
    if (($reset -lt 0x08000000) -or ($reset -ge 0x08004000)) {
        throw ("跳板 Reset 0x{0:X8} 不在 S0 内（必须链接在 0x08000000）" -f $reset)
    }
}

# 包内复位向量（头 128 B 之后第 2 个字）必须落在目标槽内，拦下"A 包写进 B 槽"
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

$needJumper  = $Mode -in @('all', 'migrate', 'jumper')
$needBootPkg = $Mode -in @('all', 'migrate', 'boota', 'bootb')
$needAppPkg  = $Mode -in @('all', 'a', 'b')

if ($needJumper)  { Assert-Jumper $JumperBin }
$pkgCopy = $null
if ($needBootPkg) {
    if (-not (Test-Path $BootPkg)) { throw "找不到 $BootPkg，先跑 .\scripts\pack.ps1 -Target boot -Slot a|b" }
    $pkgCopy = Assert-BootCopy $BootPkg
    if ($Mode -eq 'boota' -and $pkgCopy -ne 'boota') {
        throw "$BootPkg 里是 $pkgCopy 的镜像，不能烧进副本 A"
    }
    if ($Mode -eq 'bootb' -and $pkgCopy -ne 'bootb') {
        throw "$BootPkg 里是 $pkgCopy 的镜像，不能烧进副本 B"
    }
    if ($Mode -eq 'migrate') {
        if ($pkgCopy -ne 'boota') { throw "$BootPkg 里是 $pkgCopy 的镜像，-Mode migrate 的 $BootPkg 必须是副本 A 包" }
        if (-not (Test-Path $BootPkgB)) {
            throw ("迁移要两份 boot 包（先写 B 保证中途掉电还有能跑的副本）：" +
                   "缺 $BootPkgB，跑 .\scripts\pack.ps1 -Target boot -Slot b")
        }
        if ((Assert-BootCopy $BootPkgB) -ne 'bootb') { throw "$BootPkgB 里不是副本 B 的镜像" }
    }
}
if ($needAppPkg) {
    if (-not (Test-Path $UpdateBin)) {
        throw "找不到 $UpdateBin，先用 .\scripts\pack.ps1 -Bin <app.bin> [-Slot a|b] 打包"
    }
    if ($Mode -eq 'a')   { Assert-PackageSlot $UpdateBin 'a' }
    if ($Mode -eq 'b')   { Assert-PackageSlot $UpdateBin 'b' }
    if ($Mode -eq 'all') { Assert-PackageSlot $UpdateBin 'b' }
}

$aAddr = '0x{0:X8}' -f $SlotInfo['a'].Base
$bAddr = '0x{0:X8}' -f $SlotInfo['b'].Base
$jAddr = '0x{0:X8}' -f $BootCopy['jumper'].Base
# 注意：下面拼 OpenOCD 命令时不能写成 ("program {$Pkg} 0x{0:X8} ..." -f ...)，
# 因为 $Pkg 展开出的 {D:\...} 会被 -f 当成占位符。地址先各自算成字符串，再插值。
$bootAAddr = '0x{0:X8}' -f $BootCopy['boota'].Base
$bootBAddr = '0x{0:X8}' -f $BootCopy['bootb'].Base

$lines = @()
switch ($Mode) {
    'jumper' {
        $lines += "program {$JumperBin} $jAddr verify"
        $lines += 'reset run'
    }
    'boota' {
        $lines += "program {$BootPkg} $bootAAddr verify"
        $lines += 'reset run'
    }
    'bootb' {
        $lines += "program {$BootPkg} $bootBAddr verify"
        $lines += 'reset run'
    }
    { $_ -in @('a', 'b') } {
        $addr = '0x{0:X8}' -f $SlotInfo[$Mode].Base
        $lines += "program {$UpdateBin} $addr verify"
        $lines += 'reset run'
    }
    # 迁移：不动 app 槽，也不 mass_erase。顺序 B -> 跳板 -> A，每一步掉电都还有能跑的东西：
    #   1) 写副本 B（S4）：旧布局里 S4 是空闲暂存区，写它不影响正在跑的旧 boot；
    #   2) 写跳板（S0）：这一刻旧 boot 没了，但 S4 里已有整份副本 B，跳板会选中它；
    #   3) 写副本 A（S1-S3）：就算写一半掉电，跳板校验 A 失败会退回 B。
    # 反过来"先写 A 后写跳板"最危险：写 A 已经把旧 boot 的 S1-S3 盖了，此时掉电，
    # S0 还是旧 boot 的头、身体却烂了 —— 直接砖，只能 SWD。
    'migrate' {
        $lines += 'reset halt'
        $lines += "program {$BootPkgB} $bootBAddr verify"
        $lines += "program {$JumperBin} $jAddr verify"
        $lines += "program {$BootPkg} $bootAAddr verify"
        $lines += 'reset run'
    }
    'all' {
        $lines += 'reset halt'
        $lines += 'stm32f4x mass_erase 0'
        $lines += "program {$JumperBin} $jAddr verify"
        $lines += "program {$BootPkg} $bootAAddr verify"
        $lines += "program {$UpdateBin} $bAddr verify"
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
