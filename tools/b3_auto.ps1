# B3-UI 排错自动化：截图 / 点击 / 抓日志 / 崩溃监测
#
# 用法（PowerShell）：
#   .\b3_auto.ps1 -Shot                    # 截一张图，存到 out\shot.png
#   .\b3_auto.ps1 -Tap 1068 2400          # 在 (x,y) 点一下
#   .\b3_auto.ps1 -Swipe 1068 2400 1068 1200 300
#   .\b3_auto.ps1 -Log                     # 打印最新模块日志里的 B3-UI 行
#   .\b3_auto.ps1 -Crash                   # 打印最新 tombstone 摘要（若有新的）
#   .\b3_auto.ps1 -WaitB3 -TimeoutSec 60   # 轮询等 B3-UI 新读数出现
#
# 说明：
#   * 设备默认用无线序列号；用 -Serial 覆盖。
#   * 屏幕 2136x3200（已实测 wm size）。
#   * 之所以自己写而不是用现成工具：本项目只需要"截图+点击+抓日志"三件事，
#     且要能在没有 root、没有额外 APK 的条件下跑。

param(
    [string]$Serial = '10.208.106.51:43699',
    [switch]$Shot,
    [int[]]$Tap = @(),
    [int[]]$Swipe = @(),
    [switch]$Log,
    [switch]$Crash,
    [switch]$WaitB3,
    [int]$TimeoutSec = 60,
    [string]$OutDir = "$PSScriptRoot\out"
)

$ErrorActionPreference = 'Continue'
$ADB = 'D:\android-sdk\platform-tools\adb.exe'
$LogRoot = '/sdcard/Android/data/moe.inf.arc/files/ArcHelper/logs'
$TombRoot = '/data/tombstones'

if (-not (Test-Path $OutDir)) { New-Item -ItemType Directory -Path $OutDir -Force | Out-Null }

function Adb { param([string[]]$Args) & $ADB -s $Serial @Args 2>&1 }

function Get-LatestLog {
    (Adb @('shell', "ls -t $LogRoot | head -1")) | Where-Object { $_ -match '\.log' } | Select-Object -First 1
}

function Show-B3 {
    $log = Get-LatestLog
    if (-not $log) { Write-Host '拿不到日志文件名'; return }
    Write-Host "日志: $log"
    Adb @('shell', "grep -a -nE 'B3-UI' $LogRoot/$log | tail -20")
}

if ($Shot) {
    $path = Join-Path $OutDir 'shot.png'
    & $ADB -s $Serial exec-out screencap -p > $path
    $len = (Get-Item $path).Length
    Write-Host "截图: $path ($len 字节)"
}

if ($Tap.Count -eq 2) {
    Write-Host "点击 ($($Tap[0]), $($Tap[1]))"
    Adb @('shell', "input tap $($Tap[0]) $($Tap[1])")
}

if ($Swipe.Count -eq 5) {
    Write-Host "滑动 ($($Swipe -join ', '))"
    Adb @('shell', "input swipe $($Swipe[0]) $($Swipe[1]) $($Swipe[2]) $($Swipe[3]) $($Swipe[4])")
}

if ($Log) { Show-B3 }

if ($Crash) {
    Write-Host '=== 最新 tombstone ==='
    $t = (Adb @('shell', "ls -t $TombRoot/tombstone_* 2>/dev/null | grep -v pb | head -1"))
    if ($t) {
        Write-Host "文件: $t"
        Adb @('shell', "grep -a -E 'pid:|name:|signal |fault addr|Cause:' $t | head -5")
        Adb @('shell', "grep -a -A6 'backtrace:' $t | head -8")
    } else { Write-Host '（无）' }
    Write-Host '=== 进程 ==='
    Adb @('shell', 'pidof moe.inf.arc || echo NO_PROCESS')
}

if ($WaitB3) {
    $deadline = (Get-Date).AddSeconds($TimeoutSec)
    $before = ((Show-B3) | Measure-Object).Count
    while ((Get-Date) -lt $deadline) {
        Start-Sleep -Seconds 5
        $now = ((Show-B3) | Measure-Object).Count
        if ($now -gt $before) { Write-Host '检测到 B3-UI 新读数：'; Show-B3; break }
    }
    if ((Get-Date) -ge $deadline) { Write-Host "等待超时（${TimeoutSec}s）" }
}
