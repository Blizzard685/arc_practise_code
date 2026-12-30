# ASCII-only: `powershell -File` decodes this with the ANSI codepage, so Chinese text
# here would be garbled. Keep it English.
#
# Point-query a FINISHED Ghidra project for the string literals we care about:
# find every reference to them and decompile the referencing functions
# (plus one level of their callers). This is the B1 entry-point hunt.
#
# Usage:
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\ghidra\run-xrefs.ps1 -Addrs "00635615,0063561b,0063c5a1,0063c5a7"
param(
    [string]$ProjectDir = 'E:\arc-work\re\proj',
    [string]$ProjectName = 'ArcEngine7',
    [string]$ScriptDir = 'D:\vscode-Programs\ARC\tools\ghidra',
    [string]$OutDir = 'D:\vscode-Programs\ARC\evidence\ghidra-xrefs',
    [string]$Addrs = '00635615,0063561b,0063c5a1,0063c5a7,0063544d,0061f939',
    [int]$Depth = 1,
    [string]$LogFile = 'D:\vscode-Programs\ARC\evidence\ghidra_xrefs_run.log'
)

$Headless = 'D:\ghidra_10.4_PUBLIC\support\analyzeHeadless.bat'
$ScriptName = 'ExportXrefs.py'
$ScriptPath = Join-Path $ScriptDir $ScriptName
foreach ($p in @($Headless, $ScriptPath)) {
    if (-not (Test-Path $p)) { throw "not found: $p" }
}
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $LogFile) | Out-Null

$env:JAVA_HOME = 'D:\jdk17-temurin\jdk-17.0.20.1+1'
$env:XREF_OUT = $OutDir
$env:XREF_DEPTH = "$Depth"

$addrList = @()
foreach ($a in $Addrs.Split(',')) {
    $t = $a.Trim()
    if ($t) { $addrList += $t }
}

Write-Host "[xrefs] project = $ProjectDir ($ProjectName)"
Write-Host "[xrefs] addrs   = $($addrList -join ' ')"
Write-Host "[xrefs] out     = $OutDir  depth=$Depth"
Write-Host ''

$stdout = [System.IO.Path]::GetTempFileName()
$stderr = [System.IO.Path]::GetTempFileName()
# -process: reuse the finished analysis.
# -noanalysis: do NOT re-run auto analysis. This matters:
#   with the default 2G heap (analyzeHeadless.bat sets MAXMEM=2G) the re-analysis
#   pass dies with OutOfMemoryError inside DecompilerSwitchAnalyzer -> FunctionManagerDB
#   (measured). We only want a post script here, so skipping analysis entirely is
#   both correct and much faster.
$argList = @($ProjectDir, $ProjectName, '-process', 'libcocos2dcpp.so', '-noanalysis',
             '-scriptPath', $ScriptDir, '-postScript', $ScriptName) + $addrList
$proc = Start-Process -FilePath $Headless -ArgumentList $argList -NoNewWindow -Wait -PassThru `
    -RedirectStandardOutput $stdout -RedirectStandardError $stderr

$combined = ''
if (Test-Path $stdout) { $combined += (Get-Content $stdout -Raw) }
if (Test-Path $stderr) {
    $errText = (Get-Content $stderr -Raw)
    if ($errText) { $combined += "`n----- stderr -----`n" + $errText }
}
Remove-Item $stdout, $stderr -Force -ErrorAction SilentlyContinue
$combined | Set-Content -Path $LogFile -Encoding UTF8
Write-Host $combined
Write-Host ''
Write-Host "[xrefs] exit=$($proc.ExitCode)"

$summary = Join-Path $OutDir 'SUMMARY.txt'
if (Test-Path $summary) {
    Write-Host '----- SUMMARY.txt -----'
    Get-Content $summary | Write-Host
} else {
    Write-Host '[xrefs] SUMMARY.txt missing -> the script did not run'
    exit 2
}
$c = 0
$d = Join-Path $OutDir 'decomp'
if (Test-Path $d) { $c = (Get-ChildItem $d -File -Filter '*.c' | Measure-Object).Count }
Write-Host "[xrefs] decompiled files = $c"
if ($c -eq 0) { exit 2 }
exit 0
