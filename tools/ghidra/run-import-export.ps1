# Import the engine .so into a Ghidra project and run the batch export.
#
# ASCII-only on purpose: `powershell -File` decodes this file with the ANSI codepage,
# so non-ASCII text here gets garbled and can break string terminators.
#
# Why the project lives on D: -- the E: drive dropped off the bus mid-project
# (4th time for this project), taking a finished 2695-second analysis with it.
# Nothing in this pipeline touches E: any more.
#
# Usage:
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\ghidra\run-import-export.ps1
# Optional: -ProjectDir -ProjectName -SoFile -ScriptDir -OutDir -LogFile
param(
    [string]$ProjectDir = 'D:\arc-work\ghidra-re\proj',
    [string]$ProjectName = 'ArcEngine7',
    [string]$SoFile = 'D:\arc-work\re\libcocos2dcpp.so',
    [string]$ScriptDir = 'D:\vscode-Programs\ARC\tools\ghidra',
    [string]$OutDir = 'D:\arc-work\re\out',
    [string]$LogFile = 'D:\arc-work\re\export-run.log'
)

$Headless = 'D:\ghidra_10.4_PUBLIC\support\analyzeHeadless.bat'
$ScriptName = 'ExportReBatch.py'
$ScriptPath = Join-Path $ScriptDir $ScriptName

foreach ($p in @($Headless, $ScriptPath, $SoFile)) {
    if (-not (Test-Path $p)) { throw "not found: $p" }
}
New-Item -ItemType Directory -Force -Path $ProjectDir | Out-Null
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $LogFile) | Out-Null

# JAVA_HOME only for this process (the global environment belongs to the user)
$env:JAVA_HOME = 'D:\jdk17-temurin\jdk-17.0.20.1+1'
# ExportReBatch.py reads $RE_OUT for its output root
$env:RE_OUT = $OutDir

Write-Host "[run] project   = $ProjectDir  name = $ProjectName"
Write-Host "[run] so        = $SoFile"
Write-Host "[run] script    = $ScriptPath"
Write-Host "[run] RE_OUT    = $OutDir"
Write-Host "[run] log       = $LogFile"
Write-Host '[run] importing + analyzing (30-90 min typical), then exporting...'
Write-Host ''

# Redirect with Start-Process, never by embedding 2>&1 in a cmd line:
# with PowerShell's --% the redirect is passed through literally and cmd dies with
# "2>&1 was unexpected at this time."
$stdout = [System.IO.Path]::GetTempFileName()
$stderr = [System.IO.Path]::GetTempFileName()
$argList = @(
    $ProjectDir,
    $ProjectName,
    '-import', $SoFile,
    '-scriptPath', $ScriptDir,
    '-postScript', $ScriptName
)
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
Write-Host "[run] analyzeHeadless exit=$($proc.ExitCode)"

# Verify by artifacts, not by exit code.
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
Write-Host "[run] artifacts: decomp=$decompCount .c files; missing=$missingText"
if ($missing.Count -gt 0) { exit 2 }
exit 0
