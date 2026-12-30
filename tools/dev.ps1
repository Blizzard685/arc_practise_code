# One entry point for the whole build: submodules -> native .so -> symbol audit ->
# dex/repack/sign -> (optionally) install on the phone.
# 一条命令跑完全部构建；默认不碰设备（要装机加 -Deploy）。
#
#   tools\dev.ps1                       # 只构建，产出待装包
#   tools\dev.ps1 -Base <host.apk>      # 官方宿主 APK 不在默认位置时指定
#   tools\dev.ps1 -Deploy -Serial <ip:port|usb-serial>
param(
    [switch]$Deploy,
    [switch]$NativeOnly,
    [switch]$SkipNative,
    [string]$Base = '',
    [string]$Serial = 'ad36ebcf'
)
$ErrorActionPreference = 'Stop'
$Repo = Split-Path -Parent $PSScriptRoot
$Module = Join-Path $Repo 'vendor\ArcHelperModule'
$Libs = Join-Path $Module 'build\libs\arm64-v8a'

function Step($m) { Write-Host "`n=== $m ===" -ForegroundColor Cyan }

# Native toolchains chatter on stderr; with Stop that becomes a terminating error.
function RunNative {
    param([Parameter(ValueFromRemainingArguments = $true)][string[]]$Cmd)
    $old = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try { $text = (& $Cmd[0] @($Cmd[1..($Cmd.Count - 1)]) 2>&1 | ForEach-Object { "$_" }) -join "`n" }
    finally { $ErrorActionPreference = $old }
    Write-Host $text
    return $text
}

if (-not (Test-Path -LiteralPath (Join-Path $Module 'src'))) {
    Step 'git submodule update --init --recursive'
    RunNative 'git' '-C' $Repo 'submodule' 'update' '--init' '--recursive' | Out-Null
    if ($LASTEXITCODE -ne 0) { throw 'submodule init failed' }
}

if (-not $SkipNative) {
    Step 'native build (Android NDK)'
    RunNative 'powershell' '-NoProfile' '-ExecutionPolicy' 'Bypass' '-File' (Join-Path $Module 'build.ps1') '--rel' | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "native build failed (exit $LASTEXITCODE)" }

    # The release build strips build/libs/*.so, and a stripped library has no undefined
    # symbols left to audit -- the check has to run on the unstripped object.
    $so = Join-Path $Module 'build\obj\local\arm64-v8a\libarc_helper.so'
    if (-not (Test-Path -LiteralPath $so)) { $so = Join-Path $Libs 'libarc_helper.so' }
    if (-not (Test-Path -LiteralPath $so)) { throw "no libarc_helper.so under $Libs" }
    Step 'linked-symbol audit'
    RunNative 'python' (Join-Path $Module 'scripts\verify_linked_symbols.py') $so | Out-Null
    if ($LASTEXITCODE -ne 0) { throw 'symbol audit failed: the .so would resolve differently on device' }
    if ($NativeOnly) { Step 'done (-NativeOnly)'; Write-Host "  $so"; return }
}

Step 'java -> dex -> repack -> sign'
$ui = Join-Path $Repo 'tools\ui_build.ps1'
if ($Deploy) {
    if ($Base) { RunNative 'powershell' '-NoProfile' '-ExecutionPolicy' 'Bypass' '-File' $ui '-Serial' $Serial '-Base' $Base | Out-Null }
    else { RunNative 'powershell' '-NoProfile' '-ExecutionPolicy' 'Bypass' '-File' $ui '-Serial' $Serial | Out-Null }
} else {
    if ($Base) { RunNative 'powershell' '-NoProfile' '-ExecutionPolicy' 'Bypass' '-File' $ui '-SkipInstall' '-Base' $Base | Out-Null }
    else { RunNative 'powershell' '-NoProfile' '-ExecutionPolicy' 'Bypass' '-File' $ui '-SkipInstall' | Out-Null }
}
if ($LASTEXITCODE -ne 0) { throw "ui build failed (exit $LASTEXITCODE)" }

Step '结果 / result'
Write-Host ("  {0}" -f (Join-Path $Repo 'vendor\ArcHelperModule\build\libs\arm64-v8a\libarc_helper.so'))
if ($Deploy) { Write-Host '  已装机并重启，等约 40 秒再看屏幕。/ installed and relaunched; give it ~40s before judging the screen.' }
else { Write-Host '  包已产出但未装机（要装请加 -Deploy -Serial <设备>）。/ package built but not installed: add -Deploy -Serial <device>.' }
