# 构建 bootloader（Windows / PowerShell，不依赖 make）
#
#   .\scripts\build.ps1                 # 两份副本都出：boot-a.bin（48 KB 位）+ boot-b.bin（64 KB 位）
#   .\scripts\build.ps1 -Slot a         # 只出副本 A
#   .\scripts\build.ps1 -Slot b         # 只出副本 B
#   .\scripts\build.ps1 -Slot s0        # 只出 S0 跳板（0x08000000 + 16 KB）
#
# 为什么要两份镜像：副本 A 在 0x08004080、副本 B 在 0x08010080，向量表和字面池里
# 全是绝对地址，同一份源码必须按各自的基址链接两遍——和 runtime 的 A/B 槽同理。
# 收包时 boot 会验"Reset 落在目标副本自己的区间内"，拿错副本的包当场被拒。
#
# 串口分工是固定的，没有编译开关（见 bsl/bsl_board.h "串口分工"）：
#   USART1 PA9/PA10   控制台/日志，只出日志、只收命令，不搬升级数据
#   USART3 PC10/PC11  升级数据口，YMODEM 整包 / SD 预置包走这里
#
# 产物：build\boot-{a,b,s0}.{elf,bin,hex,map}
param(
    [ValidateSet('a', 'b', 'both', 's0')][string]$Slot = 'both'
)
$ErrorActionPreference = 'Stop'

$BootRoot = Split-Path -Parent $PSScriptRoot
$BuildDir = Join-Path $BootRoot 'build'
$Toolchain = 'D:\ExPrograms\DevelopTool\gcc-arm\bin'

function Resolve-Tool([string]$name) {
    $inPath = Get-Command $name -ErrorAction SilentlyContinue
    if ($inPath) { return $inPath.Source }
    $local = Join-Path $Toolchain "$name.exe"
    if (Test-Path $local) { return $local }
    throw "找不到 $name，请把 arm-none-eabi 工具链加入 PATH 或修改 `$Toolchain"
}

$Gcc     = Resolve-Tool 'arm-none-eabi-gcc'
$Objcopy = Resolve-Tool 'arm-none-eabi-objcopy'
$Size    = Resolve-Tool 'arm-none-eabi-size'

New-Item -ItemType Directory -Force -Path $BuildDir | Out-Null

$Sources = @(
    'apl\boot_main.c'
    'apl\boot_ind.c'
    'apl\boot_log.c'
    'apl\boot_update.c'
    'apl\boot_recovery.c'
    'bsl\bsl_board.c'
    'bsl\bsl_led.c'
    'bsl\bsl_time.c'
    'bsl\bsl_uart.c'
    'bsl\bsl_flash.c'
    'bsl\bsl_buzzer.c'
    'bsl\bsl_reset.c'
    'bsl\bsl_wdt.c'
    'bsl\bsl_eeprom.c'
    'bsl\bsl_pvd.c'
    'bsl\bsl_sd.c'
    'bsl\bsl_usb.c'
    'apl\boot_cli.c'
    'fml\fml_panic.c'
    'fml\fml_recov.c'
    'fml\fml_image.c'
    'fml\fml_meta.c'
    'fml\fml_ota.c'
    'fml\fml_ymodem.c'
    'fml\fml_jump.c'
    'fml\fml_sha256.c'
    'fml\fml_sign.c'
    'fml\fml_floor.c'
    'fml\fml_bootota.c'
    'fml\fml_bootslot.c'
    'fml\fml_sdupdate.c'
    'fml\fml_fat32.c'
    'hal\startup_stm32f429xx.s'
) | ForEach-Object { Join-Path $BootRoot $_ }

# ---- 功能宏配置：project\boot_defconfig -----------------------------------
# 所有编译期可调的宏集中在那一个文件里（NAME=VALUE，一行一条），这里读出来
# 转成 -D。对应头文件都写成 `#ifndef 默认值`，所以 defconfig 是唯一入口。
# 校验三件事，任何一条不合规直接停：格式不对、宏名不在白名单（拼错）、缺项。
$DefconfigPath = Join-Path $BootRoot 'project\boot_defconfig'
$DefconfigKeys = [ordered]@{
    BSL_LED_ACTIVE_HIGH        = 'LED 极性：0 低电平点亮 / 1 高电平点亮'
    BSL_BUZZER_ACTIVE_HIGH     = '蜂鸣器极性：1 = 高电平鸣叫'
    BSL_LOG_BAUD               = '控制台/日志口（USART1）波特率'
    BSL_UP_BAUD                = '升级数据口（USART3）波特率'
    BSL_BUZZER_ALARM_MAX_MS    = '故障报警最长鸣叫时间（ms），不得长鸣'
    FML_TRY_MAX                = '同一槽允许的连续启动尝试次数'
    FML_RECOV_MAX              = '连续进恢复模式上限，到了不再自动复位'
    FML_YMD_DATA_MAX           = 'YMODEM 数据段长度（1024 = 1K 包）'
    FML_YMD_RETRY_MAX          = 'YMODEM 单块重传上限'
    FML_SD_PKG_LBA             = 'SD 卡升级包裸块起始 LBA（512 B/块）'
    FML_SIGN_REQUIRE           = '1 = 必须验 HMAC-SHA256 签名'
}

function Read-Defconfig([string]$path) {
    if (-not (Test-Path -LiteralPath $path)) {
        throw "缺 $path：功能宏配置是编译必需项（git 里应该有，被删就从仓里恢复）"
    }
    $defs = [ordered]@{}
    $n = 0
    foreach ($raw in [IO.File]::ReadAllLines($path)) {
        $n++
        $line = $raw.Trim()
        if ($line -eq '' -or $line.StartsWith('#')) { continue }
        if ($line -notmatch '^([A-Z][A-Z0-9_]*)=(\d+)$') {
            throw ("boot_defconfig 第 {0} 行格式不对（要 NAME=VALUE，值为非负整数）：{1}" -f $n, $raw.Trim())
        }
        $k = $Matches[1]; $v = $Matches[2]
        if (-not $DefconfigKeys.Contains($k)) {
            throw ("boot_defconfig 第 {0} 行：未知宏 {1}（拼错了吗？可用的见文件头注释）" -f $n, $k)
        }
        if ($defs.Contains($k)) { throw ("boot_defconfig 第 {0} 行：{1} 重复定义" -f $n, $k) }
        $defs[$k] = $v
    }
    foreach ($k in $DefconfigKeys.Keys) {
        if (-not $defs.Contains($k)) {
            throw "boot_defconfig 缺 $k（$($DefconfigKeys[$k])）——缺项会让默认值偷偷生效，必须写全"
        }
    }
    return $defs
}

$FeatureCfg   = Read-Defconfig $DefconfigPath
$FeatureDefs  = @($FeatureCfg.Keys | ForEach-Object { "-D$_=$($FeatureCfg[$_])" })

$Cflags = @(
    '-mcpu=cortex-m4', '-mthumb', '-mfloat-abi=soft'
    '-std=c11', '-Os', '-g3', '-Wall', '-Wextra'
    '-ffunction-sections', '-fdata-sections'
    "-I$(Join-Path $BootRoot 'apl')"
    "-I$(Join-Path $BootRoot 'bsl')"
    "-I$(Join-Path $BootRoot 'fml')"
    "-I$(Join-Path $BootRoot 'hal')"
) + $FeatureDefs

Write-Host ("[build] defconfig: project\boot_defconfig（{0} 项）{1}" -f `
        $FeatureCfg.Count, (($FeatureCfg.Keys | ForEach-Object { "$_=$($FeatureCfg[$_])" }) -join ' '))

$LdFlags = @(
    '-mcpu=cortex-m4', '-mthumb', '-mfloat-abi=soft'
    '-nostartfiles', '-Wl,--gc-sections'
    '-specs=nano.specs', '-specs=nosys.specs'
    '-Wl,--no-warn-rwx-segments'
)

# 每个副本一个链接脚本、一个大小上限、一组产物名。
# 上限就是 fml_image.h 里声明的副本大小减 128 B 镜像头，超了 boot 就装不进自己的副本。
# 三份镜像共用 hal\stm32f429.ld，地址与长度由 --defsym 传进去（不带默认值，
# 漏传会直接链失败，不会静默放错地址）。
$LdScript = 'hal\stm32f429.ld'
$CopyDef = @{
    a = @{ Max = (48KB - 128); Base = 0x08004000; Origin = 0x08004080; Len = (48KB - 128); Name = 'A（S1-S3, 48 KB）' }
    b = @{ Max = (64KB - 128); Base = 0x08010000; Origin = 0x08010080; Len = (64KB - 128); Name = 'B（S4, 64 KB）' }
}

function Build-Copy([string]$copy) {
    $def  = $CopyDef[$copy]
    $ld   = Join-Path $BootRoot $LdScript
    $elf  = Join-Path $BuildDir "boot-$copy.elf"
    $bin  = Join-Path $BuildDir "boot-$copy.bin"
    $map  = Join-Path $BuildDir "boot-$copy.map"
    $mapArgs = @(
        "-Wl,--defsym,__FLASH_ORIGIN=0x{0:X8}" -f $def.Origin
        "-Wl,--defsym,__FLASH_LEN=$($def.Len)"
    )

    Write-Host "[build] compiling $($Sources.Count) sources for copy $copy ..." -ForegroundColor Cyan
    & $Gcc @Cflags @Sources @LdFlags @mapArgs "-T$ld" "-Wl,-Map=$map" -o $elf
    if ($LASTEXITCODE -ne 0) { throw "编译失败（copy $copy, exit $LASTEXITCODE）" }

    & $Objcopy -O binary $elf $bin
    & $Objcopy -O ihex   $elf (Join-Path $BuildDir "boot-$copy.hex")
    # size 的输出必须 Out-Host：留在管道里会被当成函数返回值，
    # 调用方拿到的就是"size 表格 + 路径"的数组
    & $Size $elf | Out-Host

    $len = (Get-Item $bin).Length
    Write-Host ("[build] boot-{0}.bin = {1} bytes / {2} B 上限（{3:P1}, 副本 {4}）" -f `
            $copy, $len, $def.Max, ($len / $def.Max), $def.Name)
    if ($len -gt $def.Max) {
        Write-Host "[build] ERROR: boot-$copy.bin 超过副本容量，收包会被判 TOOBIG" -ForegroundColor Red
        throw "boot image too large for copy $copy"
    }
    return $bin
}

$built = @{}
if ($Slot -in @('a', 'both')) { $built['a'] = Build-Copy 'a' }
if ($Slot -in @('b', 'both')) { $built['b'] = Build-Copy 'b' }

# ---- S0（0x08000000 + 16 KB）：跳板 ----------------------------------------
# 跳板是启动链的第一段，它的全部价值在于"boot 坏掉时它还能跑"，因此：
#   - 不 include boot 的任何一个头/源（bsl/fml/apl 一行都不用），串口、EEPROM、CRC
#     全部裸寄存器重写；源码在 apl\main.c，单独编译、单独链接。
#     注意它虽放在 apl 目录下，却**不在上面 $Sources 列表里**，不会被编进副本 A/B；
#   - 产物是 boot 的 bin 之一：build\boot-s0.bin（首 8 字节 = MSP + Reset）。
# 默认 -Slot both 只出 a/b，S0 只在 -Slot s0 时构建（S0 写入后由 WRP 冻结，平时不动）。
function Build-S0 {
    $src = Join-Path $BootRoot 'apl\main.c'
    $ld  = Join-Path $BootRoot $LdScript
    $elf = Join-Path $BuildDir 'boot-s0.elf'
    $bin = Join-Path $BuildDir 'boot-s0.bin'
    $map = Join-Path $BuildDir 'boot-s0.map'

    $s0Cflags = @(
        '-mcpu=cortex-m4', '-mthumb', '-mfloat-abi=soft'
        '-std=c11', '-Os', '-g3', '-Wall', '-Wextra', '-Werror'
        '-ffreestanding', '-fno-builtin', '-fno-common'
        '-ffunction-sections', '-fdata-sections'
        # main.c 的默认是正式形态；这里再显式钉一次，避免有人改了头注释就编出原型
        '-DJUMPER_PROTO=0', '-DJUMPER_JUMP=1'
    )
    $s0LdFlags = @(
        '-nostdlib', '-nostartfiles', '-Wl,--gc-sections', '-Wl,--no-warn-rwx-segments'
        # 共用 stm32f429.ld，这里钉住 S0 的地址/长度；入口名与 boot 不同，用 -e 覆盖 ENTRY()
        '-Wl,--defsym,__FLASH_ORIGIN=0x08000000', '-Wl,--defsym,__FLASH_LEN=16384'
        '-Wl,-e,reset_handler'
    )

    Write-Host "[build] compiling S0 (jumper) ..." -ForegroundColor Cyan
    & $Gcc @s0Cflags $src @s0LdFlags "-T$ld" "-Wl,-Map=$map" -lgcc -o $elf
    if ($LASTEXITCODE -ne 0) { throw "编译失败（S0, exit $LASTEXITCODE）" }

    & $Objcopy -O binary $elf $bin
    & $Size $elf | Out-Host

    # 复位时 CPU 从 0x08000000 取 MSP、+4 取 Reset；缺向量表就是一块砖，这里硬拦。
    $b = [IO.File]::ReadAllBytes($bin)
    $msp   = [BitConverter]::ToUInt32($b, 0)
    $reset = [BitConverter]::ToUInt32($b, 4)
    if (($msp -lt 0x20000000) -or ($msp -gt 0x20020000)) {
        throw ("S0 首字 0x{0:X8} 不是 SRAM 栈顶——向量表没放进来（检查 .isr_vector 段与 g_isr_vector）" -f $msp)
    }
    if (($reset -lt 0x08000000) -or ($reset -ge 0x08004000) -or (($reset -band 1) -eq 0)) {
        throw ("S0 Reset 0x{0:X8} 不在 S0 内或不是 Thumb 地址" -f $reset)
    }
    Write-Host ("[build] boot-s0.bin = {0} bytes（S0 16 KB 的 {1:P1}），向量表 ok: MSP=0x{2:X8} Reset=0x{3:X8}" -f `
            $b.Length, ($b.Length / 16KB), $msp, $reset) -ForegroundColor Green
}

if ($Slot -eq 's0') {
    Build-S0
    Write-Host "[build] ok -> $BuildDir\boot-s0.elf" -ForegroundColor Green
    return
}

Write-Host "[build] ok -> $BuildDir\boot-{a,b}.elf" -ForegroundColor Green

# 升级包与 boot.bin 的一致性检查（两种失败各有不同的后果）：
#   1) 包头声明的 size/crc 与当前 boot.bin 不同 → 包是上一轮打的"过期包"，
#      拷到卡上/串口发出去就会刷进旧固件（而且版本号可能还更高）；
#   2) 包头声明的 crc 与包内 payload 实测不符 → 包文件本身坏了/被改过。
function Get-Crc32([byte[]]$Bytes) {
    $tbl = New-Object 'uint32[]' 256
    for ($i = 0; $i -lt 256; $i++) {
        [uint32]$c = [uint32]$i
        for ($k = 0; $k -lt 8; $k++) {
            if ($c -band 1) { $c = [uint32]([int64]3988292384 -bxor ([int64]$c -shr 1)) }
            else { $c = [uint32]([int64]$c -shr 1) }
        }
        $tbl[$i] = $c
    }
    [int64]$acc = 4294967295
    foreach ($by in $Bytes) {
        $acc = [int64]$tbl[[int](($acc -bxor $by) -band 0xFF)] -bxor ([int64]$acc -shr 8)
    }
    return [uint32]([int64]$acc -bxor 4294967295)
}

$PkgNames = @{ a = 'boot_update_a.bin'; b = 'boot_update_b.bin' }
foreach ($copy in $built.Keys) {
    $Pkg = Join-Path $BuildDir $PkgNames[$copy]
    $Bin = $built[$copy]
    if (-not (Test-Path $Pkg)) { continue }

    $pb = [IO.File]::ReadAllBytes($Pkg)
    $pkgSize = [BitConverter]::ToUInt32($pb, 8)
    $pkgCrc  = [BitConverter]::ToUInt32($pb, 12)
    $pkgVer  = [BitConverter]::ToUInt16($pb, 6)
    $binLen  = (Get-Item $Bin).Length
    $binCrc  = Get-Crc32 ([IO.File]::ReadAllBytes($Bin))
    $plCrc   = Get-Crc32 ($pb[128..($pb.Length - 1)])

    if ($pkgCrc -ne $plCrc) {
        Write-Host ("[build] ERROR: build\{0} 自身损坏" -f $PkgNames[$copy]) -ForegroundColor Red
        Write-Host ("        包头 crc=0x{0:X8}，payload 实测 0x{1:X8}（重打：.\scripts\pack.ps1 -Target boot -Slot {2}）" -f `
                $pkgCrc, $plCrc, $copy) -ForegroundColor Red
    }
    elseif (($pkgSize -ne $binLen) -or ($pkgCrc -ne $binCrc)) {
        Write-Host ("[build] WARN: build\{0} 已过期" -f $PkgNames[$copy]) -ForegroundColor Yellow
        Write-Host ("        包内 v{0} size={1} crc=0x{2:X8}，当前 boot-{5}.bin size={3} crc=0x{4:X8} -> 重打：.\scripts\pack.ps1 -Target boot -Slot {5} -Ver <n>" -f `
                $pkgVer, $pkgSize, $pkgCrc, $binLen, $binCrc, $copy) -ForegroundColor Yellow
    }
    else {
        Write-Host ("[build] 升级包 boot_update_{5}.bin 与 boot-{5}.bin 一致（v{0}, crc=0x{1:X8}）" -f `
                $pkgVer, $pkgCrc, 0, 0, 0, $copy) -ForegroundColor DarkGray
    }
}