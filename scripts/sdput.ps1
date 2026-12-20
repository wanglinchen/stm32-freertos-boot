# 把整包写进 SD 卡（板子自己当读卡器）
#
#   .\scripts\sdput.ps1 -Bin .\build\update-b.bin
#   .\scripts\sdput.ps1 -Bin .\build\update.bin -ConPort COM6 -UpPort COM5 -ResetVia openocd
#
# 为什么要有这个脚本：板子上没有读卡器时，卡里的包根本进不去。
# boot 的 sdput 命令把**升级口**当数据源，按块写到 FML_SD_PKG_LBA
# （默认 1024，落在 MBR 与首个分区之间的对齐空洞里，不碰文件系统），
# 写完自己回读比 CRC。
#
# 两根串口分工（见 bsl/bsl_board.h）：
#   -ConPort COM6  USART1  控制台：敲 sdput 命令、看日志
#   -UpPort  COM5  USART3  升级口：长度 + 512 B 数据块 + 每块 ACK
#
# 线序协议（与 fml_sdupdate.c 的 fml_sd_put 严格配对）：
#   1. 控制台发 'R' 进恢复模式 shell，发 "sdput"
#   2. 控制台出 "send size (LE32)" 后，升级口收 4 字节小端长度
#   3. 升级口每 512 B 一块，回一个 0x06；末块用 0xFF 补齐
#   4. 设备回读校验，控制台打印 "crc tx=0x........ rx=0x........ ok"
param(
    [Parameter(Mandatory = $true)][string]$Bin,
    [string]$ConPort = 'COM6',
    [string]$UpPort = 'COM5',
    [int]$Baud = 115200,
    [ValidateSet('none', 'openocd')][string]$ResetVia = 'none'
)
$ErrorActionPreference = 'Stop'

$ACK = 0x06
$BLOCK = 512

# ------------------------------------------------------------------ CRC32
$script:Crc32Table = $null
$script:Crc32Poly = [uint32]::Parse('EDB88320', [Globalization.NumberStyles]::HexNumber)
function Get-Crc32([byte[]]$data) {
    if ($null -eq $script:Crc32Table) {
        $poly = $script:Crc32Poly
        $t = New-Object 'uint32[]' 256
        for ($i = 0; $i -lt 256; $i++) {
            $c = [uint32]$i
            for ($k = 0; $k -lt 8; $k++) {
                if (($c -band 1) -ne 0) { $c = [uint32]($poly -bxor ($c -shr 1)) }
                else { $c = [uint32]($c -shr 1) }
            }
            $t[$i] = $c
        }
        $script:Crc32Table = $t
    }
    $crc = [uint32]::MaxValue
    foreach ($b in $data) {
        $crc = [uint32]($script:Crc32Table[(($crc -bxor $b) -band 0xFF)] -bxor ($crc -shr 8))
    }
    return [uint32]($crc -bxor [uint32]::MaxValue)
}

$BinPath = (Resolve-Path $Bin).Path
$Payload = [IO.File]::ReadAllBytes($BinPath)
$Name = [IO.Path]::GetFileName($BinPath)
$LocalCrc = Get-Crc32 $Payload
$blocks = [int][Math]::Ceiling($Payload.Length / $BLOCK)
Write-Host ("[sdput] {0}: {1} B, {2} blocks, crc32=0x{3:X8}" -f $Name, $Payload.Length, $blocks, $LocalCrc) -ForegroundColor Cyan
Write-Host ("[sdput] card LBA 1024..{0}  (con={1} up={2})" -f (1024 + $blocks - 1), $ConPort, $UpPort) -ForegroundColor Gray

$con = New-Object System.IO.Ports.SerialPort $ConPort, $Baud, 'None', 8, 'One'
$con.ReadTimeout = 200
$con.WriteTimeout = 5000
$con.DtrEnable = $false
$con.RtsEnable = $false
$con.Open()

$up = New-Object System.IO.Ports.SerialPort $UpPort, $Baud, 'None', 8, 'One'
$up.ReadTimeout = 200
$up.WriteTimeout = 5000
$up.DtrEnable = $false
$up.RtsEnable = $false
$up.Open()

$con.DiscardInBuffer(); $con.DiscardOutBuffer()
$up.DiscardInBuffer();  $up.DiscardOutBuffer()

$script:devlog = New-Object System.Text.StringBuilder
function Write-Dev([string]$text) {
    if ($text.Length -eq 0) { return }
    [void]$script:devlog.Append($text).Append([char]10)
    Write-Host ("[dev] " + $text.TrimEnd()) -ForegroundColor DarkGray
}

# 控制台收文本，直到超时或本次收到的内容匹配 pattern
function Read-Con([int]$ms, [string]$pattern) {
    $deadline = [DateTime]::UtcNow.AddMilliseconds($ms)
    $line = New-Object System.Text.StringBuilder
    $all = New-Object System.Text.StringBuilder
    while ([DateTime]::UtcNow -lt $deadline) {
        $con.ReadTimeout = 100
        try { $b = $con.ReadByte() } catch { $b = -1 }
        if ($b -lt 0) {
            if ($pattern -and $all.ToString() -match $pattern) { return $true }
            continue
        }
        [void]$all.Append([char]$b)
        if ($b -eq 10) {
            if ($line.Length -gt 0) { Write-Dev $line.ToString(); [void]$line.Clear() }
        } elseif ($b -eq 13) {
            # 忽略
        } elseif ($b -ge 32 -and $b -lt 127) {
            [void]$line.Append([char]$b)
        }
        if ($pattern -and $all.ToString() -match $pattern) {
            if ($line.Length -gt 0) { Write-Dev $line.ToString(); [void]$line.Clear() }
            return $true
        }
    }
    if ($line.Length -gt 0) { Write-Dev $line.ToString() }
    return $false
}

function Send-Con([string]$text) {
    $bytes = [Text.Encoding]::ASCII.GetBytes($text)
    $con.Write($bytes, 0, $bytes.Length)
}

# F4 的 USART 只有一个字节的 RDR，没有 FIFO：连着灌多个字节时，CLI 每收一个
# 都要回显一个（占 87 us @115200），下一个字节就在回显期间被 ORE 丢掉。
# 所以脚本敲命令要一字一顿，人手打字的速度正好没问题。
function Send-ConSlow([string]$text) {
    foreach ($ch in $text.ToCharArray()) {
        Send-Con ([string]$ch)
        Start-Sleep -Milliseconds 10
    }
}

try {
    if ($ResetVia -eq 'openocd') {
        $ocd = if ($env:OPENOCD_BIN) { $env:OPENOCD_BIN } else { 'openocd' }
        $ocdArgs = @()
        if ($env:OPENOCD_SCRIPTS) { $ocdArgs += @('-s', $env:OPENOCD_SCRIPTS) }
        $ocdArgs += @('-f', 'interface/cmsis-dap.cfg', '-f', 'target/stm32f4x.cfg',
                      '-c', 'adapter speed 1000', '-c', 'init', '-c', 'reset run', '-c', 'shutdown')
        Write-Host '[sdput] resetting target via OpenOCD ...' -ForegroundColor Cyan
        $prevEap = $ErrorActionPreference
        $ErrorActionPreference = 'Continue'
        try { $null = & $ocd @ocdArgs 2>&1 } finally { $ErrorActionPreference = $prevEap }
        Start-Sleep -Milliseconds 150
    }

    # 1) 进恢复模式 shell：控制台 'R' 撞 400 ms 窗口
    $ok = $false
    for ($i = 0; $i -lt 12; $i++) {
        Send-Con 'R'
        if (Read-Con 400 'boot>') { $ok = $true; break }
    }
    if (-not $ok) { throw "没等到 boot>（确认 $ConPort 是日志口 USART1、波特率 115200、板子刚复位）" }

    # 1b) 撞窗口时发的 'R' 会留在命令行缓冲里，先敲一个空行把这堆垃圾冲掉，
    #     否则第一条命令会变成 "RRRRsdput" -> unknown command。
    Send-ConSlow "`r"
    $null = Read-Con 3000 'boot>'

    # 2) 发命令
    Send-ConSlow "sdput`r"
    if (-not (Read-Con 6000 'send size')) { throw '设备没有进入 sdput 收包状态（升级口是否接好？）' }

    # 3) 长度走升级口（小端 4 字节），然后等设备把 "expect N B in M blocks" 打完
    #    再发数据：它打印这行的几十毫秒里，1 字节的 RDR 会被灌爆，块 0 一发就丢。
    $len = [BitConverter]::GetBytes([uint32]$Payload.Length)
    $up.Write($len, 0, 4)
    if (-not (Read-Con 5000 'expect')) { throw '设备没有确认长度（看控制台日志）' }
    Start-Sleep -Milliseconds 20

    # 4) 数据块
    $sent = 0
    $idx = 0
    $buf = New-Object 'byte[]' $BLOCK
    $deadlineTotal = [DateTime]::UtcNow.AddMinutes(6)
    while ($sent -lt $Payload.Length) {
        if ([DateTime]::UtcNow -gt $deadlineTotal) { throw '整体超时' }
        $n = [Math]::Min($BLOCK, $Payload.Length - $sent)
        [Array]::Copy($Payload, $sent, $buf, 0, $n)
        for ($i = $n; $i -lt $BLOCK; $i++) { $buf[$i] = 0xFF }
        $up.Write($buf, 0, $BLOCK)

        $reply = -1
        $waitTo = [DateTime]::UtcNow.AddMilliseconds(8000)
        while ([DateTime]::UtcNow -lt $waitTo) {
            $up.ReadTimeout = 200
            try { $b = $up.ReadByte() } catch { $b = -1 }
            if ($b -lt 0) { continue }
            if ($b -eq $ACK) { $reply = $ACK; break }
            if ($b -eq 0x15) { $reply = 0x15; break }
        }
        if ($reply -ne $ACK) {
            throw ("第 {0} 块未确认（reply=0x{1:X2}）：设备可能写卡失败，看控制台日志" -f $idx, $reply)
        }
        $sent += $n
        $idx++
        if (($idx % 8) -eq 0 -or $sent -eq $Payload.Length) {
            Write-Host ("[sdput] {0}/{1} blocks ({2:N1}%)" -f $idx, $blocks, (100.0 * $sent / $Payload.Length)) -ForegroundColor Gray
        }
    }

    # 5) 等设备回读校验结果（控制台）
    Write-Host '[sdput] transfer done, waiting for device verify ...' -ForegroundColor Cyan
    $null = Read-Con 30000 'sdput   :'
    Start-Sleep -Milliseconds 200
    $null = Read-Con 1500 $null

    $t = $script:devlog.ToString()
    $m = [regex]::Match($t, 'crc tx=0x([0-9A-Fa-f]+) rx=0x([0-9A-Fa-f]+)')
    if ($m.Success) {
        $tx = [Convert]::ToUInt32($m.Groups[1].Value, 16)
        $rx = [Convert]::ToUInt32($m.Groups[2].Value, 16)
        Write-Host ("[sdput] device tx=0x{0:X8} rx=0x{1:X8} local=0x{2:X8}" -f $tx, $rx, $LocalCrc) -ForegroundColor Cyan
        if ($tx -ne $rx) { Write-Host '[sdput] failed: 设备回读与写入不一致' -ForegroundColor Red; exit 1 }
        if ($tx -ne $LocalCrc) { Write-Host '[sdput] failed: 设备算出的 CRC 与本地文件不一致' -ForegroundColor Red; exit 1 }
    } elseif ($t -match 'sdput   : write failed|readback failed|refuse raw write|size out of range|timeout') {
        Write-Host '[sdput] failed: 设备报错（见上方 sdput 行）' -ForegroundColor Red
        exit 1
    } else {
        Write-Host '[sdput] 未确认：设备没有回 CRC 结果' -ForegroundColor Red
        exit 1
    }

    # 6) 顺手确认卡上能被认成包
    Send-ConSlow "sd`r"
    $null = Read-Con 6000 'note'
    Write-Host ''
    Write-Host '[sdput] ok（卡上整包已写好并校验一致）' -ForegroundColor Green
    Write-Host "[sdput] next: 'sdupdate a|b|boot' 或用 sd 复核" -ForegroundColor Green
}
catch {
    Write-Host ("[sdput] failed: " + $_.Exception.Message) -ForegroundColor Red
    # 把设备最后说的话收上来，否则只能看到"未确认"这种二手结论
    try { $null = Read-Con 3000 $null } catch { }
    exit 1
}
finally {
    Start-Sleep -Milliseconds 200
    if ($con.IsOpen) { $con.Close() }
    if ($up.IsOpen) { $up.Close() }
}
