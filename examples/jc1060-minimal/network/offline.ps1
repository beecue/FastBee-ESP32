# No deploy or port parameters. Each offline stage releases the shared lock.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidatePattern('^jc1060-[0-9]{8}-[0-9]{4}$')][string]$Run,
    [Parameter(Mandatory)][ValidateSet('T06','T07','Audit','Host')][string]$Stage,
    [ValidatePattern('^jc1060-[0-9]{8}-[0-9]{4}$')][string]$Against = 'jc1060-20261227-1501',
    [string]$T06Run = $Run,
    [string]$Python = $env:FASTBEE_PYTHON
)
$ErrorActionPreference = "Stop"
$root = (Resolve-Path (Join-Path $PSScriptRoot "../../..")).Path
if (-not $Python) { $Python = Join-Path $root "tmp/idf2214/Scripts/python.exe" }
. (Join-Path $root "scripts/firmware-build-lock.ps1")
$handle = Enter-FastBeeFirmwareBuildLock -ProjectRoot $root -Label "JC-network-offline-$Stage" -Environment "esp32p4-F16R32" -TimeoutSeconds 14400 -PollMilliseconds 75
try {
    if ($Stage -in @('Host','Audit')) {
        & $Python -B (Join-Path $PSScriptRoot 'verify_network.py') $Stage $Run $T06Run $Against
    } else {
        & $Python -B (Join-Path $PSScriptRoot 'build_network.py') $Run $Stage
    }
    $rc = $LASTEXITCODE
} finally {
    Exit-FastBeeFirmwareBuildLock -Handle $handle
}
exit $rc
