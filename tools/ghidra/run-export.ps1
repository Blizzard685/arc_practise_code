# Re-run ONLY the export step (no re-analysis): the analysis already succeeded,
# everything it produced is inside the Ghidra project.
#
# Two traps this script deliberately avoids (both hit in practice):
#   1. A .bat wrapper with Chinese comments / a '>' inside echo: cmd parses batch
#      files as the OEM codepage and dies with
#      "'????' is not recognized" / "'>' was unexpected at this time."
#   2. Keeping Chinese text in THIS file: `powershell -File` decodes the script
#      with the ANSI codepage, which garbles non-ASCII and can even break string
#      terminators. So this file is ASCII-only on purpose.
# Redirection is done with Start-Process, never by embedding 2>&1 into a
# cmd /c command line (with --% the redirect is passed through literally).
#
# Usage:
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\ghidra\run-export.ps1
# Optional: -ProjectDir -ProjectName -ScriptDir -OutDir -LogFile
param(
    [string]$ProjectDir = 'E:\arc-work\re\proj',
    [string]$ProjectName = 'ArcEngine7',
    [string]$ScriptDir = 'D:\vscode-Programs\ARC\tools\ghidra',
    [string]$OutDir = 'E:\arc-work\re\out',
    [string]$LogFile = 'D:\vscode-Programs\ARC\evidence\ghidra_export_run.log'
)

$Headless = 'D:\ghidra_10.4_PUBLIC\support\analyzeHeadless.bat'
$ScriptName = 'ExportReBatch.py'
$ScriptPath = Join-Path $ScriptDir $ScriptName

foreach ($p in @($Headless, $ScriptPath)) {
    if (-not (Test-Path $p)) { throw "not found: $p" }
}
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $LogFile) | Out-Null

# JAVA_HOME only for this process (do not touch the global environment)
$env:JAVA_HOME = 'D:\jdk17-temurin\jdk-17.0.20.1+1'
# The export script writes to $RE_OUT
$env:RE_OUT = $OutDir

Write-Host "[run-export] project = $ProjectDir  name = $ProjectName"
Write-Host "[run-export] script  = $ScriptPath"
Write-Host "[run-export] RE_OUT  = $OutDir"
Write-Host "[run-export] log     = $LogFile"
Write-Host ''

$stdout = [System.IO.Path]::GetTempFileName()
$stderr = [System.IO.Path]::GetTempFileName()
$argList = @(
    $ProjectDir,
    $ProjectName,
    '-process', 'libcocos2dcpp.so',
    '-scriptPath', $ScriptDir,
    '-postScript', $ScriptName
)
$proc = Start-Process -FilePath $Headless -ArgumentList $argList -NoNewWindow -Wait -PassThru `
    -RedirectStandardOutput $stdout -RedirectStandardError $stderr

$outText = ''
if (Test-Path $stdout) { $outText += (Get-Content $stdout -Raw) }
$errText = ''
if (Test-Path $stderr) { $errText += (Get-Content $stderr -Raw) }
Remove-Item $stdout, $stderr -Force -ErrorAction SilentlyContinue

$combined = $outText
if ($errText) { $combined += "`n----- stderr -----`n" + $errText }
$combined | Set-Content -Path $LogFile -Encoding UTF8

Write-Host $combined
Write-Host ''
Write-Host "[run-export] analyzeHeadless exit=$($proc.ExitCode)"

# Self-check on the artifacts, not on the exit code.
$expected = @('summary.txt', 'functions.csv', 'symbols.csv', 'calls.csv', 'strings_xrefs.csv')
$missing = @()
foreach ($name in $expected) {
    if (-not (Test-Path (Join-Path $OutDir $name))) { $missing += $name }
}
$decompDir = Join-Path $OutDir 'decomp'
$decompCount = 0
if (Test-Path $decompDir) {
    $decompCount = (Get-ChildItem $decompDir -File -Filter '*.c' | Measure-Object).Count
}
$missingText = 'none'
if ($missing.Count -gt 0) { $missingText = ($missing -join ',') }
Write-Host "[run-export] artifacts: decomp=$decompCount .c files; missing=$missingText"
if ($missing.Count -gt 0) { exit 2 }
exit 0
