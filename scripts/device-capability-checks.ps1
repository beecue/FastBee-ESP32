# Device API checks follow reported compile capabilities, never a product edition.
function Test-DeviceCapabilities {
    param([object]$Data)
    foreach ($key in @('mqtt', 'modbus', 'periphExec', 'ruleScript', 'ota', 'auth', 'logViewer', 'fileLogging')) {
        if ($null -eq $Data -or $Data.PSObject.Properties.Name -notcontains $key) {
            return "missing capability $key"
        }
        if ($Data.$key -isnot [bool]) { return "capability $key must be boolean" }
    }
    return ''
}

function Test-MatrixCapability {
    param([object]$Check, [object]$Capabilities)
    if ($Check.PSObject.Properties.Name -notcontains 'capability') { return $true }
    $key = [string]$Check.capability
    if ($null -eq $Capabilities -or $Capabilities.PSObject.Properties.Name -notcontains $key) {
        # Older and non-voice firmware omit this opt-in field.
        if ($null -ne $Capabilities -and $key -eq 'voiceDraft') { return $false }
        throw "Cannot select check '$($Check.name)': missing capability $key"
    }
    if ($Capabilities.$key -isnot [bool]) { throw "Capability $key must be boolean" }
    return ($Capabilities.$key -eq [bool]$Check.capabilityEnabled)
}

function Test-VoiceDraftResponse {
    param([object]$Data)
    if ($null -eq $Data -or $Data.PSObject.Properties.Name -notcontains 'draft') { return 'missing data.draft' }
    $draft = $Data.draft
    if ($null -eq $draft) {
        if ($Data.reason -cnotin @('disabled', 'unbound', 'missing')) { return 'missing voice draft reason' }
        return ''
    }
    foreach ($key in @('id', 'value', 'remainingMs')) {
        if ($draft.$key -isnot [int] -and $draft.$key -isnot [long]) { return "invalid voice draft $key" }
    }
    if ($draft.id -lt 1 -or $draft.id -gt 4294967295L -or $draft.value -lt 0 -or $draft.value -gt 99 -or
        $draft.remainingMs -lt 1 -or $draft.remainingMs -gt 300000 -or
        $draft.above -isnot [bool] -or $draft.enable -isnot [bool] -or $draft.name -isnot [string] -or
        $draft.name -cnotmatch '^[A-Za-z0-9\u4e00-\u9fff]+\z' -or [Text.Encoding]::UTF8.GetByteCount($draft.name) -gt 36) {
        return 'invalid voice draft'
    }
    return ''
}
