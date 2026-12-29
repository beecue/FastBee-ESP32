# Offline-only IDF entry. No device/port or deployment arguments.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidatePattern('^jc1060-[0-9]{8}-[0-9]{4}$')][string]$Run,
    [ValidatePattern('^jc1060-[0-9]{8}-[0-9]{4}$')][string]$VerifyAgainst,
    [string]$Python = $env:FASTBEE_PYTHON
)
$ErrorActionPreference = "Stop"
$root = (Resolve-Path (Join-Path $PSScriptRoot "../..")).Path
if (-not $Python) { $Python = Join-Path $root "tmp/idf2214/Scripts/python.exe" }
. (Join-Path $root "scripts/firmware-build-lock.ps1")
$phase = if ($VerifyAgainst) { "audit" } else { "build" }
$handle = Enter-FastBeeFirmwareBuildLock -ProjectRoot $root -Label "JC-T03-offline-$phase" -Environment "esp32p4-F16R32" -TimeoutSeconds 14400 -PollMilliseconds 400
try {
    if ($VerifyAgainst) {
        & $Python -B (Join-Path $PSScriptRoot "audit.py") $Run $VerifyAgainst
    } else {
        & $Python -B (Join-Path $PSScriptRoot "offline.py") $Run
    }
    $result = $LASTEXITCODE
} finally {
    Exit-FastBeeFirmwareBuildLock -Handle $handle
}
exit $result
