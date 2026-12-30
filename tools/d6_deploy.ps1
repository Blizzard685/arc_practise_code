# D6 device deploy: swap module .so -> repack -> sign -> install -> push slice packs -> logcat
# NOTE: keep this file ASCII-only. PowerShell 5.1 reads BOM-less .ps1 as ANSI (GBK on this box),
# and a UTF-8 Chinese comment can swallow the following newline (seen: $GEN never got assigned).
# Usage: powershell -NoProfile -File tools\d6_deploy.ps1 [-Serial ad36ebcf] [-SkipInstall]
param(
    [string]$Serial = 'ad36ebcf',
    [switch]$SkipInstall,
    [int]$WaitSeconds = 60
)
$ErrorActionPreference = 'Stop'
# Signing passphrase is NOT committed (this repo is public). It lives in an untracked
# local file beside this script. Create tools/keystore.local.ps1 containing one line:
#     $ARC_KEYPASS = '<passphrase>'
if (Test-Path "$PSScriptRoot\keystore.local.ps1") { . "$PSScriptRoot\keystore.local.ps1" }
if (-not $ARC_KEYPASS) { throw "missing tools/keystore.local.ps1 - set `$ARC_KEYPASS there" }
. (Join-Path $PSScriptRoot 'toolchain.ps1')
$ARC_TC = Resolve-ArcToolchain

$ADB   = 'D:\android-sdk\platform-tools\adb.exe'
$JAVA  = $ARC_TC.Java
$BT    = $ARC_TC.BuildTools
$REPO  = 'D:\vscode-Programs\ARC\vendor\ArcHelperModule'
$BUILD = Join-Path $REPO 'build\libs\arm64-v8a'
$WORK  = 'E:\arc-work\d1'
$BASE  = Join-Path $WORK 'host_v3_signed.apk'
$GEN   = 'D:\arc-work\d6\gen'
$DEV   = '/sdcard/Android/data/moe.inf.arc/files/ArcHelper'

function Step($msg) { Write-Host "`n=== $msg ===" -ForegroundColor Cyan }

# adb writes its progress to stderr; with $ErrorActionPreference='Stop' that would
# abort the script, so every call goes through this helper, which stringifies
# both streams instead of raising.
function Adb {
    param([Parameter(ValueFromRemainingArguments = $true)][string[]]$AdbArgs)
    # PS 5.1 turns a native command's stderr into ErrorRecords, which the
    # script-wide Stop preference would escalate; relax it for this call only.
    $old = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $text = (& $ADB -s $Serial @AdbArgs 2>&1 | ForEach-Object { "$_" }) -join "`n"
    } finally {
        $ErrorActionPreference = $old
    }
    return $text
}

Step 'artifacts'
foreach ($f in (Get-ChildItem $BUILD)) {
    Write-Host ("  {0,-28} {1,10} bytes" -f $f.Name, $f.Length)
}
foreach ($f in (Get-ChildItem $GEN -File)) {
    Write-Host ("  {0,-34} {1,10} bytes" -f $f.Name, $f.Length)
}

if (-not $SkipInstall) {
    Step 'repack: swap module .so'
    $mid = Join-Path $WORK 'd6_unsigned.apk'
    $out = Join-Path $WORK 'd6_signed.apk'
    foreach ($f in @($mid, $out)) { if (Test-Path $f) { Remove-Item $f -Force } }
    Copy-Item $BASE $mid
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zip = [System.IO.Compression.ZipFile]::Open($mid, 'Update')
    try {
        # The practice panel lives in classes4.dex, which tools\ui_build.ps1 adds to
        # the APK. Rebuilding from $BASE without it silently removes the whole panel
        # (seen: the 练习 button disappeared after a .so-only deploy), so always
        # re-inject the dex that ui_build.ps1 produced.
        $dexSrc = 'D:\arc-work\ui\dex\classes.dex'
        if (Test-Path $dexSrc) {
            $oldDex = $zip.Entries | Where-Object { $_.FullName -eq 'classes4.dex' }
            if ($oldDex) { $oldDex.Delete() }
            $e = $zip.CreateEntry('classes4.dex', [System.IO.Compression.CompressionLevel]::Optimal)
            $fs = [System.IO.File]::OpenRead($dexSrc); $os = $e.Open()
            $fs.CopyTo($os); $os.Dispose(); $fs.Dispose()
            "  (re)added classes4.dex"
        } else {
            "  WARNING: $dexSrc missing -> practice panel will NOT load (run tools\ui_build.ps1 first)"
        }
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

    Step 'apksigner'
    & $JAVA -jar "$BT\lib\apksigner.jar" sign `
        --ks $ARC_TC.Keystore --ks-pass "pass:$ARC_KEYPASS" --key-pass "pass:$ARC_KEYPASS" `
        --ks-key-alias arcpractice `
        --v1-signing-enabled true --v2-signing-enabled true --v3-signing-enabled true `
        --out $out $mid 2>&1 | Select-Object -Last 3
    if ($LASTEXITCODE -ne 0) { throw "sign failed: $LASTEXITCODE" }

    Step 'verify apk contents'
    $vz = [System.IO.Compression.ZipFile]::OpenRead($out)
    try {
        $vz.Entries |
            Where-Object { $_.FullName -match '^(classes\d*\.dex|lib/arm64-v8a/libarc_helper\.so)$' } |
            Sort-Object FullName |
            ForEach-Object { "  {0,-34} {1,12:N0} B" -f $_.FullName, $_.Length }
        if (-not ($vz.Entries | Where-Object { $_.FullName -eq 'classes4.dex' })) {
            throw 'classes4.dex missing in signed APK -> practice panel would vanish'
        }
    } finally { $vz.Dispose() }

    Step 'install'
    $r = Adb install -r -g $out
    $r
    if ($r -notmatch 'Success') { throw "install failed" }
}

Step 'push generated packs'
Write-Host (Adb shell "mkdir -p $DEV/charts")
foreach ($f in (Get-ChildItem $GEN -Filter '*.zip')) {
    Write-Host (Adb push $f.FullName "$DEV/charts/")
}
Write-Host (Adb push (Join-Path $GEN 'packs.json') "$DEV/packs.json")

Step 'device state'
Write-Host (Adb shell "ls $DEV/charts/ | wc -l; ls -l $DEV/packs.json; cat $DEV/packs.json")

Step 'relaunch + capture'
Write-Host (Adb shell "am force-stop moe.inf.arc")
Write-Host (Adb logcat -c)
$null = cmd /c "`"$ADB`" -s $Serial shell monkey -p moe.inf.arc -c android.intent.category.LAUNCHER 1 >nul 2>&1"
Start-Sleep -Seconds $WaitSeconds

Step 'ArcHelper logcat'
Write-Host (Adb logcat -d -s ArcHelper)

Step 'crash check'
$crash = Adb logcat -d | Select-String -Pattern 'FATAL EXCEPTION|signal 11|SIGSEGV|beginning of crash|ANR in moe.inf.arc' | Select-Object -First 8
if ($crash) { $crash | ForEach-Object { Write-Host $_.Line } } else { Write-Host "(no crash / no ANR)" }
