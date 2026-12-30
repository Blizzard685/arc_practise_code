# 缂傛牞鐦х紒鍐х瘎闂堛垺婢橀惃?Java 娴狅絿鐖?-> classes4.dex閿涘苯鑻熸繅鐐剁箻鐎瑰じ瀵?APK
# 閻劍纭? powershell -NoProfile -File tools\ui_build.ps1 [-SkipInstall] [-SkipDex]
param(
    [switch]$SkipInstall,
    [switch]$SkipDex,
    [string]$Serial = 'ad36ebcf',
    [string]$Base = ''          # explicit base APK; skips the E: host drive entirely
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
$SRC    = 'D:\vscode-Programs\ARC\ui\java'
$WORK   = 'D:\arc-work\ui'
$CLASSES = Join-Path $WORK 'classes'
$DEXDIR  = Join-Path $WORK 'dex'
$HOSTAPK   = 'E:\arc-work\d1\host_v3_signed.apk'
$PREV_OUT  = Join-Path $WORK 'practice_signed.apk'   # previous signed build, usable as a base
# Fallback when the clean host APK (E: drive) is not mounted: repack over our own
# previous signed output. Safe only because the repack step below deletes any
# existing classes4.dex / lib entries before adding the fresh ones.
if ($Base -ne '') {
    if (-not (Test-Path $Base)) { throw "base APK not found: $Base" }
    Write-Host "using explicit base APK: $Base"
    $HOSTAPK = $Base
} elseif (-not (Test-Path $HOSTAPK)) {
    if (-not (Test-Path $PREV_OUT)) { throw "no host APK at $HOSTAPK and no fallback at $PREV_OUT" }
    Write-Warning "host APK missing ($HOSTAPK) -> repacking over previous output $PREV_OUT"
    $HOSTAPK = $PREV_OUT
}
$SO     = 'D:\vscode-Programs\ARC\vendor\ArcHelperModule\build\libs\arm64-v8a'
# 补丁字体（gen_custom_partners.py 产出）：目录里有同名 .otf 就替换进包，没有就不动。
$FONTDIR = Join-Path $WORK 'font_override\assets\Fonts'
$KEYSTORE = if (Test-Path 'D:\arc-work\keys\practice.keystore') { 'D:\arc-work\keys\practice.keystore' } else { 'E:\arc-work\d1\practice.keystore' }

# d8 闇€瑕?Java 11+锛岃€屾湰鏈哄叏灞€ JAVA_HOME 鎸囧悜 JDK 8锛堥渶姹傛柟鍏朵粬椤圭洰鍦ㄧ敤锛夈€?# 鍙湪**鏈剼鏈繘绋嬪唴**瑕嗙洊锛屼笉鍔ㄥ叏灞€鐜鍙橀噺锛堝洖褰掗」 R1-3锛夈€?$env:JAVA_HOME = 'D:\jdk17-temurin\jdk-17.0.20.1+1'

function Step($m) { Write-Host "`n=== $m ===" -ForegroundColor Cyan }

# Native tools (javac/d8/adb) write progress and warnings to stderr; with
# $ErrorActionPreference='Stop' PowerShell turns that into a terminating error,
# so every native call goes through this helper.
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

if (-not $SkipDex) {
    Step 'javac'
    Remove-Item $CLASSES -Recurse -Force -ErrorAction SilentlyContinue
    New-Item -ItemType Directory -Force -Path $CLASSES | Out-Null
    $sources = Get-ChildItem $SRC -Recurse -Filter '*.java' | ForEach-Object { $_.FullName }
    $javacArgs = @($JAVAC, '-source', '8', '-target', '8', '-classpath', $ANDROID_JAR,
                   '-encoding', 'UTF-8', '-d', $CLASSES) + $sources
    $log = RunNative @javacArgs
    ($log -split "`n" | Where-Object { $_ -match 'error|閿欒' }) | Select-Object -First 10
    if ($LASTEXITCODE -ne 0) { throw "javac failed:`n$log" }
    Write-Host "  javac OK ($($sources.Count) source files)"

    Step 'd8 -> classes4.dex'
    Remove-Item $DEXDIR -Recurse -Force -ErrorAction SilentlyContinue
    New-Item -ItemType Directory -Force -Path $DEXDIR | Out-Null
    $classFiles = Get-ChildItem $CLASSES -Recurse -Filter '*.class' | ForEach-Object { $_.FullName }
    $d8Args = @($JAVA, '-cp', "$BT\lib\d8.jar", 'com.android.tools.r8.D8',
                '--min-api', '24', '--lib', $ANDROID_JAR, '--output', $DEXDIR) + $classFiles
    $dlog = RunNative @d8Args
    if ($LASTEXITCODE -ne 0) { throw "d8 failed:`n$dlog" }
    Get-ChildItem $DEXDIR | ForEach-Object { "  {0} {1} bytes" -f $_.Name, $_.Length }
}

if (Test-Path $HOSTAPK) {
    Step 'repack: dex + module .so + 补丁字体'
    $mid = Join-Path $WORK 'practice_unsigned.apk'
    $out = $PREV_OUT
    # Delete only the scratch copy here. $out is the fallback base above, and it is
    # also apksigner's --out target (which overwrites), so removing it first would
    # destroy the last known-good APK when the host drive is unmounted.
    if (Test-Path $mid) { Remove-Item $mid -Force }
    Copy-Item $HOSTAPK $mid
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zip = [System.IO.Compression.ZipFile]::Open($mid, 'Update')
    try {
        $dexSrc = Join-Path $DEXDIR 'classes.dex'
        # Delete before adding: when the base is one of our own previous outputs the
        # entry exists already, and a duplicate zip entry would let Android pick the
        # stale one. (Mirrors the lib/ handling below.)
        $oldDex = $zip.Entries | Where-Object { $_.FullName -eq 'classes4.dex' }
        if ($oldDex) { $oldDex.Delete() }
        $entry = $zip.CreateEntry('classes4.dex', [System.IO.Compression.CompressionLevel]::Optimal)
        $fs = [System.IO.File]::OpenRead($dexSrc); $os = $entry.Open()
        $fs.CopyTo($os); $os.Dispose(); $fs.Dispose()
        "  added classes4.dex"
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
        # 字体补丁：官方那三份简体中文是裁过的子集，缺的字在屏上就是一个字宽的空白
        # （2026-10-26「大肥鱼」→「大 鱼」）。生成器只在真缺字时才产出文件，所以
        # "有就换、没有就不动"；换的时候保持 deflate，与官方那份同一种打包方式。
        if (Test-Path $FONTDIR) {
            foreach ($f in Get-ChildItem $FONTDIR -Filter '*.otf') {
                $en = "assets/Fonts/$($f.Name)"
                $old = $zip.Entries | Where-Object { $_.FullName -eq $en }
                if (-not $old) { Write-Warning "包里没有 $en，跳过补丁"; continue }
                $old.Delete()
                $e = $zip.CreateEntry($en, [System.IO.Compression.CompressionLevel]::Optimal)
                $fs = [System.IO.File]::OpenRead($f.FullName); $os = $e.Open()
                $fs.CopyTo($os); $os.Dispose(); $fs.Dispose()
                "  patched $en ($($f.Length) B)"
            }
        }
    } finally { $zip.Dispose() }

    Step 'apksigner'
    & $JAVA -jar "$BT\lib\apksigner.jar" sign `
        --ks $KEYSTORE --ks-pass "pass:$ARC_KEYPASS" --key-pass "pass:$ARC_KEYPASS" `
        --ks-key-alias arcpractice `
        --v1-signing-enabled true --v2-signing-enabled true --v3-signing-enabled true `
        --out $out $mid 2>&1 | Select-Object -Last 3
    if ($LASTEXITCODE -ne 0) { throw "sign failed" }

    # Payload gate: the APK we just signed must carry *this* build's module .so.
    # Round 27 shipped a stale libarc_helper.so (4,189,752 B = only 98's three art
    # PNGs) while build/libs held the 19 MB one with all 24 -> every static gate
    # passed, yet the seven new characters were not inside the package. The on-disk
    # .so is not proof of "it is in the APK"; this check is.
    Step 'check_apk_payload'
    $gateOut = RunNative 'python' (Join-Path $PSScriptRoot 'check_apk_payload.py') $out
    $gateOut
    if ($LASTEXITCODE -ne 0) { throw "payload gate failed: signed APK does not match the build" }

    # -SkipInstall = "只要一个能装的包，别碰设备"（设备离线时产出待装包用的就是这个）。
    # 它原来把整段重打包+签名也一起跳掉了，于是**什么包都没产出** —— 与
    # tools/ui_deploy_local.ps1 里对同名开关的描述不一致。
    if ($SkipInstall) {
        Write-Host "  signed APK ready: $out（-SkipInstall：不装机、不重启）"
        return
    }

    Step 'install'
    $adb = 'D:\android-sdk\platform-tools\adb.exe'
    $r = (& $adb -s $Serial install -r -g $out 2>&1 | ForEach-Object { "$_" }) -join "`n"
    $r
    if ($r -notmatch 'Success') { throw "install failed" }

    Step 'relaunch'
    $null = cmd /c "`"$adb`" -s $Serial shell am force-stop moe.inf.arc"
    $null = cmd /c "`"$adb`" -s $Serial shell monkey -p moe.inf.arc -c android.intent.category.LAUNCHER 1 >nul 2>&1"
    Write-Host "relaunched; wait ~40s then screenshot"
}
