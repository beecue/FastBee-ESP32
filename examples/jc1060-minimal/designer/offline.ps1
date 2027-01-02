[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidatePattern('^jc1060-[0-9]{8}-[0-9]{4}$')][string]$Run,
    [Parameter(Mandatory)][ValidateSet('T08','Audit')][string]$Stage,
    [string]$Layout,
    [string]$Python = $env:FASTBEE_PYTHON
)
$ErrorActionPreference = "Stop"
$root = (Resolve-Path (Join-Path $PSScriptRoot "../../..")).Path
if (-not $Python) { $Python = Join-Path $root "tmp/idf2214/Scripts/python.exe" }
. (Join-Path $root "scripts/firmware-build-lock.ps1")
$handle = Enter-FastBeeFirmwareBuildLock -ProjectRoot $root -Label "JC-designer-offline-$Stage" -Environment "esp32p4-F16R32" -TimeoutSeconds 14400 -PollMilliseconds 75
try {
    if ($Stage -eq 'Audit') {
        & $Python -B (Join-Path $PSScriptRoot 'audit_t08.py') $Run
    } elseif ($Layout) {
        & $Python -B (Join-Path $PSScriptRoot 'build_t08.py') $Run (Resolve-Path -LiteralPath $Layout).Path
    } else {
        & $Python -B (Join-Path $PSScriptRoot 'build_t08.py') $Run
    }
    $rc = $LASTEXITCODE
} finally {
    Exit-FastBeeFirmwareBuildLock -Handle $handle
}
exit $rc
