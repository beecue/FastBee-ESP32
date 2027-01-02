[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidatePattern('^jc1060-[0-9]{8}-[0-9]{4}$')][string]$Run,
    [Parameter(Mandatory)][ValidateSet('Freeze','Link','Replay')][string]$Stage,
    [string]$BrowserEvidence,
    [string]$Python
)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '../../..')).Path
if (-not $Python) { $Python = Join-Path $root 'tmp/idf2214/Scripts/python.exe' }
if ($Stage -eq 'Freeze') {
    & $Python -B "$PSScriptRoot/integration.py" freeze $Run
    exit $LASTEXITCODE
}
$dest = (Resolve-Path (Join-Path $root "artifacts/$Run")).Path
. "$root/scripts/firmware-build-lock.ps1"
$handle = Enter-FastBeeFirmwareBuildLock -ProjectRoot $root -Label "JC-full-screen-$Stage" -Environment 'esp32p4-F16R32' -TimeoutSeconds 14400 -PollMilliseconds 75
try {
    $env:PYTHONUTF8='1'
    $env:PYTHONDONTWRITEBYTECODE='1'
    $env:PLATFORMIO_RUN_JOBS='8'
    $env:FASTBEE_IDF_PYTHON=$Python
    $env:FASTBEE_IDF_LIBDEPS=Join-Path $root '.pio/libdeps'
    $stamp=Get-Date -Format 'yyyyMMdd-HHmmssfff'
    $log=Join-Path $dest "$Stage-$stamp.log"
    if ($Stage -eq 'Link') {
        $argsList=@('-B','-u',"$PSScriptRoot/integration.py",'link',$Run)
    } else {
        $argsList=@('-B','-u',"$PSScriptRoot/replay.py",$Run)
        if ($BrowserEvidence) { $argsList+=(Resolve-Path -LiteralPath $BrowserEvidence).Path }
    }
    $wrapped = $argsList | ForEach-Object { '"' + $_ + '"' }
    $stderr=Join-Path $dest "$Stage-$stamp.err"
    $proc = Start-Process -FilePath $Python -WorkingDirectory $root -ArgumentList $wrapped -Wait -PassThru -WindowStyle Hidden -RedirectStandardOutput $log -RedirectStandardError $stderr
    $rc=$proc.ExitCode
    [pscustomobject]@{stage=$Stage;exit=$rc;ended=(Get-Date -Format o)} | ConvertTo-Json | Out-File "$dest/$Stage-$stamp-exit.json" -Encoding utf8 -NoClobber
} finally {
    Exit-FastBeeFirmwareBuildLock -Handle $handle
}
exit $rc
