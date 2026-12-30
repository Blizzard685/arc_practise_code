<#
  装机脚本 / install from the PC
  双击同目录的 install-phone.bat 即可，不需要单独打开本文件。
  Double-click install-phone.bat next to this file; you do not open this one yourself.
#>
param([string]$Serial = '')

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
# The package was built as UTF-8; a console still on codepage 936/437 would print the
# Chinese as garbage, so the console is switched to UTF-8 before anything is written.
try { [Console]::OutputEncoding = [System.Text.Encoding]::UTF8 } catch { }

function Say($zh, $en) { Write-Host ("  {0} / {1}" -f $zh, $en) }
function Step($m) { Write-Host ("`n=== {0} ===" -f $m) -ForegroundColor Cyan }

function Sha256($path) {
    $sha = [Security.Cryptography.SHA256]::Create()
    $fs = [IO.File]::OpenRead($path)
    try { $h = $sha.ComputeHash($fs) } finally { $fs.Dispose(); $sha.Dispose() }
    return ([BitConverter]::ToString($h) -replace '-', '').ToLowerInvariant()
}

# adb prints its daemon banner and install progress on stderr; with Stop that would
# abort the script, so every native call goes through here.
function RunNative {
    param([Parameter(ValueFromRemainingArguments = $true)][string[]]$Cmd)
    $old = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try { $text = (& $Cmd[0] @($Cmd[1..($Cmd.Count - 1)]) 2>&1 | ForEach-Object { "$_" }) -join "`n" }
    finally { $ErrorActionPreference = $old }
    return $text
}

Step '这一步在做什么 / what this does'
Say '它会把本文件夹里的安装包装到手机上' 'it installs the package that sits in this folder onto your phone'

$here = $PSScriptRoot
if (-not $here) { $here = Split-Path -Parent $MyInvocation.MyCommand.Path }
$apkItem = Get-ChildItem -LiteralPath $here -Filter '*.apk' | Select-Object -First 1
if (-not $apkItem) {
    Write-Host '这个文件夹里没有安装包，请先把它完整解压出来（不要在压缩软件里直接预览）。' -ForegroundColor Yellow
    Write-Host 'No package in this folder: extract the archive first instead of previewing it.'
    exit 1
}
Say '安装包' ("package: {0}" -f $apkItem.Name)
Say '大小' ("size: {0:N0} bytes" -f $apkItem.Length)

$sums = Join-Path $here 'CHECKSUMS.txt'
if (Test-Path -LiteralPath $sums) {
    $want = ''
    foreach ($line in (Get-Content -LiteralPath $sums)) {
        if ($line -match ('{0}.*SHA256=([0-9a-fA-F]{{64}})' -f [regex]::Escape($apkItem.Name))) { $want = $matches[1].ToLowerInvariant(); break }
    }
    if ($want) {
        Write-Host '  正在核对文件有没有坏（约 1 分钟）/ checking the file is intact, about a minute'
        $got = Sha256 $apkItem.FullName
        if ($got -ne $want) {
            Write-Host '这个安装包损坏了或被改过，别再往下装。请重新拿一份完整的文件夹。' -ForegroundColor Red
            Write-Host ("  got  {0}`n  want {1}" -f $got, $want)
            exit 1
        }
        Say '校验通过，文件完好' 'checksum ok, the file is intact'
    }
} else {
    Say '没找到 CHECKSUMS.txt，跳过核对' 'no CHECKSUMS.txt here, skipping the integrity check'
}

Step '找手机 / find your phone'
$adb = $null
$c = Get-Command adb.exe -ErrorAction SilentlyContinue
if ($c) { $adb = $c.Source }
if (-not $adb) {
    $cand = @()
    if ($env:LOCALAPPDATA) { $cand += (Join-Path $env:LOCALAPPDATA 'Android\Sdk\platform-tools\adb.exe') }
    if ($env:ANDROID_HOME) { $cand += (Join-Path $env:ANDROID_HOME 'platform-tools\adb.exe') }
    if ($env:ANDROID_SDK_ROOT) { $cand += (Join-Path $env:ANDROID_SDK_ROOT 'platform-tools\adb.exe') }
    foreach ($d in $cand) { if (Test-Path -LiteralPath $d) { $adb = $d; break } }
}
if (-not $adb) {
    Write-Host '电脑上没有 adb 工具，这条路走不通，但你还有更简单的办法：' -ForegroundColor Yellow
    Write-Host '把本文件夹里的安装包拷到手机里，用手指点开它，允许「安装未知来源应用」即可。'
    Write-Host 'No adb on this PC: copy the .apk to the phone and tap it there. That needs no PC tooling.'
    exit 1
}
Say 'adb' $adb

$listed = @((RunNative $adb 'devices') -split "`n" | Where-Object { $_ -match '\tdevice$' } | ForEach-Object { ($_ -split '\t')[0] })
if ($listed.Count -eq 0) {
    Write-Host '没有检测到已授权的手机。请连上数据线，在手机「开发者选项」里打开「USB 调试」，并在手机上点「允许」。' -ForegroundColor Yellow
    Write-Host 'No authorized phone: plug in the cable, enable Developer options -> USB debugging, then tap Allow.'
    exit 1
}
if ($listed.Count -gt 1 -and -not $Serial) {
    Write-Host ("检测到多台设备：{0}。请拔掉多余的，只留一部。/ several devices attached, keep only one" -f ($listed -join ', ')) -ForegroundColor Yellow
    exit 1
}
if ($Serial) { $target = $Serial } else { $target = $listed[0] }
Say '目标设备' "target: $target"

Step '安装 / installing'
Write-Host '  安装包很大，这一步可能要几分钟，屏幕看着像没动静是正常的。'
Write-Host '  The package is large; a quiet screen for a few minutes is normal.'
$text = RunNative $adb '-s' $target 'install' '-r' '--no-incremental' $apkItem.FullName
if ($text -match 'Success') {
    Say '安装成功' 'installed OK'
} elseif ($text -match 'USER_RESTRICTED') {
    Write-Host '手机拦住了安装：请在手机的「开发者选项」里同时打开「USB 调试（安全设置）」/「USB 安装」（小米/红米常见），再双击一次。' -ForegroundColor Yellow
    Write-Host 'The phone blocked it: also turn on "USB debugging (Security settings)" / "USB install" and run it again.'
    exit 1
} elseif ($text -match 'UPDATE_INCOMPATIBLE|signatures') {
    Write-Host '手机上已经装过一个同名但签名不同的 Arcaea，必须先卸载它才能装这个。' -ForegroundColor Yellow
    Write-Host '**卸载会删掉那个应用在本机的游戏进度**，请先确认账号已绑定、进度已同步。' -ForegroundColor Red
    Write-Host 'A differently-signed Arcaea is already installed and must be removed first -- that erases its local progress, so make sure your account is linked.'
    Write-Host ("  确认愿意承担这一步之后，再执行：adb -s {0} uninstall moe.inf.arc，然后重新双击本脚本" -f $target)
    exit 1
} else {
    Write-Host '安装没成功，原始输出如下。/ The install failed; raw output below.' -ForegroundColor Yellow
    Write-Host $text
    exit 1
}

Step '完成 / done'
Write-Host '打开手机上的 Arcaea，主菜单会出现「练习」。用法在本文件夹的 README.txt 里。'
Write-Host 'Open Arcaea: the menu now shows "Practice". The manual is README.txt in this folder.'
