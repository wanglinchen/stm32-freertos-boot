# 把升级整包写到 SD 卡的固定块号上（boot 的 SD 通道读这里）
#
#   .\scripts\sdcard.ps1 -List                                  # 列出物理磁盘，先认清是哪个盘号
#   .\scripts\sdcard.ps1 -Disk 2 -DryRun                        # 只检查包、打印将要写到哪
#   .\scripts\sdcard.ps1 -Disk 2 -Yes                           # 真写（需要管理员权限）
#   .\scripts\sdcard.ps1 -Disk 2 -Bin boot\build\boot_update_a.bin -Yes
#
# 为什么是"裸块"而不是拷文件：
#   boot 里没有文件系统（预算只剩约 9 KB），它按固定块号直接读卡。
#   所以包必须落在 `FML_SD_PKG_LBA`（默认 1024 = 512 KB 偏移）起的连续块上。
#   这个值的真源是 `project\boot_defconfig`：固件编译时就是用该值（build.ps1 转 -D），
#   本脚本也从同一处读，两边不会各自写一个数。
#
# 安全性：
#   1) 写的是**整个物理磁盘的原始扇区**，写错盘 = 把别的盘前 1 MB 覆盖掉。
#      所以默认只 -DryRun，真写必须显式 -Yes。
#   2) 写之前会先解析包头（magic / hdr_ver / size），不是有效包直接拒绝。
#   3) 写完会回读整段并比对 SHA256，不一致就报错（卡差/读卡器不稳会在这里暴露）。
#   4) 只覆盖 [LBA, LBA + 包长) 这一段，卡上其余内容不动（不新建分区表、不格式化）。
#   5) 落点 LBA 不是本脚本的参数自由项：默认取 project\boot_defconfig 的 FML_SD_PKG_LBA，
#      显式 -Lba 与它不同就直接拒绝（固件只读那一个位置）。
param(
    [switch]$List,
    [int]$Disk = -1,
    [string]$Bin = '',
    [int]$Lba = 0,          # 0 = 取 project\boot_defconfig 的 FML_SD_PKG_LBA；显式给值必须与它一致
    [switch]$Yes,
    [switch]$DryRun
)
$ErrorActionPreference = 'Stop'

$ImgMagic = 0x544F4F42   # 'BOOT'，小端
$HdrSize = 128
$BlockSize = 512

function Fail([string]$msg) {
    Write-Host "[sdcard] $msg" -ForegroundColor Red
    exit 1
}

# ---- 1) 列盘 ----
if ($List) {
    Get-Disk | Select-Object Number, FriendlyName, @{n = 'SizeGB'; e = { [math]::Round($_.Size / 1GB, 2) } },
        BusType, PartitionStyle, IsBoot, IsSystem | Format-Table -AutoSize | Out-String -Width 140 | Write-Host
    Write-Host "[sdcard] 选好盘号后用 -Disk <Number>；不确定就拔掉卡再 -List 对比一次" -ForegroundColor Yellow
    exit 0
}

if ($Disk -lt 0) { Fail '缺少 -Disk（先用 -List 查盘号）' }

# ---- 落点 LBA：与固件同源（project\boot_defconfig）----
# 固件里读卡用的就是这个常数（build.ps1 把 defconfig 转成 -D 编进去），脚本这边
# 若自己写一个数，两边迟早不一致：写进去的包躺在固件永远不读的块上，现象是
# "卡上明明有包，boot 却说没找到"。所以默认直接取，显式 -Lba 只允许与它相同。
$BootRoot = Split-Path -Parent $PSScriptRoot
$Defconfig = Join-Path $BootRoot 'project\boot_defconfig'
if (-not (Test-Path -LiteralPath $Defconfig)) {
    Fail "缺 $Defconfig：落点 LBA 的真源是它的 FML_SD_PKG_LBA（git 里有，被删就恢复）"
}
$cfgLba = $null
foreach ($raw in [IO.File]::ReadAllLines($Defconfig)) {
    if ($raw.Trim() -match '^FML_SD_PKG_LBA=(\d+)$') { $cfgLba = [int]$Matches[1] }
}
if ($null -eq $cfgLba) { Fail "boot_defconfig 里没有 FML_SD_PKG_LBA" }
if ($Lba -eq 0) {
    $Lba = $cfgLba
} elseif ($Lba -ne $cfgLba) {
    Fail ("-Lba {0} 与 boot_defconfig 的 FML_SD_PKG_LBA={1} 不一致：固件只从 {1} 起的块读包，写别处它永远找不到。要换落点请改 defconfig 并重编 boot（build.ps1 会校验 11 项齐不齐）" -f $Lba, $cfgLba)
}
if ($Lba -lt 1) { Fail "-Lba 必须 >= 1（分区表占 0~2047）" }

# ---- 2) 解析包 ----
if ([string]::IsNullOrEmpty($Bin)) {
    # app 包跟它的来源 bin 一起放在 runtime 的 build 里，boot\build 只放 boot 自己的产物
    $Bin = Join-Path (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)) 'runtime\build\userdebug\objects\target\bin\update.bin'
}
if (-not (Test-Path -LiteralPath $Bin)) { Fail "找不到包：$Bin" }
$Bin = (Resolve-Path -LiteralPath $Bin).Path
$bytes = [System.IO.File]::ReadAllBytes($Bin)
if ($bytes.Length -lt $HdrSize) { Fail "包太小（$($bytes.Length) B），不是整包：$Bin" }

$magic = [BitConverter]::ToUInt32($bytes, 0)
$hdrVer = [BitConverter]::ToUInt16($bytes, 4)
$imgVer = [BitConverter]::ToUInt16($bytes, 6)
$plSize = [BitConverter]::ToUInt32($bytes, 8)
$crc32 = [BitConverter]::ToUInt32($bytes, 12)
$sigAlg = [BitConverter]::ToUInt32($bytes, 24)

if ($magic -ne $ImgMagic) { Fail ("包头 magic = 0x{0:X8}，不是整包（要先跑 pack.ps1）" -f $magic) }
if ($hdrVer -ne 2) { Fail "hdr_ver = $hdrVer，当前只认 v2（旧包请重新 pack）" }
if ($plSize -eq 0) { Fail '包头 size = 0' }
if (($plSize + $HdrSize) -gt $bytes.Length) { Fail "包头 size=$plSize 比文件（$($bytes.Length) B）还大" }
if (($plSize + $HdrSize) -ne $bytes.Length) {
    Write-Host ("[sdcard] 提示：文件 {0} B，头里 size={1}（尾部多 {2} B 会被忽略）" -f `
            $bytes.Length, $plSize, ($bytes.Length - $plSize - $HdrSize)) -ForegroundColor Yellow
}
$imgSize = $HdrSize + $plSize
$needBytes = [math]::Ceiling($imgSize / $BlockSize) * $BlockSize

Write-Host ("[sdcard] 包：v{0} payload={1} B 总计={2} B crc32=0x{3:X8} sig={4}" -f `
        $imgVer, $plSize, $imgSize, $crc32, $(if ($sigAlg -eq 1) { 'HMAC-SHA256' } else { 'NONE' }))

# ---- 3) 目标盘检查 ----
$d = Get-Disk -Number $Disk -ErrorAction SilentlyContinue
if (-not $d) { Fail "没有 0 号以外这样的磁盘：$Disk（用 -List 看现有盘号）" }
if ($d.IsBoot -or $d.IsSystem) { Fail "磁盘 $Disk 是系统盘（$($d.FriendlyName)），拒绝写入" }
$offset = [int64]$Lba * $BlockSize
$end = $offset + $needBytes
Write-Host ("[sdcard] 目标：Disk {0} {1} {2} GB {3}" -f $d.Number, $d.FriendlyName,
    [math]::Round($d.Size / 1GB, 2), $d.PartitionStyle)
Write-Host ("[sdcard] 写入区间：[{0}, {1}) = LBA {2}（boot_defconfig 的 FML_SD_PKG_LBA），共 {3} 块" -f $offset, $end, $Lba, ($needBytes / $BlockSize))
if ($end -gt $d.Size) { Fail "包比磁盘剩余空间大（需要 $needBytes B，盘只有 $($d.Size - $offset) B 可用）" }
# 落点不能撞到任何一个分区：撞了就会把 FAT32 的 BPB/目录一起覆盖掉
foreach ($pt in (Get-Partition -DiskNumber $Disk -ErrorAction SilentlyContinue)) {
    if (($pt.Offset -lt $end) -and (($pt.Offset + $pt.Size) -gt $offset)) {
        $msg = "落点 LBA {0} 撞到分区 {1}（分区起始 LBA {2}）：继续写会覆盖文件系统，已拒绝。改用文件方式（把 RUNTIME.BIN 拷进根目录）或换 -Lba" -f `
            $Lba, $pt.PartitionNumber, [int]($pt.Offset / $BlockSize)
        Fail $msg
    }
}

if ($DryRun) {
    Write-Host '[sdcard] -DryRun：只检查，不写盘' -ForegroundColor Yellow
    exit 0
}
if (-not $Yes) {
    Write-Host '[sdcard] 未加 -Yes，不写盘。确认盘号无误后重跑并加 -Yes' -ForegroundColor Yellow
    exit 2
}

$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) { Fail '写物理磁盘需要管理员权限：请用“以管理员身份运行”的 PowerShell' }

# ---- 4) 写 ----
$path = "\\.\PhysicalDrive$Disk"
$fs = $null
$sw = [Diagnostics.Stopwatch]::StartNew()
try {
    $fs = New-Object System.IO.FileStream($path, [System.IO.FileMode]::Open,
        [System.IO.FileAccess]::ReadWrite, [System.IO.FileShare]::ReadWrite)
    $fs.Seek($offset, [System.IO.SeekOrigin]::Begin) | Out-Null
    $fs.Write($bytes, 0, $imgSize)
    $pad = $needBytes - $imgSize
    if ($pad -gt 0) { $fs.Write((New-Object byte[] $pad), 0, $pad) }
    $fs.Flush($true)
}
finally {
    if ($fs) { $fs.Dispose() }
}
Write-Host ("[sdcard] 写完，用时 {0:N2} s" -f $sw.Elapsed.TotalSeconds)

# ---- 5) 回读比对 ----
$readBack = New-Object byte[] $imgSize
$fs2 = New-Object System.IO.FileStream($path, [System.IO.FileMode]::Open,
    [System.IO.FileAccess]::Read, [System.IO.FileShare]::ReadWrite)
try {
    $fs2.Seek($offset, [System.IO.SeekOrigin]::Begin) | Out-Null
    $got = 0
    while ($got -lt $imgSize) {
        $n = $fs2.Read($readBack, $got, $imgSize - $got)
        if ($n -le 0) { break }
        $got += $n
    }
    if ($got -ne $imgSize) { Fail "回读只拿到 $got / $imgSize B" }
}
finally { $fs2.Dispose() }

$sha = [Security.Cryptography.SHA256]::Create()
$h1 = [BitConverter]::ToString($sha.ComputeHash($bytes[0..($imgSize - 1)]))
$h2 = [BitConverter]::ToString($sha.ComputeHash($readBack))
if ($h1 -ne $h2) { Fail "回读校验失败：$h1 != $h2（换卡或换读卡器再试）" }
Write-Host "[sdcard] 回读校验通过 sha256=$($h1.Substring(0, 23))..." -ForegroundColor Green
Write-Host '[sdcard] 卡已就绪：插到板上，恢复模式敲 `sd` 看是否认到，再 `sdupdate a|b`' -ForegroundColor Green
