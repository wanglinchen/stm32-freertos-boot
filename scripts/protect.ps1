# boot 区写保护（WRP）管理：查询 / 启用 / 解除 S0-S4 的写保护
#
#   .\scripts\protect.ps1                 # 查询当前状态（默认，不改任何东西）
#   .\scripts\protect.ps1 -Action enable  # 量产前执行：保护 S0-S4（boot 运行区 64 KB + 暂存区 64 KB）
#   .\scripts\protect.ps1 -Action run     # 只保护 S0-S3（boot 运行区 64 KB），放开 S4 暂存区
#   .\scripts\protect.ps1 -Action disable # 开发期要重烧 boot 时先解除
#   .\scripts\protect.ps1 -Action run -DryRun   # 只打印将要执行的动作
#
# 为什么要它：
#   app 跑飞误调 FLASH 擦除时，第一个能被毁掉的就是 boot 自己 —— 那时只能接 SWD。
#   给 S0-S4 加写保护后，这类误操作会得到 WRPERR 而无效，板子仍然可启动。
#
# 为什么还需要 -Action run（只保护运行区）：
#   boot 自身 OTA 要先把新包写进暂存区 S4，再搬到运行区 S0-S3。
#   如果 S0-S4 全保护，暂存区写不进去，boot 自更新直接不可用。
#   -Action run 只锁 S0-S3：app 仍然无法破坏正在运行的 boot，
#   而升级通道保持可用。代价是 S4 可以被误写，但那里只是暂存区。
#
# 重要前提与副作用：
#   1) 启用保护后，**全片擦除（flash.ps1 -Mode all）会失败**（WRPERR）。
#      要重烧 boot，必须先 `-Action disable`，烧完再 `-Action enable`/`run`。
#   2) WRP 只防"固件自己误擦"，**不防 SWD 调试器**（有 SWD 就能改选项字节）。
#      真正的资产保护是读保护（RDP level 1），见 provision.ps1。
#   3) 脚本会先查 RDP：不是 level 0 就直接中止，避免把调试口锁死。
param(
    [ValidateSet('query', 'enable', 'run', 'stage', 'disable')][string]$Action = 'query',
    [switch]$DryRun
)
$ErrorActionPreference = 'Stop'

$BootRoot = Split-Path -Parent $PSScriptRoot
$OpenOcd  = 'D:\ExPrograms\DevelopTool\Openocd\bin\openocd.exe'
$OcdBase  = 'D:\ExPrograms\DevelopTool\Openocd\openocd\scripts'
$BuildDir = Join-Path $BootRoot 'build'
$TclPath  = Join-Path $BuildDir 'protect.tcl'

# nWRP 位：清 0 = 该扇区写保护。bit16..19 = S0..S3（运行区 64 KB），bit20 = S4（暂存区）。
$mask = switch ($Action) {
    'enable'  { '0xFFE0FFFF' }   # 清 bit16..20 -> S0-S4 全保护
    'run'     { '0xFFF0FFFF' }   # 清 bit16..19 -> 只保护运行区 S0-S3
    'stage'   { '0xFFEFFFFF' }   # 清 bit20    -> 只保护暂存区 S4
    'disable' { '0x001F0000' }   # 置 bit16..20 = 1 -> 全解除
    default   { '' }
}

$head = @'
init
proc rd32 {addr} {
    lassign [split [mdw $addr] " "] _ hexv
    return [expr {"0x$hexv"}]
}
set optcr [rd32 0x40023C14]
set rdp   [expr {($optcr >> 8) & 0xFF}]
set nwrp  [expr {($optcr >> 16) & 0xFFF}]
echo [format "OPTCR      = 0x%08X" $optcr]
echo [format "RDP        = 0x%02X  (%s)" $rdp [expr {$rdp == 0xAA ? "level 0, 调试口可用" : "level>=1, 调试口受限"}]]
echo [format "nWRP\[4:0\]  = 0x%X   (运行区 S0-S3 %s, 暂存区 S4 %s)" [expr {$nwrp & 0x1F}] [expr {($nwrp & 0xF) == 0 ? "已保护" : "可写"}] [expr {($nwrp & 0x10) == 0 ? "已保护" : "可写"}]]
'@

if ($Action -eq 'query') {
    $body = "shutdown`n"
}
else {
    $body = @"
reset halt
if {`$rdp != 0xAA} {
    echo "ABORT: RDP 不是 level 0，拒绝修改选项字节（会把调试口锁死）"
    shutdown
    return
}
set new [expr {`$optcr & $mask}]
if {`$new == `$optcr} {
    echo "already in requested state, nothing to do"
    reset
    shutdown
    return
}
mww 0x40023C0C 0xF3
mww 0x40023C08 0x08192A3B
mww 0x40023C08 0x4C5D6E7F
echo [format "write OPTCR = 0x%08X" `$new]
mww 0x40023C14 `$new
mww 0x40023C14 [expr {`$new | 0x2}]
sleep 500
set after [rd32 0x40023C14]
echo [format "result OPTCR = 0x%08X  (nWRP\[4:0\]=0x%X)" `$after [expr {(`$after >> 16) & 0x1F}]]
reset
shutdown
"@
}

if (-not (Test-Path $OpenOcd)) { throw "找不到 OpenOCD: $OpenOcd" }
if (-not (Test-Path $BuildDir)) { New-Item -ItemType Directory -Path $BuildDir | Out-Null }

$tcl = ($head + "`n" + $body) -replace "`r`n", "`n"
[System.IO.File]::WriteAllText($TclPath, $tcl, [System.Text.UTF8Encoding]::new($false))

$ocdArgs = @(
    '-s', $OcdBase
    '-f', 'interface/cmsis-dap.cfg'
    '-f', 'target/stm32f4x.cfg'
    '-f', $TclPath
)

if ($DryRun) {
    Write-Host "[protect] action=$Action (dry run)" -ForegroundColor Cyan
    Write-Host '--- protect.tcl ---'
    Write-Host $tcl
    Write-Host ("& `"$OpenOcd`" " + ($ocdArgs -join ' '))
    return
}

Write-Host "[protect] action=$Action" -ForegroundColor Cyan
& $OpenOcd @ocdArgs
if ($LASTEXITCODE -ne 0) {
    throw "OpenOCD 失败（exit $LASTEXITCODE）。检查板子供电与 SWD 连接。"
}
Write-Host '[protect] done' -ForegroundColor Green

switch ($Action) {
    'enable'  { Write-Host 'S0-S4 已写保护：之后重烧 boot 必须先 -Action disable；暂存区被锁时 boot 自更新也会失败。' -ForegroundColor Yellow }
    'run'     { Write-Host 'S0-S3 已写保护、暂存区 S4 仍可写：boot 自更新可用；重烧 boot 前先 -Action disable。' -ForegroundColor Yellow }
    'stage'   { Write-Host '只有暂存区 S4 被写保护：运行区仍可写，boot 自更新会失败。' -ForegroundColor Yellow }
    'disable' { Write-Host '写保护已解除：现在可以 flash.ps1 -Mode all 重烧，烧完记得再 -Action run。' -ForegroundColor Yellow }
}
