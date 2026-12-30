# One-shot: fully redo the Ghidra analysis + batch export ON THE E: DRIVE.
#
# ASCII-only on purpose (see run-import-export.ps1 for why).
#
# Background: the E: drive dropped off the bus mid-project and took a finished
# analysis with it, so the pipeline temporarily moved to D:. The user needs D:
# free, and E: is back with ~100 GB, so the canonical location is E: again.
# This wrapper just pins the E: paths in one place.
#
# Usage:
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\ghidra\run-import-export-e.ps1

$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$inner = Join-Path $here 'run-import-export.ps1'
if (-not (Test-Path $inner)) { throw "not found: $inner" }

& $inner `
    -ProjectDir 'E:\arc-work\re\proj' `
    -ProjectName 'ArcEngine7' `
    -SoFile 'D:\arc-work\re\libcocos2dcpp.so' `
    -ScriptDir $here `
    -OutDir 'E:\arc-work\re\out' `
    -LogFile 'E:\arc-work\re\export-run.log'

$rc = $LASTEXITCODE
if ($null -eq $rc) { $rc = 0 }
Write-Host "[run-e] exit=$rc"
exit $rc
