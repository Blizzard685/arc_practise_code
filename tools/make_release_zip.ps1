# Build the distributable container for one APK, in a single pass:
#   zip (README.txt + CHECKSUMS.txt + the APK stored) -> size-split volumes -> SHA256SUMS.txt
#   -> re-attach the volumes and prove the hash matches the original zip.
# A host APK is ~3.4 GiB, which is over both the git file limit and the 2 GiB per-asset
# release limit, so it has to ship as volumes and be re-joined by the fetch script.
# ASCII-only on purpose: Windows PowerShell 5.1 reads BOM-less .ps1 as ANSI.
param(
    [Parameter(Mandatory = $true)][string]$Apk,
    [Parameter(Mandatory = $true)][string]$Readme,
    [Parameter(Mandatory = $true)][string]$OutDir,
    [string]$Name = 'arc_infinite_v1',
    [int]$SplitSizeMB = 1850,
    [switch]$SkipReattachCheck
)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem

function Get-Sha256([string]$path) {
    $sha = [System.Security.Cryptography.SHA256]::Create()
    $fs = [System.IO.File]::OpenRead($path)
    try { $hash = $sha.ComputeHash($fs) } finally { $fs.Dispose(); $sha.Dispose() }
    return ([System.BitConverter]::ToString($hash) -replace '-', '').ToLowerInvariant()
}

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$OutDir = (Resolve-Path -LiteralPath $OutDir).Path
$zip    = Join-Path $OutDir "$Name.zip"
$sw = [System.Diagnostics.Stopwatch]::StartNew()
$apkItem = Get-Item -LiteralPath $Apk
Write-Host ("apk      : {0:N0} bytes" -f $apkItem.Length)

Write-Host 'hashing the apk (this doubles as the package identity check)...'
$apkSha = Get-Sha256 $Apk
Write-Host ("apk sha256 : {0}" -f $apkSha)

$checksums = @(
    'Arcaea_practice_v1.apk  SHA256=' + $apkSha,
    ('size  ' + $apkItem.Length + ' bytes'),
    ('built ' + $apkItem.LastWriteTime.ToString('yyyy-MM-dd HH:mm:ss')),
    '',
    'Verify after extraction:  certutil -hashfile Arcaea_practice_v1.apk SHA256'
) -join "`r`n"

# Stage next to the destination: a same-volume rename is instant, and the system
# temp drive may not have 3.4 GiB free.
$tmp = "$zip.tmp"
if (Test-Path -LiteralPath $tmp) { Remove-Item -LiteralPath $tmp -Force }
try {
    $za = [System.IO.Compression.ZipFile]::Open($tmp, [System.IO.Compression.ZipArchiveMode]::Create)
    try {
        $e = $za.CreateEntry('README.txt', [System.IO.Compression.CompressionLevel]::Optimal)
        $os = $e.Open(); $is = [System.IO.File]::OpenRead($Readme)
        try { $is.CopyTo($os) } finally { $is.Dispose(); $os.Dispose() }

        $e = $za.CreateEntry('CHECKSUMS.txt', [System.IO.Compression.CompressionLevel]::Optimal)
        $os = $e.Open()
        $bytes = [System.Text.Encoding]::UTF8.GetBytes($checksums)
        $os.Write($bytes, 0, $bytes.Length); $os.Dispose()

        Write-Host 'streaming the apk into the zip (stored, no compression)...'
        $e = $za.CreateEntry('Arcaea_practice_v1.apk', [System.IO.Compression.CompressionLevel]::NoCompression)
        $os = $e.Open(); $is = [System.IO.File]::OpenRead($Apk)
        try {
            $buf = New-Object byte[] 8388608
            $done = 0
            while (($n = $is.Read($buf, 0, $buf.Length)) -gt 0) {
                $os.Write($buf, 0, $n)
                $done += $n
                if (($done % 524288000) -lt $n) {
                    Write-Host ("  {0,5:N1} %  ({1:N0} / {2:N0})" -f (100.0 * $done / $apkItem.Length), $done, $apkItem.Length)
                }
            }
        } finally { $is.Dispose(); $os.Dispose() }
    } finally { $za.Dispose() }
    Move-Item -LiteralPath $tmp -Destination $zip -Force
} finally { if (Test-Path $tmp) { Remove-Item -LiteralPath $tmp -Force } }

$zipItem = Get-Item -LiteralPath $zip
$zipSha  = Get-Sha256 $zip
Write-Host ("zip      : {0:N0} bytes  sha256 {1}" -f $zipItem.Length, $zipSha)

Write-Host ("splitting into {0} MiB volumes..." -f $SplitSizeMB)
# -Filter is out: Win32 matching makes "name.zip.???" also hit the plain "name.zip",
# which would delete the archive we are about to split.
Get-ChildItem -LiteralPath $OutDir -File |
    Where-Object { $_.Name -match ('{0}\.zip\.[0-9]{{3}}$' -f [regex]::Escape($Name)) } |
    Remove-Item -Force
$chunkSize = [int64]$SplitSizeMB * 1MB
$src = [System.IO.File]::OpenRead($zip)
$parts = @()
try {
    $idx = 0
    $buf = New-Object byte[] 8388608
    while ($src.Position -lt $src.Length) {
        $idx += 1
        $suffix = $idx.ToString('000')
        $partPath = Join-Path $OutDir "$Name.zip.$suffix"
        $parts += $partPath
        $dst = [System.IO.File]::Create($partPath)
        try {
            $written = [int64]0
            $limit = [math]::Min($chunkSize, $src.Length - $src.Position)
            while ($written -lt $limit) {
                $want = [math]::Min([int64]$buf.Length, $limit - $written)
                $n = $src.Read($buf, 0, [int]$want)
                if ($n -le 0) { break }
                $dst.Write($buf, 0, $n)
                $written += $n
            }
        } finally { $dst.Dispose() }
        Write-Host ("  {0}  {1:N0} bytes" -f (Split-Path -Leaf $partPath), (Get-Item -LiteralPath $partPath).Length)
    }
} finally { $src.Dispose() }

$partSha = @()
foreach ($p in $parts) { $partSha += ('{0}  {1}' -f (Get-Sha256 $p), (Split-Path -Leaf $p)) }

if (-not $SkipReattachCheck) {
    Write-Host 're-attaching the volumes and re-hashing (must equal the zip)...'
    $re = "$zip.reattach.tmp"
    if (Test-Path -LiteralPath $re) { Remove-Item -LiteralPath $re -Force }
    $rd = [System.IO.File]::Create($re)
    try {
        foreach ($p in $parts) {
            $ps = [System.IO.File]::OpenRead($p)
            try { $ps.CopyTo($rd) } finally { $ps.Dispose() }
        }
    } finally { $rd.Dispose() }
    $reSha = Get-Sha256 $re
    Remove-Item -LiteralPath $re -Force
    if ($reSha -ne $zipSha) { throw "reattach mismatch: $reSha != $zipSha" }
    Write-Host '  reattach OK, volumes rebuild the identical zip'
}

$sums = @(('{0}  {1}' -f $zipSha, (Split-Path -Leaf $zip))) + $partSha
Set-Content -LiteralPath (Join-Path $OutDir 'SHA256SUMS.txt') -Value ($sums -join "`r`n") -Encoding ASCII

$sw.Stop()
$out = [ordered]@{
    apk_bytes   = $apkItem.Length
    apk_sha256  = $apkSha
    zip_bytes   = $zipItem.Length
    zip_sha256  = $zipSha
    entries     = @('README.txt', 'CHECKSUMS.txt', 'Arcaea_practice_v1.apk')
    volumes     = @($parts | ForEach-Object { [ordered]@{ name = (Split-Path -Leaf $_); bytes = (Get-Item -LiteralPath $_).Length } })
    elapsed_sec = [math]::Round($sw.Elapsed.TotalSeconds, 1)
}
$json = $out | ConvertTo-Json -Depth 4
Set-Content -LiteralPath (Join-Path $OutDir 'zipreport.json') -Value $json -Encoding UTF8
Write-Host ''
Write-Host $json
