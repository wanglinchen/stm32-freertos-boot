# 把 .bin 打包成 bootloader 可识别的升级包（128 B 头 + payload + HMAC-SHA256 签名）
#
#   .\scripts\pack.ps1                        # 默认：A 槽 app，取 runtime.bin
#   .\scripts\pack.ps1 -Slot b                # 默认：B 槽 app，取 runtime-b.bin
#   .\scripts\pack.ps1 -Target boot -Slot a -Ver 13   # boot 包（写副本 A）：取 build\boot-a.bin
#   .\scripts\pack.ps1 -Target boot -Slot b -Ver 13   # boot 包（写副本 B）：取 build\boot-b.bin
#   .\scripts\pack.ps1 -Bin <app.bin> -Slot b -Out D:\tmp\update.bin -Ver 2
#
# app 包的默认输出跟它的来源 bin 在一起（runtime\build\<档位>\objects\target\bin\），
# boot\build 里只放 boot 自己的产物：boot-{a,b,s0}.* 和 boot_update_{a,b}.bin。
#
# -Slot 决定默认输入/输出与烧录提示：A 槽镜像必须用链接在 0x08020000 的 bin，
# B 槽必须用链接在 0x08080000 的 bin。两个槽的镜像**不能互烧**——
# 向量表、字面池里全是绝对地址，烧错槽一定跑飞。脚本会读 bin 的复位向量做兜底校验。
#
# boot 包同理：副本 A 的 bin 链接在 0x08004080、副本 B 在 0x08010080，
# 收包时 boot 会验"Reset 落在目标副本自己区间内"，拿错副本的包当场被拒。
#
# 签名密钥不在本脚本里：mkupdate.py 直接从 boot\fml\fml_sign_key.h 取，
# 所以"固件密钥"和"打包密钥"永远是同一份，不会出现验签全灭。
param(
    [string]$Bin,
    [string]$Out,
    [ValidateSet('a', 'b')][string]$Slot = 'a',
    [ValidateSet('app', 'boot')][string]$Target = 'app',
    [int]$Ver = 1,
    [int]$BuildId = 0,
    [string]$ToCard              # 可选：打包后直接拷到 <盘符> 根目录并改成卡上要的名字
)
$ErrorActionPreference = 'Stop'

$BootRoot = Split-Path -Parent $PSScriptRoot
$Tool     = Join-Path $BootRoot 'scripts\mkupdate.py'
$Python   = (Get-Command python -ErrorAction SilentlyContinue).Source
if (-not $Python) { $Python = 'D:\ExPrograms\DevelopTool\Python314\python.exe' }
if (-not (Test-Path $Python)) { throw '找不到 python，请确认已安装或修改本脚本里的 $Python' }

# 槽基址 / 大小（与 boot/fml/fml_image.h 保持一致）
$SlotInfo = @{
    a = @{ Base = 0x08020000; Size = 0x60000; Bin = 'runtime.bin';   Out = 'update.bin' }
    b = @{ Base = 0x08080000; Size = 0x80000; Bin = 'runtime-b.bin'; Out = 'update-b.bin' }
}
$Info = $SlotInfo[$Slot]

if ($Target -eq 'boot') {
    # boot 副本：A 48 KB（S1-S3），B 64 KB（S4）。包名带副本字母，防止拿错。
    $BootCopy = @{
        a = @{ Base = 0x08004000; Size = 0xC000; Bin = 'boot-a.bin'; Out = 'boot_update_a.bin' }
        b = @{ Base = 0x08010000; Size = 0x10000; Bin = 'boot-b.bin'; Out = 'boot_update_b.bin' }
    }
    $Info = $BootCopy[$Slot]
    if (-not $Bin) {
        $Bin = Join-Path $BootRoot "build\$($Info.Bin)"
        if (-not (Test-Path $Bin)) { throw "默认输入不存在：$Bin（先跑 .\scripts\build.ps1 -Slot $Slot）" }
    }
}

if (-not $Bin) {
    $Bin = Join-Path $BootRoot "..\runtime\build\userdebug\objects\target\bin\$($Info.Bin)"
    if (-not (Test-Path $Bin)) {
        throw "默认输入不存在：$Bin（先跑 runtime\scripts\build.ps1 -Slot $Slot，或用 -Bin 指定）"
    }
}
$Bin = (Resolve-Path $Bin).Path

# 复位向量必须落在目标区内，拦下“A 槽 bin 打进 B 槽 / app 打进 boot 区”
$fs = [System.IO.File]::OpenRead($Bin)
try {
    $head = New-Object byte[] 8
    [void]$fs.Read($head, 0, 8)
} finally { $fs.Dispose() }
$sp    = [BitConverter]::ToUInt32($head, 0)
$reset = [BitConverter]::ToUInt32($head, 4)
$lo = $Info.Base + 0x80
$hi = $Info.Base + $Info.Size
$what = if ($Target -eq 'boot') { "boot 副本 $Slot" } else { "槽 $Slot" }
if ($reset -lt $lo -or $reset -ge $hi) {
    throw ("复位向量 0x{0:X8} 不在{1}（0x{2:X8}–0x{3:X8}）内，疑似打错目标的镜像" -f $reset, $what, $lo, $hi)
}
Write-Host ("[pack] {0}: reset=0x{1:X8} sp=0x{2:X8} 校验通过" -f $what, $reset, $sp) -ForegroundColor DarkGray

if (-not $Out) {
    if ($Target -eq 'boot') {
        # boot 自己的包留在 boot\build（那里只放 boot 的东西）
        New-Item -ItemType Directory -Force -Path (Join-Path $BootRoot 'build') | Out-Null
        $Out = Join-Path $BootRoot "build\$($Info.Out)"
    } else {
        # app 包是 runtime 的产物：和它的来源 bin 放在一起，不往 boot\build 里塞
        $AppPkgDir = Join-Path (Split-Path -Parent $BootRoot) 'runtime\build\userdebug\objects\target\bin'
        if (-not (Test-Path $AppPkgDir)) {
            throw "找不到 $AppPkgDir（先跑 runtime\scripts\build.ps1 -Slot $Slot，或用 -Out 指定输出）"
        }
        $Out = Join-Path $AppPkgDir $Info.Out
    }
}

# 硬约束：boot\build 只放 boot 自己的产物（boot-{a,b,s0}.* 与 boot_update_{a,b}.bin）。
# app 包哪怕用 -Out 显式指到这里也直接拒绝，免得 build 目录又混进非 boot 文件。
# 先把 -Out 解析成绝对路径，否则相对写法（build\update.bin）绕得过前缀判断。
$Out = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out)
$BootBuildDir = (Join-Path $BootRoot 'build').TrimEnd('\') + '\'
if ($Target -ne 'boot' -and $Out.StartsWith($BootBuildDir, [StringComparison]::OrdinalIgnoreCase)) {
    throw "拒绝把 app 包写进 boot\build（$Out）：那个目录只放 boot 自己的产物，请换 -Out"
}
if (-not $BuildId) { $BuildId = [int][DateTimeOffset]::UtcNow.ToUnixTimeSeconds() }

& $Python $Tool $Bin -o $Out --ver $Ver --build-id $BuildId --kind $Target
if ($LASTEXITCODE -ne 0) { throw '打包失败' }

Write-Host "[pack] 校验（含验签）:" -ForegroundColor Cyan
& $Python $Tool $Out --dump
if ($LASTEXITCODE -ne 0) { throw '打包结果自检失败' }

$CardName = if ($Target -eq 'boot') { 'BOOT.BIN' } else { 'RUNTIME.BIN' }
if ($Target -eq 'boot') {
    Write-Host "[pack] 输出 $Out（副本 $Slot）" -ForegroundColor Green
    Write-Host "[pack] 串口升级: .\scripts\ota-send.ps1 -Port COM5 -Target boot（写非活动副本）" -ForegroundColor Green
    Write-Host ("[pack] 卡上升级: 改名 {0} 拷到 FAT32 卡根目录，板上敲 sdupdate boot" -f $CardName) -ForegroundColor Green
    Write-Host "[pack]   板上会自动按包内 Reset 选副本；若它正好是当前运行的副本会被拒绝，那就换另一份（boot_update_a.bin / boot_update_b.bin）" -ForegroundColor DarkGray
} else {
    Write-Host "[pack] 输出 $Out ；写入槽 $Slot : .\scripts\flash.ps1 -Mode $Slot" -ForegroundColor Green
    Write-Host "[pack] 卡上文件名: $CardName（拷到 FAT32 卡根目录，板上敲 sdupdate $Slot）" -ForegroundColor Green
}

if ($ToCard) {
    $drive = $ToCard.TrimEnd('\')
    if ($drive -match '^[A-Za-z]:$') { $drive = $drive + '\' }
    if (-not (Test-Path -LiteralPath $drive)) { throw "找不到盘符：$ToCard（先确认卡已挂载，如 E:\）" }
    $dest = Join-Path $drive $CardName
    Copy-Item -LiteralPath $Out -Destination $dest -Force
    $n = (Get-Item -LiteralPath $dest).Length
    Write-Host ("[pack] 已拷到 {0}（{1} B）——拔卡插板，复位后敲 sd 确认" -f $dest, $n) -ForegroundColor Green
}
