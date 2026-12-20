# YMODEM-1K 串口发送（Windows 原生 SerialPort，不依赖第三方库）
#
#   .\scripts\ota-send.ps1 -Port COM6 -Bin .\build\update.bin
#   .\scripts\ota-send.ps1 -Port COM6 -Target boot          # 发 boot 整包（默认 build\boot_update.bin）
#
# 发的是**整包**（128 B 头 + payload + 签名），不是裸 .bin：
#   签名只能由上位机在打包时产生，boot 自己签名等于自己给自己开证明。
#   所以先 .\scripts\pack.ps1 生成 update.bin，再发它。
#
# 流程与 boot 侧 fml_ota.c 严格配对：
#   1. 先发触发字节（app = 'Y'，boot = 'B'）：boot 上电 400 ms 窗口 / 恢复模式都在等
#   2. 等 boot 擦完扇区回 'C'
#   3. 发块 0：数据 = "<文件名>\0<size> <ver> <build_id>\0"，boot 只认这三个数
#   4. 逐块发 1 KB，等 ACK；NAK/超时重发，最多 10 次
#   5. EOT -> 期望 NAK -> 再 EOT -> 期望 ACK + 'C'
#   6. 发空块 0 结束，等 ACK
#
# 注意：app 镜像必须与目标槽的链接基址匹配（A=0x08010000 / B=0x08080000），
# boot 包必须是链接在 0x08000000 的 boot.bin 打的包；
# 烧错目标不会报错，但新镜像一起来就 HardFault（绝对地址全错）。
param(
    [Parameter(Mandatory = $true)][string]$Port,
    [string]$Bin,
    [ValidateSet('app', 'boot')][string]$Target = 'app',
    [int]$Baud = 115200,
    [int]$Ver = 1,
    [int]$BuildId = 0,
    [int]$TimeoutMs = 15000,
    [switch]$NoTrigger
)
$ErrorActionPreference = 'Stop'

$SOH = 0x01; $STX = 0x02; $EOT = 0x04; $ACK = 0x06; $NAK = 0x15; $CAN = 0x18; $CRCCH = 0x43

# ------------------------------------------------------------------ CRC16
$CrcTable = New-Object 'uint16[]' 256
for ($i = 0; $i -lt 256; $i++) {
    $crc = [uint16]([uint16]$i -shl 8)
    for ($b = 0; $b -lt 8; $b++) {
        if (($crc -band 0x8000) -ne 0) { $crc = [uint16](([uint16]($crc -shl 1)) -bxor 0x1021) }
        else { $crc = [uint16]($crc -shl 1) }
    }
    $CrcTable[$i] = $crc
}

function Get-Crc16([byte[]]$data, [int]$len) {
    $crc = [uint16]0
    for ($i = 0; $i -lt $len; $i++) {
        $crc = [uint16](([uint16]($crc -shl 8)) -bxor $CrcTable[(($crc -shr 8) -bxor $data[$i]) -band 0xFF])
    }
    return $crc
}

# ------------------------------------------------------------------ 串口
if (-not $Bin) {
    $Bin = if ($Target -eq 'boot') { Join-Path (Split-Path -Parent $PSScriptRoot) 'build\boot_update.bin' }
           else { Join-Path (Split-Path -Parent $PSScriptRoot) 'build\update.bin' }
    if (-not (Test-Path $Bin)) { throw "默认包不存在：$Bin（先跑 .\scripts\pack.ps1 -Target $Target）" }
}
$BinPath = (Resolve-Path $Bin).Path
$Payload = [IO.File]::ReadAllBytes($BinPath)
$Name = [IO.Path]::GetFileName($BinPath)
if (-not $BuildId) { $BuildId = [int][DateTimeOffset]::UtcNow.ToUnixTimeSeconds() }

Write-Host ("[send] {0}: {1} bytes, ver={2}, build={3}" -f $Name, $Payload.Length, $Ver, $BuildId) -ForegroundColor Cyan

$sp = New-Object System.IO.Ports.SerialPort $Port, $Baud, 'None', 8, 'One'
$sp.ReadTimeout = $TimeoutMs
$sp.WriteTimeout = 3000
$sp.DtrEnable = $false
$sp.RtsEnable = $false
$sp.Open()
$sp.DiscardInBuffer()
$sp.DiscardOutBuffer()

function Read-Byte([int]$ms) {
    $sp.ReadTimeout = $ms
    try { return $sp.ReadByte() } catch { return -1 }
}

function Send-Bytes([byte[]]$bytes) {
    $sp.Write($bytes, 0, $bytes.Length)
}

# 等控制字节（ACK/NAK/CAN/'C'），其余 ASCII 日志直接忽略并顺带回显
function Wait-Ctrl([int]$ms) {
    $deadline = [DateTime]::UtcNow.AddMilliseconds($ms)
    $sb = New-Object System.Text.StringBuilder
    while ([DateTime]::UtcNow -lt $deadline) {
        $b = Read-Byte 200
        if ($b -lt 0) { continue }
        if ($b -in @($ACK, $NAK, $CAN, $CRCCH)) {
            if ($sb.Length -gt 0) { Write-Host ("[dev] " + $sb.ToString().TrimEnd()) -ForegroundColor DarkGray }
            return $b
        }
        if ($b -eq 10) { if ($sb.Length -gt 0) { Write-Host ("[dev] " + $sb.ToString().TrimEnd()) -ForegroundColor DarkGray; [void]$sb.Clear() } }
        elseif ($b -ge 32 -and $b -lt 127) { [void]$sb.Append([char]$b) }
    }
    if ($sb.Length -gt 0) { Write-Host ("[dev] " + $sb.ToString().TrimEnd()) -ForegroundColor DarkGray }
    return -1
}

function New-Frame([byte]$type, [byte]$seq, [byte[]]$data, [int]$len) {
    $frame = New-Object 'byte[]' ($len + 5)
    $frame[0] = $type
    $frame[1] = $seq
    $frame[2] = [byte](0xFF - $seq)
    [Array]::Copy($data, 0, $frame, 3, $len)
    $crc = Get-Crc16 $data $len
    $frame[$len + 3] = [byte](($crc -shr 8) -band 0xFF)
    $frame[$len + 4] = [byte]($crc -band 0xFF)
    return $frame
}

function Send-Block([byte]$seq, [byte[]]$data, [int]$len) {
    $frame = New-Frame $STX $seq $data $len
    for ($try = 1; $try -le 10; $try++) {
        Send-Bytes $frame
        $r = Wait-Ctrl $TimeoutMs
        if ($r -eq $ACK) { return $true }
        if ($r -eq $CAN) { throw '设备取消传输' }
        Write-Host ("[send] block {0} retry {1} (reply={2})" -f $seq, $try, $r) -ForegroundColor Yellow
    }
    return $false
}

try {
    # 1) 触发：连发触发字节三秒。boot 的 400 ms 窗口在复位后约 1 s 才开始，
    #    所以"先点脚本、再按复位"也能撞上——单发一次很容易落在窗口外。
    $TriggerByte = if ($Target -eq 'boot') { 0x42 } else { 0x59 }   # 'B' / 'Y'
    if (-not $NoTrigger) {
        Write-Host '[send] sending trigger for 3 s (press RESET now if the board is already running)...' -ForegroundColor Cyan
        $c = -1
        for ($i = 0; $i -lt 10; $i++) {
            Send-Bytes ([byte[]]@($TriggerByte))
            $c = Wait-Ctrl 300
            if ($c -eq $CRCCH) { break }
            if ($c -eq $CAN) { throw '设备取消传输' }
        }
    }

    if ($c -ne $CRCCH) {
        Write-Host '[send] waiting for erase + C ...' -ForegroundColor Cyan
        $c = Wait-Ctrl 60000
    }
    if ($c -eq -1) { throw '没等到 boot 的 C：确认串口线接的是本固件选定的升级口（默认 USART1 PA9/PA10，-Uart 3 的构建是 USART3 PC10/PC11）、波特率 115200、板子刚复位' }
    if ($c -ne $CRCCH) { throw ("期望 'C'(0x43)，收到 0x{0:X2}" -f $c) }

    # 2) 块 0：文件名 + 参数
    $hdrText = "{0}`0{1} {2} {3}`0" -f $Name, $Payload.Length, $Ver, $BuildId
    $hdr = New-Object 'byte[]' 1024
    $hdrBytes = [Text.Encoding]::ASCII.GetBytes($hdrText)
    [Array]::Copy($hdrBytes, 0, $hdr, 0, [Math]::Min($hdrBytes.Length, 1024))
    if (-not (Send-Block 0 $hdr 1024)) { throw '块 0 未被确认' }

    $c = Wait-Ctrl 5000
    if ($c -ne $CRCCH) { Write-Host ("[send] 块 0 后无 'C'（0x{0:X2}），按 ACK 直接发数据" -f $c) -ForegroundColor Yellow }

    # 3) 数据块
    $total = $Payload.Length
    $sent = 0
    $seq = [byte]1
    while ($sent -lt $total) {
        $n = [Math]::Min(1024, $total - $sent)
        $chunk = New-Object 'byte[]' 1024
        [Array]::Copy($Payload, $sent, $chunk, 0, $n)
        for ($i = $n; $i -lt 1024; $i++) { $chunk[$i] = 0x1A }   # 末块填充
        if (-not (Send-Block $seq $chunk 1024)) { throw ("块 {0} 十次重发仍失败" -f $seq) }
        $sent += $n
        $seq = [byte]($seq + 1)
        if (($sent % 8192) -eq 0 -or $sent -eq $total) {
            Write-Host ("[send] {0}/{1} ({2:N1}%)" -f $sent, $total, (100.0 * $sent / $total)) -ForegroundColor Gray
        }
    }

    # 4) EOT 握手：第一次期望 NAK，第二次期望 ACK + 'C'
    Send-Bytes ([byte[]]@($EOT))
    $r = Wait-Ctrl 5000
    if ($r -ne $NAK) { Write-Host ("[send] first EOT reply 0x{0:X2} (期望 0x15，继续)" -f $r) -ForegroundColor Yellow }
    Send-Bytes ([byte[]]@($EOT))
    $r = Wait-Ctrl 5000
    if ($r -ne $ACK) { throw ("第二次 EOT 未收到 ACK（收到 0x{0:X2}）" -f $r) }

    $c = Wait-Ctrl 5000
    if ($c -ne $CRCCH) { Write-Host ("[send] 结束阶段未收到 'C'（0x{0:X2}），仍发空块" -f $c) -ForegroundColor Yellow }

    # 5) 空块 0 收尾
    $null_hdr = New-Object 'byte[]' 1024
    Send-Bytes (New-Frame $STX 0 $null_hdr 1024)
    $r = Wait-Ctrl 10000
    if ($r -ne $ACK) { Write-Host ("[send] 空块未 ACK（0x{0:X2}）" -f $r) -ForegroundColor Yellow }

    # 6) 等设备打印校验结果
    Write-Host '[send] transfer done, waiting for device verify ...' -ForegroundColor Cyan
    $deadline = [DateTime]::UtcNow.AddSeconds(10)
    while ([DateTime]::UtcNow -lt $deadline) {
        $b = Read-Byte 500
        if ($b -lt 0) { continue }
        if ($b -eq 10) { continue }
        Write-Host ("[dev] " + [char]$b) -NoNewline -ForegroundColor DarkGray
    }
    Write-Host ''
    Write-Host '[send] ok' -ForegroundColor Green
}
catch {
    Write-Host ("[send] failed: " + $_.Exception.Message) -ForegroundColor Red
    try { Send-Bytes ([byte[]]@($CAN, $CAN)) } catch { }
    exit 1
}
finally {
    Start-Sleep -Milliseconds 200
    if ($sp.IsOpen) { $sp.Close() }
}
