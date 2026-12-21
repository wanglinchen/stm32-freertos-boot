# YMODEM-1K 串口发送（Windows 原生 SerialPort，不依赖第三方库）
#
#   .\scripts\ota-send.ps1 -Port COM6 -Bin ..\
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
    # 控制台口（日志）：USART1。给了就顺带把日志搬上屏幕，不影响传输。
    [string]$ConPort = 'COM6',
    [int]$Ver = 0,          # 0 = 从包头读（推荐），>0 = 强制覆盖
    [int]$BuildId = 0,      # 0 = 从包头读
    [int]$TimeoutMs = 15000,
    [switch]$Force,         # 跳过设备的 floor 预检（boot 启动时的 floor 仍是最终闸门）
    [switch]$NoTrigger,
    # 用 OpenOCD 复位板子（DTR 没接 NRST 的 USB-TTL 必须用这个：本板 USART1 走 CH340 能靠 DTR，
    # USART3 走 FTDI 时 DTR 只到 FT232 自己的 RTS/DTR 脚，复位不了 MCU）。
    [ValidateSet('none', 'openocd')][string]$ResetVia = 'none'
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
    $bootRoot = Split-Path -Parent $PSScriptRoot
    $Bin = if ($Target -eq 'boot') {
        # boot 包在 boot\build；副本 A 的包是 boot_update_a.bin（pack.ps1 -Target boot -Slot a）
        Join-Path $bootRoot 'build\boot_update_a.bin'
    } else {
        # app 包跟它的来源 bin 一起放在 runtime 的 build 里
        Join-Path (Split-Path -Parent $bootRoot) 'runtime\build\userdebug\objects\target\bin\update.bin'
    }
    if (-not (Test-Path $Bin)) { throw "默认包不存在：$Bin（先跑 .\scripts\pack.ps1 -Target $Target）" }
}
$BinPath = (Resolve-Path $Bin).Path
$Payload = [IO.File]::ReadAllBytes($BinPath)
$Name = [IO.Path]::GetFileName($BinPath)

# 权威版本在包自己的 128 B 头里（magic 'BOOT' / img_ver@6 / size@8 / build_id@20）。
# 块 0 只是"声明"，设备要拿它判 floor；两边不一致会让设备误拒或误放，所以这里直接读包头。
$HdrVer = 0; $HdrBuild = 0; $HdrSize = 0
if ($Payload.Length -ge 128 -and [BitConverter]::ToUInt32($Payload, 0) -eq 0x544F4F42) {
    $HdrVer   = [int][BitConverter]::ToUInt16($Payload, 6)
    $HdrSize  = [int][BitConverter]::ToUInt32($Payload, 8)
    $HdrBuild = [int][BitConverter]::ToUInt32($Payload, 20)
}
if ($HdrVer -eq 0) { Write-Host '[send] 警告：包里没有合法的镜像头，按裸包发送（设备会拒）' -ForegroundColor Yellow }
if ($Ver -eq 0) { $Ver = if ($HdrVer -gt 0) { $HdrVer } else { 1 } }
elseif ($HdrVer -gt 0 -and $Ver -ne $HdrVer) {
    Write-Host ("[send] 警告：-Ver {0} 与包头 img_ver {1} 不一致，设备按 {0} 判 floor" -f $Ver, $HdrVer) -ForegroundColor Yellow
}
if (-not $BuildId) { $BuildId = if ($HdrBuild) { $HdrBuild } else { [int][DateTimeOffset]::UtcNow.ToUnixTimeSeconds() } }

Write-Host ("[send] {0}: {1} bytes, ver={2}, build={3}{4}" -f $Name, $Payload.Length, $Ver, $BuildId, $(if ($Force) { ' force=1' } else { '' })) -ForegroundColor Cyan

$sp = New-Object System.IO.Ports.SerialPort $Port, $Baud, 'None', 8, 'One'
$sp.ReadTimeout = $TimeoutMs
$sp.WriteTimeout = 3000
$sp.DtrEnable = $false
$sp.RtsEnable = $false
$sp.Open()
$sp.DiscardInBuffer()
$sp.DiscardOutBuffer()

# 日志口（可关）：只读，绝不往里写
$script:con = $null
if ($ConPort) {
    try {
        $script:con = New-Object System.IO.Ports.SerialPort $ConPort, $Baud, 'None', 8, 'One'
        $script:con.ReadTimeout = 0
        $script:con.DtrEnable = $false
        $script:con.RtsEnable = $false
        $script:con.Open()
        $script:con.DiscardInBuffer()
        Write-Host ("[send] log port {0} attached (USART1)" -f $ConPort) -ForegroundColor Gray
    } catch {
        Write-Host ("[send] log port {0} 打不开，只传数据：{1}" -f $ConPort, $_.Exception.Message) -ForegroundColor Yellow
        $script:con = $null
    }
}

# 串口已打开，再用调试器复位：这样 400 ms 窗口里的 'Y'/'B' 一定被本进程收到。
# 需要 openocd 在 PATH，或用 $env:OPENOCD_BIN / $env:OPENOCD_SCRIPTS 指定。
if ($ResetVia -eq 'openocd') {
    $ocd = if ($env:OPENOCD_BIN) { $env:OPENOCD_BIN } else { 'openocd' }
    $ocdArgs = @()
    if ($env:OPENOCD_SCRIPTS) { $ocdArgs += @('-s', $env:OPENOCD_SCRIPTS) }
    $ocdArgs += @('-f', 'interface/cmsis-dap.cfg', '-f', 'target/stm32f4x.cfg',
                  '-c', 'adapter speed 1000', '-c', 'init', '-c', 'reset run', '-c', 'shutdown')
    Write-Host '[send] resetting target via OpenOCD ...' -ForegroundColor Cyan
    # openocd 把横幅写到 stderr，在 $ErrorActionPreference='Stop' 下会被当异常，临时放宽
    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try { $null = & $ocd @ocdArgs 2>&1 } finally { $ErrorActionPreference = $prevEap }
    Start-Sleep -Milliseconds 150
}

function Read-Byte([int]$ms) {
    $sp.ReadTimeout = $ms
    try { return $sp.ReadByte() } catch { return -1 }
}

$script:devlog = New-Object System.Text.StringBuilder
function Write-Dev([string]$text) {
    [void]$script:devlog.Append($text).Append([char]10)
    Write-Host ("[dev] " + $text.TrimEnd()) -ForegroundColor DarkGray
}

# 日志在控制台口（USART1），数据在升级口（USART3）。给了 -ConPort 就把日志口
# 上收到的整行搬进日志/屏幕，否则只看到数据口上的握手字节。
$script:conLine = New-Object System.Text.StringBuilder
function Pump-Con {
    if ($null -eq $script:con) { return }
    while ($true) {
        $script:con.ReadTimeout = 0
        try { $b = $script:con.ReadByte() } catch { $b = -1 }
        if ($b -lt 0) { return }
        if ($b -eq 10) {
            if ($script:conLine.Length -gt 0) { Write-Dev $script:conLine.ToString(); [void]$script:conLine.Clear() }
        } elseif ($b -eq 13) {
            # 忽略
        } elseif ($b -ge 32 -and $b -lt 127) {
            [void]$script:conLine.Append([char]$b)
        }
    }
}

function Send-Bytes([byte[]]$bytes) {
    $sp.Write($bytes, 0, $bytes.Length)
}

# 等控制字节（ACK/NAK/CAN/'C'），其余 ASCII 日志直接忽略并顺带回显
function Wait-Ctrl([int]$ms) {
    $deadline = [DateTime]::UtcNow.AddMilliseconds($ms)
    $sb = New-Object System.Text.StringBuilder
    while ([DateTime]::UtcNow -lt $deadline) {
        Pump-Con
        $b = Read-Byte 200
        if ($b -lt 0) { continue }
        if ($b -in @($ACK, $NAK, $CAN, $CRCCH)) {
            if ($sb.Length -gt 0) { Write-Dev $sb.ToString() }
            return $b
        }
        if ($b -eq 10) { if ($sb.Length -gt 0) { Write-Dev $sb.ToString(); [void]$sb.Clear() } }
        elseif ($b -ge 32 -and $b -lt 127) { [void]$sb.Append([char]$b) }
    }
    if ($sb.Length -gt 0) { Write-Dev $sb.ToString() }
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
        # 内层：设备等块 0 期间会周期性发 'C'，这些 'C' 是"还没收到"，不能算本块失败；
        # 只有超时(-1)或 NAK 才重发。
        $skips = 0
        while ($true) {
            $r = Wait-Ctrl $TimeoutMs
            if ($r -eq $ACK) { return $true }
            if ($r -eq $CAN) { throw '设备取消传输（0x18）' }
            if ($r -eq $CRCCH -and $skips -lt 20) { $skips++; continue }
            break
        }
        if ($r -eq -1 -and $seq -gt 0) {
            Write-Host "[send] block $seq 等 ACK 超时（设备可能正在擦除），重发" -ForegroundColor Yellow
        } else {
            Write-Host ("[send] block {0} retry {1} (reply={2})" -f $seq, $try, $r) -ForegroundColor Yellow
        }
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
        Write-Host "[send] waiting for 'C' ..." -ForegroundColor Cyan
        $c = Wait-Ctrl 60000
    }
    if ($c -eq -1) { throw '没等到 boot 的 C：确认 -Port 接的是升级口 USART3（PC10/PC11，板上 FTDI = COM5），日志口 USART1 不承载升级数据；波特率 115200、板子刚复位' }
    if ($c -ne $CRCCH) { throw ("期望 'C'(0x43)，收到 0x{0:X2}" -f $c) }

    # 2) 块 0：文件名 + 参数（size ver build force）
    #    设备收到块 0 后会先判 floor、再擦除（约 1~4 s），才回 ACK——所以这里的等待
    #    超时必须够长，$TimeoutMs 默认 15 s。
    $forceFlag = if ($Force) { 1 } else { 0 }
    $hdrText = "{0}`0{1} {2} {3} {4}`0" -f $Name, $Payload.Length, $Ver, $BuildId, $forceFlag
    $hdr = New-Object 'byte[]' 1024
    $hdrBytes = [Text.Encoding]::ASCII.GetBytes($hdrText)
    [Array]::Copy($hdrBytes, 0, $hdr, 0, [Math]::Min($hdrBytes.Length, 1024))
    try {
        if (-not (Send-Block 0 $hdr 1024)) { throw '块 0 未被确认' }
    } catch {
        throw ("块 0 被设备拒绝：$($_.Exception.Message)（若上方有 [ota] reject，说明包版本低于 floor；真降级需在恢复模式执行 floor <n>）")
    }

    # 设备块 0 ACK 后不再发 'C'，直接发数据即可；这里只花 300 ms 把设备日志收上来
    $null = Wait-Ctrl 300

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

    # 6) 等设备打印校验结果（日志口）
    Write-Host '[send] transfer done, waiting for device verify ...' -ForegroundColor Cyan
    $deadline = [DateTime]::UtcNow.AddSeconds(12)
    while ([DateTime]::UtcNow -lt $deadline) {
        Pump-Con
        $null = Read-Byte 100
    }
    Pump-Con
    if ($script:conLine.Length -gt 0) { Write-Dev $script:conLine.ToString(); [void]$script:conLine.Clear() }
    Write-Host ''
    # 只有设备自己说"校验通过"才算成功；否则是"发完了但没人认"，不能报 ok
    $t = $script:devlog.ToString()
    if ($t -match '\[ota\] done:' -or $t -match 'sig=ok') {
        Write-Host '[send] ok（设备已确认校验通过）' -ForegroundColor Green
    } elseif ($t -match 'failed|reject|mismatch') {
        Write-Host '[send] failed: 设备拒绝了包（见上方 [ota] 行）' -ForegroundColor Red
        exit 1
    } else {
        Write-Host '[send] 未确认：设备没有回校验结果（大概率没进升级模式，检查复位/触发口）' -ForegroundColor Red
        exit 1
    }
}
catch {
    Write-Host ("[send] failed: " + $_.Exception.Message) -ForegroundColor Red
    try { Send-Bytes ([byte[]]@($CAN, $CAN)) } catch { }
    # 失败时把设备日志尾部再打一遍：CAN 之后的拒绝原因往往比握手字节晚到，
    # 必须把 COM6 里已到但还没读的字节抽出来（Pump-Con），光 sleep 不会读到
    Start-Sleep -Milliseconds 600
    try { Pump-Con } catch { }
    $tail = $script:devlog.ToString()
    if ($tail.Length -gt 0) {
        Write-Host '--- 设备日志尾部 ---' -ForegroundColor DarkGray
        ($tail -split "`n" | Select-Object -Last 10) | ForEach-Object {
            if ($_.Trim().Length -gt 0) { Write-Host ('[dev] ' + $_.TrimEnd()) -ForegroundColor DarkGray }
        }
    }
    exit 1
}
finally {
    # 设备在 CAN 之后还会补打一行拒绝原因（比如 -11 错副本），串口日志比 YMODEM 慢半拍，
    # 收太早会把关键证据截掉
    Start-Sleep -Milliseconds 800
    if ($sp.IsOpen) { $sp.Close() }
    if ($null -ne $script:con -and $script:con.IsOpen) { $script:con.Close() }
}
