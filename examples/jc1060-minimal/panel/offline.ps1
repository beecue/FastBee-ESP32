# Dedicated offline stages. A full build never opens serial ports.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidatePattern('^jc1060-[0-9]{8}-[0-9]{4}$')][string]$Run,
    [Parameter(Mandatory)][ValidateSet('T04','T05','Audit')][string]$Stage,
    [ValidatePattern('^jc1060-[0-9]{8}-[0-9]{4}$')][string]$Against = 'jc1060-20261227-1501',
    [string]$Python = $env:FASTBEE_PYTHON
)
$ErrorActionPreference = "Stop"
$root = (Resolve-Path (Join-Path $PSScriptRoot "../../..")).Path
if (-not $Python) { $Python = Join-Path $root "tmp/idf2214/Scripts/python.exe" }
. (Join-Path $root "scripts/firmware-build-lock.ps1")
$handle = Enter-FastBeeFirmwareBuildLock -ProjectRoot $root -Label "JC-panel-offline-$Stage" -Environment "esp32p4-F16R32" -TimeoutSeconds 14400 -PollMilliseconds 400
try {
    if ($Stage -eq 'Audit') {
        & $Python -B (Join-Path $PSScriptRoot 'verify.py') $Run $Against
    } else {
        & $Python -B (Join-Path $PSScriptRoot 'build_panel.py') $Run $Stage
    }
    $rc = $LASTEXITCODE
} finally {
    Exit-FastBeeFirmwareBuildLock -Handle $handle
}
exit $rc
