# boot 区写保护（WRP）管理：查询 / 量产保护 / 只保护跳板 / 解除
#
#   .\scripts\protect.ps1                  # 查询当前状态（默认，不改任何东西）
#   .\scripts\protect.ps1 -Action enable   # 量产：S0-S4 全保护（跳板 + 两个 boot 副本）
#   .\scripts\protect.ps1 -Action jumper   # 只保护跳板 S0，两个副本仍可写（可 OTA boot）
#   .\scripts\protect.ps1 -Action disable  # 开发期要重烧 boot 时先解除
#   .\scripts\protect.ps1 -Action jumper -DryRun
#
# 为什么要它：
#   app 跑飞误调 FLASH 擦除时，第一个能被毁掉的就是 boot 自己 —— 那时只能接 SWD。
#   给 S0-S4 加写保护后，这类误操作会得到 WRPERR 而无效，板子仍然可启动。
#
# -Action jumper 的意义（v1.12 新增）：
#   跳板一旦被保护就永远改不动，所以"跳板冻结、副本可升级"是量产后的常态：
#   boot 自身 OTA 只写非活动副本，不需要 S0 可写；而 S0 被锁住意味着
#   即使两个副本都被写坏，跳板仍然完整，能停机等人用 SD/USB 重刷副本。
#
# 重要前提与副作用：
#   1) 启用保护后，**全片擦除（flash.ps1 -Mode all）会失败**（WRPERR）。
#      要重烧 boot，必须先 `-Action disable`，烧完再 `-Action enable`/`jumper`。
#   2) WRP 只防"固件自己误擦"，**不防 SWD 调试器**（有 SWD 就能改选项字节）。
#      真正的资产保护是读保护（RDP level 1），见 provision.ps1。
#   3) 脚本会先查 RDP：不是 level 0 就直接中止，避免把调试口锁死。
#   4) 只改 OPTCR 的 nWRP[4:0]，其余位原样保留 —— AND 0x001F0000 这种写法
#      会把 RDP 和其余选项位一起清零，把芯片推进 level 1，绝对不能那么写。
param(
    [ValidateSet('query', 'enable', 'jumper', 'disable')][string]$Action = 'query',
    [switch]$DryRun
)
$ErrorActionPreference = 'Stop'

$BootRoot = Split-Path -Parent $PSScriptRoot
$OpenOcd  = 'D:\ExPrograms\DevelopTool\Openocd\bin\openocd.exe'
$OcdBase  = 'D:\ExPrograms\DevelopTool\Openocd\openocd\scripts'
$BuildDir = Join-Path $BootRoot 'build'
$TclPath  = Join-Path $BuildDir 'protect.tcl'

# nWRP[4:0] = OPTCR bit16..20，位为 0 = 该扇区写保护。
#   S0    = bit16  跳板
#   S1-S3 = bit17..19  boot 副本 A（48 KB）
#   S4    = bit20  boot 副本 B（64 KB）
$setBits = switch ($Action) {
    'enable'  { '0x00000000' }   # bit16..20 全 0 -> 全保护
    'jumper'  { '0x001E0000' }   # bit16=0，其余全 1 -> 只保护跳板
    'disable' { '0x001F0000' }   # bit16..20 全 1 -> 全解除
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
set nwrp  [expr {($optcr >> 16) & 0x1F}]
echo [format "OPTCR      = 0x%08X" $optcr]
echo [format "RDP        = 0x%02X  (%s)" $rdp [expr {$rdp == 0xAA ? "level 0, 调试口可用" : "level>=1, 调试口受限"}]]
echo [format "nWRP\[4:0\]  = 0x%02X  (跳板 S0 %s, 副本 A S1-S3 %s, 副本 B S4 %s)" $nwrp [expr {($nwrp & 0x01) == 0 ? "已保护" : "可写"}] [expr {($nwrp & 0x0E) == 0 ? "已保护" : "可写"}] [expr {($nwrp & 0x10) == 0 ? "已保护" : "可写"}]]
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
set new [expr {(`$optcr & ~0x001F0000) | $setBits}]
if {`$new == `$optcr} {
    echo "already in requested state, nothing to do"
    reset
    shutdown
    return
}
mww 0x40023C0C 0xF3
mww 0x40023C08 0x08192A3B
mww 0x40023C08 0x4C5D6E7F
echo [format "unlocked OPTCR = 0x%08X (LOCK=%d)" [rd32 0x40023C14] [expr {[rd32 0x40023C14] & 0x1}]]
# OPTLOCK(bit0) 必须为 0 才允许编程：不清它，写进去的只是寄存器镜像，复位后从 flash 重载就变回去了
mww 0x40023C14 [expr {`$new & ~0x1}]
echo [format "write OPTCR = 0x%08X" `$new]
mww 0x40023C14 [expr {(`$new & ~0x1) | 0x2}]
sleep 500
set sr [rd32 0x40023C0C]
if {`$sr & 0x10} {
    echo [format "ERROR: WRPERR set, SR=0x%08X —— 选项字节没写进去" `$sr]
}
set after [rd32 0x40023C14]
echo [format "result OPTCR = 0x%08X  (nWRP\[4:0\]=0x%02X)" `$after [expr {(`$after >> 16) & 0x1F}]]
set want [expr {(`$new >> 16) & 0x1F}]
if {((`$after >> 16) & 0x1F) != `$want} {
    echo [format "ERROR: nWRP 仍是 0x%02X，期望 0x%02X" [expr {(`$after >> 16) & 0x1F}] `$want]
}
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
    'enable'  { Write-Host 'S0-S4 已全保护：boot OTA 不可用（收不了包）；重烧 boot 前先 -Action disable。' -ForegroundColor Yellow }
    'jumper'  { Write-Host '只有跳板 S0 被保护：两个副本仍可 OTA；跳板本身要改必须 -Action disable。' -ForegroundColor Yellow }
    'disable' { Write-Host '写保护已解除：现在可以 flash.ps1 -Mode all/migrate 重烧，烧完记得再 -Action jumper 或 enable。' -ForegroundColor Yellow }
}
