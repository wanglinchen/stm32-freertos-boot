# 跳板原型：准备测试数据 / 在 RAM 里跑起来 / 采串口输出
#
#   .\proto.ps1 -Action setup             # 打 v12/v13 两个包，烧到 S4(A) / S11(B)
#   .\proto.ps1 -Action run               # 清记录后直接决策（应选版本高的 B）
#   .\proto.ps1 -Action run -RecSlot a -RecBtry 0   # 记录指 A，btry 0 -> 应选 A 且 btry->1
#   .\proto.ps1 -Action run -RecSlot a -RecBtry 3   # btry 用尽 -> 应回退到 B
#   .\proto.ps1 -Action demo              # 依次跑四个场景，输出判定摘要
#   .\proto.ps1 -Action clean             # 擦掉 S4/S11，恢复现场
#
# 为什么不改现有 boot：跳板代码链在 0x20000000，由 OpenOCD load 后 resume，
# 全程不写 0x08000000 起的运行区。S4/S11 本来是空闲的（S4 是旧暂存区，
# S11 在 B 槽尾部、payload 只到 0x08086200 附近），烧假副本不影响启动。
param(
    [ValidateSet('setup', 'run', 'demo', 'clean')][string]$Action = 'run',
    [ValidateSet('a', 'b')][string]$RecSlot,
    [int]$RecBtry = 0,
    [switch]$ClearRec,
    [int]$Seconds = 10,
    [string]$Port = 'COM6'
)
$ErrorActionPreference = 'Stop'

$JumperRoot = $PSScriptRoot
$BootRoot   = Split-Path -Parent $JumperRoot
# 与 build.ps1 一致：产物统一落 boot\build\
$BuildDir   = Join-Path $BootRoot 'build'
$OpenOcd    = 'D:\ExPrograms\DevelopTool\Openocd\bin\openocd.exe'
$OcdScripts = 'D:/ExPrograms/DevelopTool/Openocd/openocd/scripts'

$PkgA = Join-Path $BuildDir 'boot-v12.bin'
$PkgB = Join-Path $BuildDir 'boot-v13.bin'
$JumperBin = Join-Path $BuildDir 'jumper-ram.bin'
$AddrA = 0x08010000
$AddrB = 0x080E0000

New-Item -ItemType Directory -Force -Path $BuildDir | Out-Null

function Assert-Tools {
    if (-not (Test-Path $OpenOcd)) { throw "找不到 openocd: $OpenOcd" }
    if (-not (Test-Path $JumperBin)) { throw "没有 jumper-ram.bin，先跑 .\build.ps1（原型形态，不带 -Real）" }
}

function Invoke-Ocd([string[]]$Cmds) {
    $cfg = Join-Path $BuildDir 'ocd.cfg'
    Set-Content -LiteralPath $cfg -Value (@('init') + $Cmds + @('shutdown')) -Encoding ascii
    $out = & $OpenOcd -s $OcdScripts -f interface/cmsis-dap.cfg -f target/stm32f4x.cfg -f $cfg 2>&1
    if ($LASTEXITCODE -ne 0) {
        Write-Host ($out | Out-String) -ForegroundColor DarkGray
        throw "openocd 失败（exit $LASTEXITCODE）"
    }
    return ($out | Out-String)
}

function New-Pkg([int]$ver, [string]$out) {
    if (Test-Path $out) { Remove-Item -LiteralPath $out -Force }
    & (Join-Path $BootRoot 'scripts\pack.ps1') -Target boot -Ver $ver -Out $out | Out-Null
    if (-not (Test-Path $out)) { throw "打包失败: $ver" }
    return $out
}

function Invoke-Setup {
    Assert-Tools
    Write-Host "[proto] 打 v12 / v13 两个包（同一份 boot.bin，只有版本号不同）" -ForegroundColor Cyan
    New-Pkg 12 $PkgA | Out-Null
    New-Pkg 13 $PkgB | Out-Null
    Write-Host ("[proto] 烧 A = v12 -> 0x{0:X8}，B = v13 -> 0x{1:X8}" -f $AddrA, $AddrB) -ForegroundColor Cyan
    $cfg = @(
        'reset halt'
        ('program {{{0}}} 0x{1:X8} verify' -f $PkgA, $AddrA)
        ('program {{{0}}} 0x{1:X8} verify' -f $PkgB, $AddrB)
        'reset run'
    )
    $log = Invoke-Ocd $cfg
    if ($log -notmatch 'Verified OK') {
        Write-Host $log -ForegroundColor DarkGray
        throw "烧录没有 Verified OK"
    }
    Write-Host "[proto] setup ok" -ForegroundColor Green
}

function Invoke-Clean {
    Assert-Tools
    Write-Host "[proto] 擦 S4 / S11，恢复现场" -ForegroundColor Yellow
    $cfg = @(
        'reset halt'
        'flash erase_sector 0 4 4'
        'flash erase_sector 0 11 11'
        'reset run'
    )
    Invoke-Ocd $cfg | Out-Null
    Write-Host "[proto] clean ok" -ForegroundColor Green
}

function Start-Jumper {
    # 只做"复位 -> 写 RAM -> 跑"，不碰 Flash
    $cfg = Join-Path $BuildDir 'ocd-run.cfg'
    $lines = @(
        'init'
        'reset halt'
        ('load_image {{{0}}} 0x20000000 bin' -f $JumperBin)
        'reg pc 0x20000001'
        'resume'
        ('sleep {0}' -f ($Seconds * 1000))
        'shutdown'
    )
    Set-Content -LiteralPath $cfg -Value $lines -Encoding ascii
    return Start-Process -FilePath $OpenOcd `
        -ArgumentList @('-s', $OcdScripts, '-f', 'interface/cmsis-dap.cfg',
                        '-f', 'target/stm32f4x.cfg', '-f', $cfg) `
        -NoNewWindow -PassThru
}

function Invoke-Run([string]$slot, [int]$btry, [switch]$clear, [switch]$quiet) {
    Assert-Tools

    $sp = New-Object System.IO.Ports.SerialPort($Port, 115200, 'None', 8, 'One')
    $sp.ReadTimeout = 100
    $sp.NewLine = "`r`n"
    try { $sp.Open() } catch { throw "打不开 $Port ：$($_.Exception.Message)" }

    $sb = New-Object System.Text.StringBuilder
    $proc = Start-Jumper

    # 跳板启动后 3 s 内不发命令就会自己决策，所以 1.5 s 时动手
    Start-Sleep -Milliseconds 1500
    if ($clear) {
        $sp.Write("C`r")
        Start-Sleep -Milliseconds 500
    }
    if ($slot) {
        # 跳板的命令要的是 0/1，不是 a/b
        $s = if ($slot -eq 'a') { '0' } else { '1' }
        $sp.Write("W$s$btry`r")
        Start-Sleep -Milliseconds 700
    }
    $sp.Write("G`r")

    $deadline = (Get-Date).AddSeconds($Seconds)
    while ((Get-Date) -lt $deadline) {
        try {
            $chunk = $sp.ReadExisting()
            if ($chunk) { [void]$sb.Append($chunk) }
        } catch {
        }
        Start-Sleep -Milliseconds 100
    }

    $sp.Close()
    $sp.Dispose()
    $proc.WaitForExit(5000) | Out-Null

    $text = $sb.ToString()
    if (-not $quiet) {
        Write-Host '--- USART1 ---' -ForegroundColor DarkGray
        Write-Host $text
        Write-Host '--------------' -ForegroundColor DarkGray
    }
    return $text
}

function Get-Verdict([string]$text) {
    $pick = [regex]::Match($text, 'pick ([AB]) reason=(\d+) btry->(\d+) seq->(\d+) rec=(\S+)')
    if (-not $pick.Success) {
        $stop = [regex]::Match($text, 'STOP: (.+?)\r')
        if ($stop.Success) { return "STOP（$($stop.Groups[1].Value)）" }
        return '（没有判定行）'
    }
    $who = @{ A = 'A'; B = 'B' }[$pick.Groups[1].Value]
    $why = @{ '1' = '记录'; '2' = 'btry 用尽回退'; '3' = '无记录选版本高'; '4' = '只有 A 有效';
              '5' = '只有 B 有效'; '6' = '两份都坏'; '7' = '目标坏改投' }[$pick.Groups[2].Value]
    return ("{0} / {1} / btry->{2} / seq->{3} / 记录{4}" -f $who, $why,
            $pick.Groups[3].Value, $pick.Groups[4].Value, $pick.Groups[5].Value)
}

function Invoke-Demo {
    $cases = @(
        @{ name = '1. 两份都好、无记录 -> 选版本高的 B'; slot = 'x'; btry = 0 }
        @{ name = '2. 记录指 A、btry=0 -> 选 A 并加一';   slot = 'a'; btry = 0 }
        @{ name = '3. 记录指 A、btry=3 -> 用尽回退到 B';  slot = 'a'; btry = 3 }
        @{ name = '4. 记录指 B、btry=0 -> 选 B 并加一';   slot = 'b'; btry = 0 }
    )

    $rows = @()
    foreach ($c in $cases) {
        Write-Host ""
        Write-Host ("=== {0} ===" -f $c.name) -ForegroundColor Cyan
        if ($c.slot -eq 'x') {
            $t = Invoke-Run -slot '' -btry 0 -clear -quiet
        } else {
            $t = Invoke-Run -slot $c.slot -btry $c.btry -quiet
        }
        $v = Get-Verdict $t
        Write-Host (" -> {0}" -f $v) -ForegroundColor Yellow
        Write-Host ($t -replace "`r", '') -ForegroundColor DarkGray
        $rows += [pscustomobject]@{ 场景 = $c.name; 判定 = $v }
    }

    Write-Host ""
    Write-Host '===== 摘要 =====' -ForegroundColor Green
    $rows | Format-Table -AutoSize
}

switch ($Action) {
    'setup' { Invoke-Setup }
    'clean' { Invoke-Clean }
    'run'   {
        $t = Invoke-Run -slot $RecSlot -btry $RecBtry -clear:$ClearRec
        Write-Host ("[proto] 判定: {0}" -f (Get-Verdict $t)) -ForegroundColor Yellow
    }
    'demo'  { Invoke-Demo }
}
