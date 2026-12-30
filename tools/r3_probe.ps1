# tools/r3_probe.ps1 -- tiny device helper for round-3 verification (ASCII only).
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\r3_probe.ps1 -Tag s1
#   ... -Tag s2 -Tap 1600,600 -Tap 2600,600
#   ... -Tag log -PullLog
param(
    [string]$Serial = '10.208.106.51:37219',
    [string]$Tag = 'shot',
    [string[]]$Tap = @(),
    [int]$WaitMs = 1500,
    [switch]$PullLog,
    [int]$BootWaitSec = 0
)
$ErrorActionPreference = 'Continue'
$adb = 'D:\android-sdk\platform-tools\adb.exe'
$Repo = Split-Path -Parent $PSScriptRoot
$Out = Join-Path $Repo 'evidence\b3-round3'
New-Item -ItemType Directory -Force -Path $Out | Out-Null

& $adb connect $Serial 2>&1 | Out-Null
Start-Sleep -Seconds 2

if ($BootWaitSec -gt 0) { Start-Sleep -Seconds $BootWaitSec }

foreach ($t in $Tap) {
    $parts = $t -split ','
    & $adb -s $Serial shell "input tap $($parts[0]) $($parts[1])" 2>&1 | Out-Null
    Write-Host "  tapped $t"
    Start-Sleep -Milliseconds $WaitMs
}

$remote = "/sdcard/r3_$Tag.png"
& $adb -s $Serial shell "screencap -p $remote" 2>&1 | Out-Null
$local = Join-Path $Out "$Tag.png"
& $adb -s $Serial pull $remote $local 2>&1 | Select-Object -Last 1
if (Test-Path $local) { Write-Host ("  shot: {0} ({1} bytes)" -f $local, (Get-Item $local).Length) }

if ($PullLog) {
    $logRoot = '/sdcard/Android/data/moe.inf.arc/files/ArcHelper/logs'
    $name = (& $adb -s $Serial shell "ls -t $logRoot | head -1") -replace "`r", ''
    Write-Host "  newest device log: $name"
    if ($name) {
        $dst = Join-Path $Out "$Tag.log"
        & $adb -s $Serial pull "$logRoot/$name" $dst 2>&1 | Select-Object -Last 1
        if (Test-Path $dst) {
            $txt = [System.Text.UTF8Encoding]::new($false, $false).GetString([System.IO.File]::ReadAllBytes($dst))
            $lines = $txt -split "`n"
            Write-Host ("  log lines: {0}" -f $lines.Count)
            $lines | Select-String -Pattern '按钮|自检|setCurrentPage|拦下|生成|删除|ERROR|FATAL' |
                Select-Object -Last 40 | ForEach-Object { "    " + $_.Line.Trim() }
        }
    }
}
$pid0 = (& $adb -s $Serial shell 'pidof moe.inf.arc') -join ''
Write-Host "  game pid: $pid0"
