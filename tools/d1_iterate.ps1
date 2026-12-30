# D1 迭代脚本：编译模块 → 换入 APK → 签名 → 装 MuMu → 抓日志
# 用法: powershell -NoProfile -File tools\d1_iterate.ps1 [-SkipBuild] [-WaitSeconds 45]
param(
    [switch]$SkipBuild,
    [int]$WaitSeconds = 45
)
$ErrorActionPreference = 'Stop'
# Signing passphrase is NOT committed (this repo is public). It lives in an untracked
# local file beside this script. Create tools/keystore.local.ps1 containing one line:
#     $ARC_KEYPASS = '<passphrase>'
if (Test-Path "$PSScriptRoot\keystore.local.ps1") { . "$PSScriptRoot\keystore.local.ps1" }
if (-not $ARC_KEYPASS) { throw "missing tools/keystore.local.ps1 - set `$ARC_KEYPASS there" }
. (Join-Path $PSScriptRoot 'toolchain.ps1')
$ARC_TC = Resolve-ArcToolchain

$ADB    = 'D:\android-sdk\platform-tools\adb.exe'
$SERIAL = '127.0.0.1:16384'
$JAVA   = $ARC_TC.Java
$BT     = $ARC_TC.BuildTools
$REPO   = 'D:\vscode-Programs\ARC\vendor\ArcHelperModule'
$WORK   = 'E:\arc-work\d1'
$BUILD  = "$REPO\build\libs\arm64-v8a"

$env:ANDROID_NDK_HOME = 'D:\android-sdk\ndk\30.0.16248370'
$env:ANDROID_SDK_ROOT = 'D:\android-sdk'
$env:ANDROID_HOME     = 'D:\android-sdk'
$env:JAVA_HOME        = 'D:\jdk17-temurin\jdk-17.0.20.1+1'

function Step($msg) { Write-Host "`n=== $msg ===" -ForegroundColor Cyan }

# ---------- 1. 编译 ----------
if (-not $SkipBuild) {
    Step 'build.ps1 --rel'
    & "$REPO\build.ps1" --rel 2>&1 | Select-Object -Last 8
    if ($LASTEXITCODE -ne 0) { throw "build failed: $LASTEXITCODE" }
}
Get-ChildItem $BUILD | ForEach-Object { "  {0,-28} {1,10} bytes" -f $_.Name, $_.Length }

# ---------- 2. 换 .so ----------
Step 'repack: swap module .so'
$base = "$WORK\arcaea_practice_host_signed.apk"   # 已含 patch 过的 classes2.dex
$mid  = "$WORK\host_iter_unsigned.apk"
$out  = "$WORK\host_iter_signed.apk"
foreach ($f in @($mid, $out)) { if (Test-Path $f) { Remove-Item $f -Force } }
Copy-Item $base $mid

Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = [System.IO.Compression.ZipFile]::Open($mid, 'Update')
try {
    foreach ($n in @('libarc_helper.so', 'libshadowhook_nothing.so')) {
        $en = "lib/arm64-v8a/$n"
        $old = $zip.Entries | Where-Object { $_.FullName -eq $en }
        if ($old) { $old.Delete() }
        $src = Join-Path $BUILD $n
        $e = $zip.CreateEntry($en, [System.IO.Compression.CompressionLevel]::Optimal)
        $fs = [System.IO.File]::OpenRead($src); $os = $e.Open()
        $fs.CopyTo($os); $os.Dispose(); $fs.Dispose()
        "  replaced $en"
    }
} finally { $zip.Dispose() }

# ---------- 3. 签名 ----------
Step 'apksigner'
& $JAVA -jar "$BT\lib\apksigner.jar" sign `
    --ks $ARC_TC.Keystore --ks-pass "pass:$ARC_KEYPASS" --key-pass "pass:$ARC_KEYPASS" `
    --ks-key-alias arcpractice `
    --v1-signing-enabled true --v2-signing-enabled true --v3-signing-enabled true `
    --out $out $mid 2>&1 | Select-Object -Last 3
if ($LASTEXITCODE -ne 0) { throw "sign failed: $LASTEXITCODE" }

# ---------- 4. 安装 ----------
Step 'install'
& $ADB -s $SERIAL install -r -g $out 2>&1 | Select-Object -Last 2
if ($LASTEXITCODE -ne 0) { throw "install failed: $LASTEXITCODE" }

# ---------- 5. 重启并抓日志 ----------
Step 'relaunch + capture'
& $ADB -s $SERIAL shell "am force-stop moe.inf.arc" | Out-Null
& $ADB -s $SERIAL logcat -c
# monkey 会把统计信息写到 stderr 并非 0 退出；用 cmd 重定向吞掉，避免 Stop 策略中断
$null = cmd /c "`"$ADB`" -s $SERIAL shell monkey -p moe.inf.arc -c android.intent.category.LAUNCHER 1 >nul 2>&1"
Start-Sleep -Seconds $WaitSeconds

Step 'ArcHelper logcat'
& $ADB -s $SERIAL logcat -d -s ArcHelper 2>&1

Step 'process / crash check'
& $ADB -s $SERIAL shell "ps -A | grep moe.inf" 2>&1
& $ADB -s $SERIAL logcat -d 2>&1 |
    Select-String -Pattern 'FATAL EXCEPTION|signal 11|SIGSEGV|beginning of crash' |
    Select-Object -First 5 | ForEach-Object { $_.Line }
Write-Host "(no output above = no crash)"
