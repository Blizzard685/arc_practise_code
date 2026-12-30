# tools/ui_deploy_local.ps1
#
# Same job as tools/ui_build.ps1 (javac -> d8 -> inject classes4.dex + the module .so into
# the host APK -> apksigner -> adb install -> relaunch), but every intermediate artefact
# stays INSIDE the repo (<repo>\.tmp\ui-build\).
#
# Why a second script (2026-10-07): the DSH file sandbox only allows writes under the
# session workspace (D:\vscode-Programs\ARC), while ui_build.ps1 stages in D:\arc-work\ui.
# Real failure seen on the device workflow:
#   "error writing ... D:\arc-work\ui\classes\com\arcpractice\AudioTools$Pcm.class"
# Reading D:\arc-work and E:\arc-work is still fine, so the host APK is read from there.
#
# NOTE: keep this file ASCII-only. Windows PowerShell 5.1 reads BOM-less .ps1 files as ANSI,
# which mangles non-ASCII comments (see ui_build.ps1) and can break parsing outright.
#
# Usage:
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\ui_deploy_local.ps1 -Serial <serial>
#   ... -SkipDex        repack+install only (skips javac/d8)
#   ... -SkipInstall    javac/d8/sign only, no device
param(
    [string]$Serial = '10.208.106.51:37219',
    [switch]$SkipInstall,
    [switch]$SkipDex,
    # Prefer an APK that already carries classes4.dex + the module .so (it installed OK on
    # 2026-10-06 22:16); fall back to the pristine host APK.
    [string]$BaseApk = 'D:\arc-work\ui\arc_v2base_a8e056e8.apk',
    [string]$FallbackHostApk = 'E:\arc-work\d1\host_v3_signed.apk'
)

$ErrorActionPreference = 'Stop'
# Signing passphrase is NOT committed (this repo is public). It lives in an untracked
# local file beside this script. Create tools/keystore.local.ps1 containing one line:
#     $ARC_KEYPASS = '<passphrase>'
if (Test-Path "$PSScriptRoot\keystore.local.ps1") { . "$PSScriptRoot\keystore.local.ps1" }
if (-not $ARC_KEYPASS) { throw "missing tools/keystore.local.ps1 - set `$ARC_KEYPASS there" }

$JAVA   = 'D:\jdk17-temurin\jdk-17.0.20.1+1\bin\java.exe'
$JAVAC  = 'D:\jdk17-temurin\jdk-17.0.20.1+1\bin\javac.exe'
$BT     = 'D:\android-sdk\build-tools\35.0.0'
$ANDROID_JAR = 'D:\android-sdk\platforms\android-35\android.jar'
$Repo   = Split-Path -Parent $PSScriptRoot
$SRC    = Join-Path $Repo 'ui\java'
$WORK   = Join-Path $Repo '.tmp\ui-build'
$CLASSES = Join-Path $WORK 'classes'
$DEXDIR  = Join-Path $WORK 'dex'
$SO     = Join-Path $Repo 'vendor\ArcHelperModule\build\libs\arm64-v8a'
$KEYSTORE = if (Test-Path 'D:\arc-work\keys\practice.keystore') { 'D:\arc-work\keys\practice.keystore' } else { 'E:\arc-work\d1\practice.keystore' }

$env:JAVA_HOME = 'D:\jdk17-temurin\jdk-17.0.20.1+1'

function Step($m) { Write-Host "`n=== $m ===" -ForegroundColor Cyan }

# Native tools write progress/warnings to stderr; with $ErrorActionPreference='Stop'
# PowerShell turns that into a terminating error, so every native call goes through here.
function RunNative {
    param([Parameter(ValueFromRemainingArguments = $true)][string[]]$Args)
    $old = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $text = (& $Args[0] @($Args[1..($Args.Count - 1)]) 2>&1 | ForEach-Object { "$_" }) -join "`n"
    } finally {
        $ErrorActionPreference = $old
    }
    return $text
}

New-Item -ItemType Directory -Force -Path $WORK | Out-Null

if (-not $SkipDex) {
    Step 'javac'
    Remove-Item $CLASSES -Recurse -Force -ErrorAction SilentlyContinue
    New-Item -ItemType Directory -Force -Path $CLASSES | Out-Null
    $sources = Get-ChildItem $SRC -Recurse -Filter '*.java' | ForEach-Object { $_.FullName }
    $javacArgs = @($JAVAC, '-source', '8', '-target', '8', '-classpath', $ANDROID_JAR,
                   '-encoding', 'UTF-8', '-d', $CLASSES) + $sources
    $log = RunNative @javacArgs
    if ($LASTEXITCODE -ne 0) { throw "javac failed:`n$log" }
    Write-Host "  javac OK ($($sources.Count) source files)"

    Step 'd8 -> classes.dex'
    Remove-Item $DEXDIR -Recurse -Force -ErrorAction SilentlyContinue
    New-Item -ItemType Directory -Force -Path $DEXDIR | Out-Null
    $classFiles = Get-ChildItem $CLASSES -Recurse -Filter '*.class' | ForEach-Object { $_.FullName }
    $d8Args = @($JAVA, '-cp', "$BT\lib\d8.jar", 'com.android.tools.r8.D8',
                '--min-api', '24', '--lib', $ANDROID_JAR, '--output', $DEXDIR) + $classFiles
    $dlog = RunNative @d8Args
    if ($LASTEXITCODE -ne 0) { throw "d8 failed:`n$dlog" }
    Get-ChildItem $DEXDIR | ForEach-Object { "  {0} {1} bytes" -f $_.Name, $_.Length }
}

# ⚠️⚠️ 2026-10-16 真机事故（我自己的部署错误，必须记住）：
#   原来这里写的是 `if (-not $SkipInstall)` —— 即 **`-SkipInstall` 会把 repack 一起跳过**，
#   只编译 dex、**不重新打 APK**。我把它当成"只跳过安装"，于是连续两次 `-SkipInstall`
#   之后又拿**旧的 APK** 去 install ⇒ 设备上跑的还是上一版（日志里出现已回退的代码字符串，
#   需求方看到的现象当然没变）。
#   ⇒ 语义改为：**repack 永远做**；`-SkipInstall` 只跳过最后那步 `adb install` + 重启。
if ($true) {
    Step 'repack: dex + module .so'
    $base = if (Test-Path $BaseApk) { $BaseApk } else { $FallbackHostApk }
    Write-Host "  base apk: $base"
    $mid = Join-Path $WORK 'practice_unsigned.apk'
    $out = Join-Path $WORK 'practice_signed.apk'
    foreach ($f in @($mid, $out)) { if (Test-Path $f) { Remove-Item $f -Force } }
    Copy-Item $base $mid
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zip = [System.IO.Compression.ZipFile]::Open($mid, 'Update')
    try {
        $dexSrc = Join-Path $DEXDIR 'classes.dex'
        # Delete same-named entries first: when the base APK is an already-assembled one
        # (practice_signed.apk) it already contains classes4.dex, and creating it again
        # yields DUPLICATE entries -> apksigner aborts with
        # "Multiple ZIP entries with the same name: classes4.dex" (hit in this round).
        foreach ($name in @('classes4.dex')) {
            $old = $zip.Entries | Where-Object { $_.FullName -eq $name }
            if ($old) { $old.Delete(); "  removed old $name" }
        }
        $entry = $zip.CreateEntry('classes4.dex', [System.IO.Compression.CompressionLevel]::Optimal)
        $fs = [System.IO.File]::OpenRead($dexSrc); $os = $entry.Open()
        $fs.CopyTo($os); $os.Dispose(); $fs.Dispose()
        "  wrote classes4.dex"
        foreach ($n in @('libarc_helper.so', 'libshadowhook_nothing.so')) {
            $en = "lib/arm64-v8a/$n"
            $old = $zip.Entries | Where-Object { $_.FullName -eq $en }
            if ($old) { $old.Delete() }
            $src = Join-Path $SO $n
            $e = $zip.CreateEntry($en, [System.IO.Compression.CompressionLevel]::Optimal)
            $fs = [System.IO.File]::OpenRead($src); $os = $e.Open()
            $fs.CopyTo($os); $os.Dispose(); $fs.Dispose()
            "  replaced $en"
        }
    } finally { $zip.Dispose() }

    Step 'apksigner'
    & $JAVA -jar "$BT\lib\apksigner.jar" sign `
        --ks $KEYSTORE --ks-pass "pass:$ARC_KEYPASS" --key-pass "pass:$ARC_KEYPASS" `
        --ks-key-alias arcpractice `
        --v1-signing-enabled true --v2-signing-enabled true --v3-signing-enabled true `
        --out $out $mid 2>&1 | Select-Object -Last 3
    if ($LASTEXITCODE -ne 0) { throw 'sign failed' }
    # Same payload gate as tools/ui_build.ps1: prove the signed APK carries *this*
    # build's module .so (round 27 shipped a stale one; see check_apk_payload.py).
    Step 'check_apk_payload'
    $gateOut = RunNative 'python' (Join-Path $PSScriptRoot 'check_apk_payload.py') $out
    $gateOut
    if ($LASTEXITCODE -ne 0) { throw 'payload gate failed: signed APK does not match the build' }
    Step 'APK 已重打并签名（即使 -SkipInstall 也会走到这里）'
}
if (-not $SkipInstall) {
    Step 'install'
    $adb = 'D:\android-sdk\platform-tools\adb.exe'
    # ⚠️ 2026-10-16：`adb install` 的**增量安装**在 3.7 GB 的 APK 上会卡死（实测卡 >8 分钟无输出）；
    #    加 `--no-incremental` 秒级完成。另外 MIUI 会弹"是否安装"，被拒时返回
    #    `INSTALL_FAILED_USER_RESTRICTED: Install canceled by user`（重试即过）。
    # adb writes "daemon not running; starting now" to stderr, and with
    # $ErrorActionPreference='Stop' that becomes a terminating error -> route it through
    # RunNative like every other native call here.
    $null = RunNative $adb connect $Serial
    Start-Sleep -Seconds 2
    $r = RunNative $adb -s $Serial install -r --no-incremental $out
    if ($r -notmatch 'Success') {
        Write-Host "  首次安装失败，重连后重试一次：$r"
        $null = RunNative $adb connect $Serial
        Start-Sleep -Seconds 3
        $r = RunNative $adb -s $Serial install -r --no-incremental $out
    }
    $r
    if ($r -notmatch 'Success') { throw 'install failed' }

    Step 'relaunch'
    $null = RunNative $adb -s $Serial shell am force-stop moe.inf.arc
    Start-Sleep -Seconds 2
    $null = RunNative $adb -s $Serial shell am start -n moe.inf.arc/low.moe.AppActivity
    Write-Host '  relaunched; wait ~40s then screenshot'
}
