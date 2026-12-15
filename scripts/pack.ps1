# 把应用 .bin 打包成 bootloader 可识别的升级包（128 字节头 + payload）
#
#   .\scripts\pack.ps1 -Bin ..\runtime\build\runtime.bin
#   .\scripts\pack.ps1 -Bin ..\runtime\build\runtime.bin -Out .\build\update.bin -Ver 2
#
# 输出默认写到 .\build\update.bin；烧到 staging 区用 .\scripts\flash.ps1 -Mode update
param(
    [Parameter(Mandatory = $true)][string]$Bin,
    [string]$Out,
    [int]$Ver = 1,
    [int]$BuildId = 0
)
$ErrorActionPreference = 'Stop'

$BootRoot = Split-Path -Parent $PSScriptRoot
$Tool     = Join-Path $BootRoot 'tools\mkupdate.py'
$Python   = (Get-Command python -ErrorAction SilentlyContinue).Source
if (-not $Python) { $Python = 'D:\ExPrograms\DevelopTool\Python314\python.exe' }
if (-not (Test-Path $Python)) { throw '找不到 python，请确认已安装或修改本脚本里的 $Python' }

$Bin = (Resolve-Path $Bin).Path
if (-not $Out) {
    New-Item -ItemType Directory -Force -Path (Join-Path $BootRoot 'build') | Out-Null
    $Out = Join-Path $BootRoot 'build\update.bin'
}
if (-not $BuildId) { $BuildId = [int][DateTimeOffset]::UtcNow.ToUnixTimeSeconds() }

& $Python $Tool $Bin -o $Out --ver $Ver --build-id $BuildId
if ($LASTEXITCODE -ne 0) { throw '打包失败' }

Write-Host "[pack] 校验:" -ForegroundColor Cyan
& $Python $Tool $Out --dump
Write-Host "[pack] 烧到 staging 区: .\scripts\flash.ps1 -Mode update" -ForegroundColor Green
