# B3-UI 自动化验证闭环：自己启动 → 推进到主菜单 → 抓日志/截图
#
# 目的：**不再让需求方反复手动验收**。除了"锁屏密码"这类必须人做的，
# 其余（唤醒、启动、模拟点击推进、截图、读日志、判崩溃）全部自动完成。
#
# 用法：
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\b3_verify.ps1
#   powershell ... -File tools\b3_verify.ps1 -Tag after_fix
#
# 产出：tools\re-notes\verify-<Tag>\ 下的截图与日志摘录

param(
    [string]$Serial = '10.208.106.51:43699',
    [string]$Tag = 'run',
    [int]$BootWaitSec = 40,
    [int]$LoginWaitSec = 60
)

$ErrorActionPreference = 'Continue'
$ADB = 'D:\android-sdk\platform-tools\adb.exe'
$Root = Split-Path -Parent $PSScriptRoot
$Out = Join-Path $Root "tools\re-notes\verify-$Tag"
New-Item -ItemType Directory -Path $Out -Force | Out-Null
$LogRoot = '/sdcard/Android/data/moe.inf.arc/files/ArcHelper/logs'
$GameLogRoot = "D:\arc-work\ui"
$shot = Join-Path $Out 'shot.png'

function Sh([string]$cmd) { & $ADB -s $Serial shell $cmd 2>&1 }

Write-Host "=== [1/6] 唤醒 + 解锁 + 启动游戏 ==="
Sh 'input keyevent KEYCODE_WAKEUP' | Out-Null
Start-Sleep -Seconds 2
Sh 'wm dismiss-keyguard' | Out-Null
Start-Sleep -Seconds 1
Sh 'input swipe 1600 1800 1600 400 300' | Out-Null   # 上滑解锁（横屏）
Start-Sleep -Seconds 2
Sh 'am start -n moe.inf.arc/low.moe.AppActivity' | Out-Null

Write-Host "=== [2/6] 等启动 + 反复尝试推进到主菜单 ==="
Start-Sleep -Seconds $BootWaitSec

function Menu-Reached {
    $lg = (Sh "ls -t $LogRoot | head -1") | Where-Object { $_ -match '\.log' } | Select-Object -First 1
    if (-not $lg) { return $false }
    $n = Sh "grep -a -c '已在游戏里插入我们自己的节点' $LogRoot/$lg"
    if (-not $n) { return $false }
    return ([int]$n -gt 0)
}

$taps = @(@(1600, 1070), @(1600, 1400), @(1600, 1700), @(1068, 1600),
          @(1600, 800), @(2400, 1070), @(800, 1070))
$deadline = (Get-Date).AddSeconds($LoginWaitSec)
$round = 0
while ((Get-Date) -lt $deadline) {
    $round++
    foreach ($t in $taps) {
        Sh "input tap $($t[0]) $($t[1])" | Out-Null
        Start-Sleep -Seconds 2
    }
    Write-Host "  第 $round 轮点击完成"
    if (Menu-Reached) { Write-Host '  已到主菜单（检测到插入成功）'; break }
    Start-Sleep -Seconds 8
}
Start-Sleep -Seconds 5

Write-Host "=== [5/6] 截图 ==="
Sh "screencap -p /sdcard/b3v.png" | Out-Null
& $ADB -s $Serial pull /sdcard/b3v.png $shot 2>&1 | Out-Null
if (Test-Path $shot) { Write-Host ("  截图: {0} ({1} 字节)" -f $shot, (Get-Item $shot).Length) }

Write-Host "=== [6/6] 收集日志 ==="
$logName = (Sh "ls -t $LogRoot | head -1") | Where-Object { $_ -match '\.log' } | Select-Object -First 1
if ($logName) {
    $b3 = Sh "grep -a -E 'B3-UI' $LogRoot/$logName"
    $b3 | Out-File -Encoding UTF8 (Join-Path $Out 'b3ui.txt')
    Write-Host "  B3-UI 行数: $(($b3 | Measure-Object).Count)  -> $Out\b3ui.txt"
    $b3 | Select-Object -Last 14 | ForEach-Object { Write-Host "  $_" }
}

$crash = (& $ADB -s $Serial logcat -b crash -d 2>&1 | Select-String -Pattern 'Fatal signal|Cause:|>>> ')
if ($crash) {
    Write-Host '  ❌ 检测到崩溃：'
    $crash | Select-Object -First 8 | ForEach-Object { Write-Host "    $_" }
    $crash | Out-File -Encoding UTF8 (Join-Path $Out 'crash.txt')
} else {
    Write-Host '  ✅ 崩溃缓冲为空（本次没崩）'
}

$pid0 = (Sh 'pidof moe.inf.arc') -join ''
if ($pid0) { Write-Host "  进程: $pid0" } else { Write-Host '  进程: NO_PROCESS' }
Write-Host "产出目录: $Out"
