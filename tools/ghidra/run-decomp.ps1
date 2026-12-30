# ASCII-only: `powershell -File` decodes this with the ANSI codepage.
#
# Decompile an arbitrary list of function entry points from a FINISHED Ghidra project.
# No re-analysis (-noanalysis): with the default 2G heap the re-analysis pass OOMs in
# DecompilerSwitchAnalyzer (measured).
#
# Usage:
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\ghidra\run-decomp.ps1 -Addrs "01215ac4,009281b0"
param(
    [string]$ProjectDir = 'E:\arc-work\re\proj',
    [string]$ProjectName = 'ArcEngine7',
    [string]$ScriptDir = 'D:\vscode-Programs\ARC\tools\ghidra',
    [string]$OutDir = 'D:\vscode-Programs\ARC\evidence\ghidra-decomp',
    [string]$Addrs = '',
    [int]$Depth = 0,
    [string]$LogFile = 'D:\vscode-Programs\ARC\evidence\ghidra_decomp_run.log'
)

$Headless = 'D:\ghidra_10.4_PUBLIC\support\analyzeHeadless.bat'
$ScriptName = 'DecompAddrs.py'
$ScriptPath = Join-Path $ScriptDir $ScriptName
foreach ($p in @($Headless, $ScriptPath)) {
    if (-not (Test-Path $p)) { throw "not found: $p" }
}
if (-not $Addrs) { throw 'need -Addrs "addr1,addr2"' }

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $LogFile) | Out-Null

$env:JAVA_HOME = 'D:\jdk17-temurin\jdk-17.0.20.1+1'
$env:XREF_OUT = $OutDir
$env:XREF_DEPTH = "$Depth"

$addrList = @()
foreach ($a in $Addrs.Split(',')) { $t = $a.Trim(); if ($t) { $addrList += $t } }

Write-Host "[decomp] addrs = $($addrList -join ' ')  out=$OutDir depth=$Depth"

$stdout = [System.IO.Path]::GetTempFileName()
$stderr = [System.IO.Path]::GetTempFileName()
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
Write-Host "[decomp] exit=$($proc.ExitCode)"

$c = 0
$d = Join-Path $OutDir 'decomp'
if (Test-Path $d) { $c = (Get-ChildItem $d -File -Filter '*.c' | Measure-Object).Count }
Write-Host "[decomp] files = $c"
if ($c -eq 0) { exit 2 }
exit 0
