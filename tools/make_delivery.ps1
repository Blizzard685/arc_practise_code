<#
  make_delivery.ps1 -- assembles 成品\vN, the folder that gets zipped and handed to another person.

  用法 / usage
    powershell -NoProfile -ExecutionPolicy Bypass -File tools\make_delivery.ps1 -Apk <path.apk> -Version 1
    # -Version 1 makes 成品\v1; the same command with -Version 2 makes the next one.

  It writes exactly five things into the folder and nothing else, so the 需求方's own
  generated charts and logs can never ride along with a release.
#>
param(
    [Parameter(Mandatory = $true)][string]$Apk,
    [Parameter(Mandatory = $true)][int]$Version,
    [string]$OutRoot = '',
    [string]$ApkName = '',
    [string]$Readme = '',
    [string]$ExpectSha256 = '',
    [string]$Provenance = '',
    [switch]$Zip
)

$ErrorActionPreference = 'Stop'
try { [Console]::OutputEncoding = [System.Text.Encoding]::UTF8 } catch { }

function Sha256($path) {
    $sha = [Security.Cryptography.SHA256]::Create()
    $fs = [IO.File]::OpenRead($path)
    try { $h = $sha.ComputeHash($fs) } finally { $fs.Dispose(); $sha.Dispose() }
    return ([BitConverter]::ToString($h) -replace '-', '').ToLowerInvariant()
}
function Say($m) { Write-Host "  $m" }

$repoRoot = Split-Path -Parent $PSScriptRoot
if (-not $OutRoot) { $OutRoot = Join-Path $repoRoot '成品' }
if (-not $ApkName) { $ApkName = "Arcaea_practice_v$Version.apk" }
if (-not $Readme) {
    $mine = Join-Path $PSScriptRoot "delivery\readme-v$Version.txt"
    if (Test-Path -LiteralPath $mine) { $Readme = $mine } else { $Readme = (Join-Path $PSScriptRoot 'delivery\readme-v1.txt') }
}
foreach ($p in @(@{ k = 'source apk'; v = $Apk }, @{ k = 'readme'; v = $Readme })) {
    if (-not (Test-Path -LiteralPath $p.v -PathType Leaf)) { throw ("找不到{0}：{1}" -f $p.k, $p.v) }
}

$src = (Resolve-Path -LiteralPath $Apk).Path
$destDir = Join-Path $OutRoot "v$Version"
New-Item -ItemType Directory -Force -Path $destDir | Out-Null

Write-Host "`n=== 1. source / 源文件 ===" -ForegroundColor Cyan
$srcBytes = (Get-Item -LiteralPath $src).Length
$srcSha = Sha256 $src
Say ("file   : {0}" -f $src)
Say ("size   : {0:N0} bytes" -f $srcBytes)
Say ("sha256 : {0}" -f $srcSha)
if ($ExpectSha256) {
    if ($srcSha -ne $ExpectSha256.ToLowerInvariant()) {
        throw ("源文件不是预期那一份：sha256 不符（want {0} / got {1}）。这通常是构建又被覆盖了。" -f $ExpectSha256, $srcSha)
    }
    Say 'provenance check passed / 确认就是要交付的那一份'
}

Write-Host "`n=== 2. apk -> $destDir ===" -ForegroundColor Cyan
$destApk = Join-Path $destDir $ApkName
if ((Test-Path -LiteralPath $destApk) -and ((Sha256 $destApk) -eq $srcSha)) {
    Say 'already in place, identical / 已在位且字节一致，跳过复制'
} else {
    $tmp = "$destApk.tmp"
    if (Test-Path -LiteralPath $tmp) { Remove-Item -LiteralPath $tmp -Force }
    $t0 = Get-Date
    [IO.File]::Copy($src, $tmp, $true)
    $got = Sha256 $tmp
    if ($got -ne $srcSha -or (Get-Item -LiteralPath $tmp).Length -ne $srcBytes) {
        Remove-Item -LiteralPath $tmp -Force
        throw ("复制过程中字节变了：{0} != {1}，已丢弃副本" -f $got, $srcSha)
    }
    if (Test-Path -LiteralPath $destApk) { Remove-Item -LiteralPath $destApk -Force }
    Move-Item -LiteralPath $tmp -Destination $destApk
    Say ("copied and re-hashed in {0:N0} s / 复制后重新哈希通过" -f ((Get-Date) - $t0).TotalSeconds)
}

Write-Host "`n=== 3. docs and installer / 说明书与装机脚本 ===" -ForegroundColor Cyan
$d = Join-Path $PSScriptRoot 'delivery'
$copies = @(
    @{ from = $Readme;                                     to = 'README.txt' },
    @{ from = (Join-Path $d 'install-phone.ps1');          to = 'install-phone.ps1' },
    @{ from = (Join-Path $d 'install-phone.bat');          to = 'install-phone.bat' }
)
foreach ($c in $copies) {
    if (-not (Test-Path -LiteralPath $c.from -PathType Leaf)) { throw ("缺少交付模板：{0}" -f $c.from) }
    $target = Join-Path $destDir $c.to
    $bytes = [IO.File]::ReadAllBytes($c.from)
    [IO.File]::WriteAllBytes($target, $bytes)
    Say ("{0}  {1:N0} B" -f $c.to, $bytes.Length)
}
$ps1 = [IO.File]::ReadAllBytes((Join-Path $destDir 'install-phone.ps1'))
if (-not ($ps1[0] -eq 239 -and $ps1[1] -eq 187 -and $ps1[2] -eq 191)) {
    throw 'install-phone.ps1 丢了 UTF-8 BOM，中文 PowerShell 会读成乱码，先修 tools\delivery 里的模板'
}
Say 'install-phone.ps1 keeps its UTF-8 BOM / 编码头完好'

Write-Host "`n=== 4. CHECKSUMS.txt ===" -ForegroundColor Cyan
$lines = New-Object System.Collections.Generic.List[string]
$lines.Add('CHECKSUMS / 文件清单与校验')
$lines.Add('')
$lines.Add('This folder is a complete delivery copy. Every file below must match the size and')
$lines.Add('SHA256 written here. If a file differs, the copy was damaged in transit -- get a new')
$lines.Add('one instead of installing it.')
$lines.Add('本文件夹是一份完整交付。下面每个文件的大小和 SHA256 都必须对上；对不上说明这份')
$lines.Add('拷贝已经损坏，请重新拿一份，不要安装。')
$lines.Add('')
if ($Provenance) { $lines.Add("PROVENANCE / 这一份的来历: $Provenance") }
$lines.Add('')
$lines.Add('Check one file / 单独核对某个文件（cmd 自带，不需要装任何东西）:')
$lines.Add(("  certutil -hashfile {0} SHA256" -f $ApkName))
$lines.Add('')
$rows = @()
foreach ($name in @($ApkName, 'README.txt', 'install-phone.ps1', 'install-phone.bat')) {
    $p = Join-Path $destDir $name
    $rows += , @(("{0}  {1:N0} bytes  SHA256={2}" -f $name, (Get-Item -LiteralPath $p).Length, (Sha256 $p)))
}
foreach ($r in $rows) { $lines.Add($r) }
$lines.Add('')
$sumsPath = Join-Path $destDir 'CHECKSUMS.txt'
$text = ($lines -join "`r`n") + "`r`n"
[IO.File]::WriteAllText($sumsPath, $text, (New-Object System.Text.UTF8Encoding($true)))
Say ("CHECKSUMS.txt  {0:N0} B" -f (Get-Item -LiteralPath $sumsPath).Length)

Write-Host ("`n=== 5. folder / 成品\v{0} 现在的内容 ===" -f $Version) -ForegroundColor Cyan
$total = 0
foreach ($f in (Get-ChildItem -LiteralPath $destDir -File | Sort-Object Length -Descending)) {
    $total += $f.Length
    Say ("{0,-24} {1,16:N0} B" -f $f.Name, $f.Length)
}
Say ("{0,-24} {1,16:N0} B" -f 'TOTAL', $total)
if ($Zip) {
    Write-Host "`n=== 6. zip / 压成一只文件发人 ===" -ForegroundColor Cyan
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zipPath = Join-Path $OutRoot ("v{0}.zip" -f $Version)
    $tmpZip  = "$zipPath.tmp"
    if (Test-Path -LiteralPath $tmpZip) { Remove-Item -LiteralPath $tmpZip -Force }
    # Entry names must use FORWARD slashes. [IO.Compression.ZipFile]::CreateFromDirectory
    # writes '\' on Windows, and a recipient who extracts with anything but Explorer then
    # ends up with files literally named "v1\Arcaea_practice_v1.apk" instead of a folder.
    $sw = [Diagnostics.Stopwatch]::StartNew()
    $za = [System.IO.Compression.ZipFile]::Open($tmpZip, 'Create')
    try {
        foreach ($f in (Get-ChildItem -LiteralPath $destDir -File | Sort-Object Name)) {
            $e = $za.CreateEntry(("v{0}/{1}" -f $Version, $f.Name), [System.IO.Compression.CompressionLevel]::Optimal)
            $fs = [IO.File]::OpenRead($f.FullName); $os = $e.Open()
            $fs.CopyTo($os); $os.Dispose(); $fs.Dispose()
            Say ("+ v{0}/{1}  {2:N0} B" -f $Version, $f.Name, $f.Length)
        }
    } finally { $za.Dispose() }
    $sw.Stop()

    # Read the APK back out of the archive itself -- proof the compression did not move a byte.
    $ra = [System.IO.Compression.ZipFile]::OpenRead($tmpZip)
    try {
        $en = $ra.Entries | Where-Object { $_.FullName -eq ("v{0}/{1}" -f $Version, $ApkName) }
        if (-not $en) { throw ("zip 里找不到条目 v{0}/{1}" -f $Version, $ApkName) }
        $es = $en.Open()
        $readBack = ([BitConverter]::ToString(([Security.Cryptography.SHA256]::Create()).ComputeHash($es)) -replace '-', '').ToLowerInvariant()
        $es.Dispose()
        if ($readBack -ne $srcSha) { throw ("从 zip 回读的 APK 哈希不符：{0} != {1}" -f $readBack, $srcSha) }
        Say 'APK read back out of the zip matches / 从压缩包里读回来哈希一致'
    } finally { $ra.Dispose() }
    if (Test-Path -LiteralPath $zipPath) { Remove-Item -LiteralPath $zipPath -Force }
    Move-Item -LiteralPath $tmpZip -Destination $zipPath
    Say ("{0}  {1:N0} B  ({2:N0} s)" -f (Split-Path $zipPath -Leaf), (Get-Item -LiteralPath $zipPath).Length, $sw.Elapsed.TotalSeconds)
    Write-Host "`nSend this one file; the recipient extracts it and double-clicks install-phone.bat." -ForegroundColor Green
    Write-Host '把这一只文件发出去，对方解压后双击 install-phone.bat。'
} else {
    Write-Host "`nZip this whole folder and send it; the recipient only needs to extract it." -ForegroundColor Green
    Write-Host '把整个文件夹压缩后发出去，对方解压即可使用。'
}
