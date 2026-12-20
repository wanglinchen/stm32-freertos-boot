# 产线收尾：把 RDP 置成 level 1（可选同时置 WRP），让固件不能被 SWD 读走
#
#   .\scripts\provision.ps1                       # 查询当前 RDP / WRP 状态（不改任何东西）
#   .\scripts\provision.ps1 -Simulate             # 实机跑完整流程，但只打印"将要写什么"（推荐先跑一次）
#   .\scripts\provision.ps1 -Yes                  # 默认动作：先 WRP=S0-S3（运行区），再 RDP=level 1
#   .\scripts\provision.ps1 -Wrp none -Yes        # 只置 RDP，不动 WRP
#   .\scripts\provision.ps1 -Wrp enable -Yes      # WRP=S0-S4 + RDP=level 1（boot 自更新通道会失效）
#   .\scripts\provision.ps1 -Unlock -Yes          # 解除 RDP（触发全片擦除，板子变空片）
#   .\scripts\provision.ps1 -DryRun               # 连板子都不连，只打印 Tcl 与 OpenOCD 命令
#
# 为什么单独一个脚本，而不是塞进 protect.ps1：
#   protect.ps1 管的是 WRP（防固件自己误擦），开发期反复开关；
#   RDP 是**一次性、不可逆的产线动作**，只能放在"烧完、验完、要出货"的最后一步。
#   两者混在一起，很容易在开发期误置 RDP 把调试口锁死。
#
# 三个必须记住的事实：
#   1) RDP 写入后**要断电重上电才生效**。生效之后 SWD 读不到 Flash，也读不到 RAM。
#   2) RDP level 1 → 0 的降级会**触发全片擦除**（boot、A/B 槽一起没），
#      所以 `-Unlock` 之后板子是空片，必须重新烧 boot + 两个槽。
#   3) F4 的 OTP（512 B）在 RDP level 0 时照样能被 SWD 读出，**不要拿 OTP 存密钥**。
#
# 置 RDP 之前请自己确认（脚本不会替你判断）：
#   - 三个区都已烧好并通过实机验证（boot / A 槽 / B 槽）
#   - 密钥已换成量产密钥（fml/fml_sign_key.h 不是开发密钥）
#   - 手上留着这块板子的"解保护 → 重烧"流程（`-Unlock` 或 CubeProgrammer）
param(
    [ValidateSet('run', 'enable', 'none')][string]$Wrp = 'run',
    [switch]$Unlock,
    [switch]$Yes,
    [switch]$Simulate,
    [switch]$DryRun
)
$ErrorActionPreference = 'Stop'

$BootRoot = Split-Path -Parent $PSScriptRoot
$OpenOcd  = 'D:\ExPrograms\DevelopTool\Openocd\bin\openocd.exe'
$OcdBase  = 'D:\ExPrograms\DevelopTool\Openocd\openocd\scripts'
$BuildDir = Join-Path $BootRoot 'build'
$TclPath  = Join-Path $BuildDir 'provision.tcl'

# 动作：query / unlock / provision
$mode = if ($Unlock) { 'unlock' } elseif ($Yes -or $Simulate) { 'provision' } else { 'query' }
# 真正落笔只在 -Yes 且非 -Simulate / -DryRun
$doWrite = if ($Yes -and -not $Simulate -and -not $DryRun) { 1 } else { 0 }
# WRP 目标掩码：run = 清 nWRP[3:0]（保护运行区 S0-S3），enable = 清 nWRP[4:0]（S0-S4），none = 不动
$wrpMask = switch ($Wrp) { 'run' { '0xFFF0FFFF' } 'enable' { '0xFFE0FFFF' } default { '' } }

# Tcl 模板：整段用单引号 here-string，避免 PowerShell 把 Tcl 的 $变量 当自己的；
# 需要插值的地方留 __XXX__ 占位，最后统一替换。
$tclTemplate = @'
# 由 provision.ps1 生成：mode=__MODE__ do_write=__DOWRITE__ wrp=__WRP__
init
halt
proc rd32 {addr} {
    lassign [split [mdw $addr] " "] _ hexv
    return [expr {"0x$hexv"}]
}
proc opt_unlock {} {
    mww 0x40023C0C 0xF3
    mww 0x40023C08 0x08192A3B
    mww 0x40023C08 0x4C5D6E7F
}
proc wait_bsy {} {
    set n 0
    while {[expr {[rd32 0x40023C0C] & 0x10000}]} {
        incr n
        if {$n > 200} {
            echo "ABORT: FLASH_SR.BSY 一直不落，选项字节写入未完成"
            return 0
        }
        sleep 10
    }
    return 1
}
proc opt_commit {val} {
    echo [format "commit OPTCR = 0x%08X" $val]
    if {$::do_write == 0} {
        echo "  (simulate: 未真正写入选项字节)"
        return 1
    }
    opt_unlock
    mww 0x40023C14 $val
    mww 0x40023C14 [expr {$val | 0x2}]
    if {[wait_bsy] == 0} { return 0 }
    return 1
}
set ::do_write __DOWRITE__
set optcr [rd32 0x40023C14]
set rdp   [expr {($optcr >> 8) & 0xFF}]
set nwrp  [expr {($optcr >> 16) & 0xFFF}]
echo [format "OPTCR      = 0x%08X" $optcr]
echo [format "RDP        = 0x%02X  (%s)" $rdp [expr {$rdp == 0xAA ? "level 0, 调试口可用" : ($rdp == 0xCC ? "level 1, SWD 已锁" : "level 2, 永久锁死")}]]
echo [format "nWRP\[4:0\]  = 0x%X   (运行区 S0-S3 %s, 暂存区 S4 %s)" [expr {$nwrp & 0x1F}] [expr {($nwrp & 0xF) == 0 ? "已保护" : "可写"}] [expr {($nwrp & 0x10) == 0 ? "已保护" : "可写"}]]
__BODY__
shutdown
'@

$bodyUnlock = @'
if {$rdp == 0xAA} {
    echo "already level 0, nothing to do"
    return
}
if {$rdp == 0x55} {
    echo "ABORT: 这是 RDP level 2，芯片永久锁死，无法解除"
    return
}
echo "WARNING: 解除 RDP level 1 会触发全片擦除，boot 与 A/B 槽全部消失"
set new [expr {($optcr & 0xFFFFFF00) | 0xAA}]
if {[opt_commit $new] == 0} { return }
set after [rd32 0x40023C14]
echo [format "result OPTCR = 0x%08X  RDP = 0x%02X" $after [expr {($after >> 8) & 0xFF}]]
echo "power-cycle now: 板子已空片，需要重新烧 boot + A 槽 + B 槽"
'@

$bodyQuery = @'
echo "query only: 加 -Simulate 先看写入值，加 -Yes 才真写"
'@

$bodyProvision = @'
if {$rdp == 0xCC} {
    echo "RDP already level 1, nothing to do"
    return
}
if {$rdp != 0xAA} {
    echo "ABORT: 当前不是 level 0，不能置 level 1"
    return
}
__WRPSTEP__
set cur2 [rd32 0x40023C14]
set rnew [expr {($cur2 & 0xFFFFFF00) | 0xCC}]
echo [format "step 2/2 RDP level 1: OPTCR 0x%08X -> 0x%08X" $cur2 $rnew]
if {[opt_commit $rnew] == 0} { return }
set after [rd32 0x40023C14]
echo [format "result OPTCR = 0x%08X  RDP = 0x%02X  nWRP\[4:0\] = 0x%X" $after [expr {($after >> 8) & 0xFF}] [expr {($after >> 16) & 0x1F}]]
echo "power-cycle now: RDP level 1 在下次上电后才生效"
'@

if ($wrpMask -ne '') {
    $wrpStep = @"
# 先 WRP 再 RDP：RDP 一置上，SWD 就再也写不进选项字节了
set wnew [expr {`$optcr & $wrpMask}]
if {`$wnew != `$optcr} {
    echo [format "step 1/2 WRP: OPTCR 0x%08X -> 0x%08X" `$optcr `$wnew]
    if {[opt_commit `$wnew] == 0} { return }
} else {
    echo "step 1/2 WRP: already as requested, skip"
}
"@
} else {
    $wrpStep = 'echo "step 1/2 WRP: skipped (-Wrp none)"'
}

$body = switch ($mode) { 'unlock' { $bodyUnlock } 'query' { $bodyQuery } default { $bodyProvision.Replace('__WRPSTEP__', $wrpStep) } }

$tcl = $tclTemplate.Replace('__MODE__', $mode).Replace('__DOWRITE__', "$doWrite").Replace('__WRP__', $Wrp).Replace('__BODY__', $body)
$tcl = $tcl -replace "`r`n", "`n"

if (-not (Test-Path $OpenOcd)) { throw "找不到 OpenOCD: $OpenOcd" }
if (-not (Test-Path $BuildDir)) { New-Item -ItemType Directory -Path $BuildDir | Out-Null }
[System.IO.File]::WriteAllText($TclPath, $tcl, [System.Text.UTF8Encoding]::new($false))

$ocdArgs = @(
    '-s', $OcdBase
    '-f', 'interface/cmsis-dap.cfg'
    '-f', 'target/stm32f4x.cfg'
    '-f', $TclPath
)

if ($DryRun) {
    Write-Host "[provision] mode=$mode (dry run，不连板子)" -ForegroundColor Cyan
    Write-Host '--- provision.tcl ---'
    Write-Host $tcl
    Write-Host ("& `"$OpenOcd`" " + ($ocdArgs -join ' '))
    return
}

if ($doWrite -eq 1 -and $mode -ne 'unlock') {
    Write-Host '即将把 RDP 置为 level 1：' -ForegroundColor Yellow
    Write-Host '  - 断电重上电后 SWD 读不到 Flash/RAM，本机再也无法 dump_image' -ForegroundColor Yellow
    Write-Host '  - 之后任何重刷都要先 -Unlock（全片擦除）再重烧三个区' -ForegroundColor Yellow
    Write-Host "  - WRP 动作：$Wrp" -ForegroundColor Yellow
}

Write-Host "[provision] mode=$mode do_write=$doWrite" -ForegroundColor Cyan
& $OpenOcd @ocdArgs
if ($LASTEXITCODE -ne 0) {
    throw "OpenOCD 失败（exit $LASTEXITCODE）。检查板子供电与 SWD 连接。"
}

switch ($mode) {
    'unlock' { Write-Host '已提交解除 RDP：板子将变空片，请重烧 boot + A 槽 + B 槽（flash.ps1 -Mode all）。' -ForegroundColor Yellow }
    'query'  { Write-Host '只查询，未改动。要置 RDP 请先跑 -Simulate 再 -Yes。' -ForegroundColor Green }
    default  {
        if ($doWrite -eq 1) {
            Write-Host 'RDP 已写入，但**必须断电重上电才生效**；生效后调试口不可读，重刷需 -Unlock。' -ForegroundColor Green
        } else {
            Write-Host '模拟完成：流程与将写入的值都正确，未真正写选项字节。' -ForegroundColor Green
        }
    }
}
