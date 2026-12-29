[CmdletBinding()]
param(
    [double]$DurationHours = 12,
    [int]$IntervalSeconds = 60,
    [int]$HttpTimeoutSec = 10,
    [int]$SerialSeconds = 8,
    [int]$MaxCycles = 0,
    [string]$OutputDir = "artifacts\long-term-monitor",
    [string]$ResumeRunDir = "",
    [string]$FleetFile = "",
    [string[]]$Ports = @("COM4", "COM11", "COM15", "COM16"),
    [string[]]$SkipHttpPorts = @(),
    [switch]$NoHttp,
    [switch]$NoSerial,
    [switch]$NoMqtt,
    [switch]$PinIdentity
)

$ErrorActionPreference = "Stop"
$projectRoot = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot ".."))
Set-Location $projectRoot

if ($DurationHours -le 0) { throw "DurationHours must be greater than zero." }
if ($IntervalSeconds -lt 5) { throw "IntervalSeconds must be at least 5." }
if ($HttpTimeoutSec -lt 1) { throw "HttpTimeoutSec must be positive." }
if ($SerialSeconds -lt 2) { throw "SerialSeconds must be at least 2." }
if ($NoHttp -and $NoSerial) { throw "NoHttp and NoSerial cannot both be enabled." }
if (($PinIdentity -or $NoMqtt) -and [string]::IsNullOrWhiteSpace($FleetFile)) {
    throw "PinIdentity and NoMqtt require an explicit FleetFile."
}
if ($NoMqtt -and !$NoHttp -and !$PinIdentity) {
    throw "NoMqtt HTTP diagnostics require PinIdentity. Use NoHttp for a serial-only capture."
}
$pinnedSerialOnly = $PinIdentity -and $NoMqtt -and $NoHttp
if ($PinIdentity -and (($NoHttp -and !$NoMqtt) -or $NoSerial -or $SkipHttpPorts.Count)) {
    throw "PinIdentity requires serial coverage and either HTTP or NoMqtt serial-only mode."
}

$resumeRequested = -not [string]::IsNullOrWhiteSpace($ResumeRunDir)
if ($resumeRequested) {
    $runDir = if ([System.IO.Path]::IsPathRooted($ResumeRunDir)) {
        [System.IO.Path]::GetFullPath($ResumeRunDir)
    } else {
        [System.IO.Path]::GetFullPath((Join-Path $projectRoot $ResumeRunDir))
    }
    if (-not (Test-Path -LiteralPath $runDir -PathType Container)) {
        throw "ResumeRunDir was not found: $runDir"
    }
    $runId = Split-Path -Leaf $runDir
} else {
    $runId = "{0}-p{1}" -f (Get-Date -Format "yyyyMMdd-HHmmss"), $PID
    $runDir = Join-Path $OutputDir $runId
    New-Item -ItemType Directory -Force -Path $runDir | Out-Null
}
$httpPath = Join-Path $runDir "http.csv"
$serialPath = Join-Path $runDir "serial.jsonl"
$eventsPath = Join-Path $runDir "events.jsonl"
$summaryPath = Join-Path $runDir "summary.json"
$statePath = Join-Path $runDir "state.json"
$stdoutPath = Join-Path $runDir "monitor.log"
$acceptanceMode = "strict-read-only"

# The built-in catalog remains the generic repository test bench. A physical
# acceptance run must pass a separate FleetFile so current ports and DHCP
# addresses do not overwrite this reusable matrix. Serial discovery of a
# different address is supported only on the legacy built-in test bench.
$deviceCatalog = @(
    [pscustomobject]@{ Name = "ESP32-C3-F4R0"; Port = "COM4"; Url = "http://192.168.5.55"; HttpScope = "sta"; HttpSkip = $false },
    [pscustomobject]@{ Name = "ESP32-C6-F4R0"; Port = "COM11"; Url = "http://192.168.5.19"; HttpScope = "sta"; HttpSkip = $false },
    [pscustomobject]@{ Name = "ESP32-S3-F16R8"; Port = "COM15"; Url = "http://192.168.5.22"; HttpScope = "sta"; HttpSkip = $false },
    [pscustomobject]@{ Name = "ESP32-F4R0"; Port = "COM16"; Url = "http://192.168.5.21"; HttpScope = "sta"; HttpSkip = $false },
    [pscustomobject]@{ Name = "ESP32-S3-F8R0"; Port = "COM7"; Url = "http://192.168.5.67"; HttpScope = "sta"; HttpSkip = $false }
)

if (-not [string]::IsNullOrWhiteSpace($FleetFile)) {
    $fleetPath = if ([System.IO.Path]::IsPathRooted($FleetFile)) {
        [System.IO.Path]::GetFullPath($FleetFile)
    } else {
        [System.IO.Path]::GetFullPath((Join-Path $projectRoot $FleetFile))
    }
    if (-not (Test-Path -LiteralPath $fleetPath -PathType Leaf)) {
        throw "FleetFile was not found: $fleetPath"
    }
    try {
        $fleetRoot = Get-Content -LiteralPath $fleetPath -Raw -Encoding UTF8 | ConvertFrom-Json
    } catch {
        throw "FleetFile is not valid JSON: $($_.Exception.Message)"
    }
    $fleetEntries = if ($fleetRoot -is [System.Array]) {
        @($fleetRoot)
    } elseif ($fleetRoot.PSObject.Properties.Name -contains "devices") {
        @($fleetRoot.devices)
    } else {
        @($fleetRoot)
    }
    if ($fleetEntries.Count -eq 0) { throw "FleetFile must contain at least one device." }
    $deviceCatalog = @($fleetEntries | ForEach-Object {
        $name = ([string]$_.label).Trim()
        $port = ([string]$_.serial).Trim().ToUpperInvariant()
        $ip = ([string]$_.ip).Trim()
        $parsedIp = $null
        if ([string]::IsNullOrWhiteSpace($name) -or
            $port -notmatch '^COM[1-9][0-9]*$' -or
            -not [System.Net.IPAddress]::TryParse($ip, [ref]$parsedIp) -or
            $parsedIp.AddressFamily -ne [System.Net.Sockets.AddressFamily]::InterNetwork -or
            $ip -ne $parsedIp.ToString() -or $ip -eq "0.0.0.0") {
            throw "FleetFile contains an invalid label, serial port, or IPv4 address."
        }
        $mac = ([string]$_.mac).Trim().ToUpperInvariant().Replace("-", ":")
        if ($PinIdentity -and ($mac -notmatch '^[0-9A-F][02468ACE](:[0-9A-F]{2}){5}$' -or $mac -eq "00:00:00:00:00:00")) {
            throw "PinIdentity requires a unicast mac for every entry."
        }
        $usbHash = ([string]$_.usbInstanceSha256).Trim().ToUpperInvariant()
        if ($PinIdentity -and (($NoMqtt -or $usbHash) -and $usbHash -notmatch '^[0-9A-F]{64}$')) {
            throw "PinIdentity with NoMqtt requires a fixed usbInstanceSha256 for each device."
        }
        if ($PinIdentity -and ($parsedIp.GetAddressBytes()[0] -in @(0,127) -or $parsedIp.GetAddressBytes()[0] -ge 224)) {
            throw "PinIdentity requires a unicast LAN address."
        }
        [pscustomobject]@{
            Name = $name
            Port = $port
            Url = "http://$ip"
            ExpectedMac = if ($PinIdentity) { $mac } else { $null }
            UsbInstanceSha256 = if ($PinIdentity) { $usbHash } else { $null }
            HttpScope = "sta"
            HttpSkip = $false
        }
    })
    $duplicatePorts = @($deviceCatalog | Group-Object Port | Where-Object Count -gt 1)
    if ($duplicatePorts.Count -gt 0) {
        throw "FleetFile contains duplicate serial port(s): $($duplicatePorts.Name -join ', ')"
    }
    foreach ($field in @("Name", "Url", "ExpectedMac")) {
        if ($field -eq "ExpectedMac" -and !$PinIdentity) { continue }
        if (@($deviceCatalog | Group-Object $field | Where-Object Count -gt 1).Count) {
            throw "FleetFile contains duplicate $field."
        }
    }
    if (-not $PSBoundParameters.ContainsKey("Ports")) { $Ports = @($deviceCatalog.Port) }
}

$normalizedPorts = @($Ports | ForEach-Object { ([string]$_).Trim().ToUpperInvariant() } | Where-Object { $_ } | Select-Object -Unique)
if ($normalizedPorts.Count -eq 0) { throw "Ports must select at least one device." }
$knownPorts = @($deviceCatalog.Port)
$unknownPorts = @($normalizedPorts | Where-Object { $knownPorts -notcontains $_ })
if ($unknownPorts.Count -gt 0) { throw "Unknown device port(s): $($unknownPorts -join ', ')" }
$devices = @($deviceCatalog | Where-Object { $normalizedPorts -contains $_.Port })
if ($pinnedSerialOnly -and $devices.Count -ne 1) {
    throw "Pinned serial-only diagnostics require exactly one port."
}

function Get-MonitorUsbDigest {
    param([string]$Port)
    if ($Port -notmatch '^COM[1-9][0-9]*$') { throw "Invalid serial target." }
    $rows = @(Get-CimInstance -ClassName Win32_PnPEntity -Filter "Name LIKE '%($Port)' AND PNPDeviceID LIKE 'USB%'" -OperationTimeoutSec 5 -ErrorAction Stop)
    if ($rows.Count -ne 1 -or !$rows[0].Present -or $null -eq $rows[0].ConfigManagerErrorCode -or
        $rows[0].ConfigManagerErrorCode -ne 0 -or $rows[0].PNPDeviceID -notmatch '^USB\\') {
        throw "USB identity unavailable on $Port."
    }
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try {
        $bytes = [Text.Encoding]::UTF8.GetBytes([string]$rows[0].PNPDeviceID)
        return [BitConverter]::ToString($sha.ComputeHash($bytes)).Replace("-", "")
    } finally { $sha.Dispose() }
}

function Assert-MonitorUsbIdentity {
    param([object]$Device)
    if ((Get-MonitorUsbDigest -Port $Device.Port) -ne $Device.UsbInstanceSha256) {
        throw "USB identity changed on $($Device.Port)."
    }
}

function Get-MonitorActiveMac {
    param([string]$Address)
    if (-not ("FastBeeMonitorArp" -as [type])) {
        Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Threading.Tasks;
public static class FastBeeMonitorArp {
    [DllImport("iphlpapi.dll")]
    private static extern int SendARP(uint address, uint source, byte[] mac, ref uint length);
    public static string Resolve(uint address) {
        var request = Task.Run(() => {
            byte[] mac = new byte[8];
            uint length = (uint)mac.Length;
            int rc = SendARP(address, 0, mac, ref length);
            if (rc != 0 || length != 6) throw new InvalidOperationException("SendARP failed, rc=" + rc);
            return BitConverter.ToString(mac, 0, 6).Replace('-', ':');
        });
        if (!request.Wait(5000)) throw new TimeoutException("SendARP timeout");
        return request.Result;
    }
}
'@
    }
    $bytes = [Net.IPAddress]::Parse($Address).GetAddressBytes()
    return [FastBeeMonitorArp]::Resolve([BitConverter]::ToUInt32($bytes, 0))
}

function Assert-MonitorNeighborIdentity {
    param([object]$Device)
    Assert-MonitorUsbIdentity -Device $Device
    $address = ([uri]$Device.Url).Host
    if ((Get-MonitorActiveMac -Address $address) -ne $Device.ExpectedMac) {
        throw "Active MAC identity changed on $($Device.Port)."
    }
    $neighbors = @(Get-NetNeighbor -AddressFamily IPv4 -IPAddress $address -ErrorAction Stop)
    if ($neighbors.Count -ne 1 -or $neighbors[0].State -ne "Reachable" -or
        ([string]$neighbors[0].LinkLayerAddress).Replace("-", ":") -ne $Device.ExpectedMac) {
        throw "Neighbor identity missing or ambiguous on $($Device.Port)."
    }
}

if ($PinIdentity) {
    foreach ($device in $devices) {
        # Legacy MAC-only fleets can pin the enumerated USB instance at entry.
        # Restricted captures always need an independently verified digest.
        if (!$device.UsbInstanceSha256) { $device.UsbInstanceSha256 = Get-MonitorUsbDigest -Port $device.Port }
        else { Assert-MonitorUsbIdentity -Device $device }
    }
    if (@($devices | Group-Object UsbInstanceSha256 | Where-Object Count -gt 1).Count) {
        throw "Two selected devices share a USB identity."
    }
}

foreach ($device in $devices) {
    if ($SkipHttpPorts -contains $device.Port) {
        $device.HttpSkip = $true
        $device.HttpScope = "unavailable"
    }
}

$httpChecks = @(
    [pscustomobject]@{ Name = "web-root"; Path = "/" },
    [pscustomobject]@{ Name = "api-health"; Path = "/api/health" },
    [pscustomobject]@{ Name = "api-status"; Path = "/api/system/status" }
)
if ($PinIdentity) { $httpChecks = @($httpChecks[2], $httpChecks[0], $httpChecks[1]) }

$script:startedAt = Get-Date
$script:cycleCount = 0
$script:httpTotal = 0
$script:httpFailures = 0
$script:httpDegraded = 0
$script:httpSkippedAp = 0
$script:httpSkippedUnavailable = 0
$script:httpCurl18 = 0
$script:httpCurl28 = 0
$script:http503 = 0
$script:serialTotal = 0
$script:serialFailures = 0
$script:serialUnknown = 0
$script:serialCaptureFailures = 0
$script:serialMissingPorts = 0
$script:uptimeResets = 0
$script:events = 0
$script:previousUptime = @{}
$script:lastNetworkMode = @{}
$script:httpDeviceState = @{}
$script:durationComplete = $false
$script:monitorExitCode = 0
$script:completionStatus = "running"
$script:requiredDurationSeconds = [double]($DurationHours * 3600)
$script:elapsedMonitorSeconds = 0.0
$script:elapsedAtSessionStart = 0.0
$script:sessionTimer = [System.Diagnostics.Stopwatch]::new()
$script:resumeCount = 0
$script:sampleSpans = @{}
$script:sampleDeadline = $script:requiredDurationSeconds
$script:windowClosed = $false
$script:coverageComplete = $false

$curl = Get-Command curl.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
if (-not $curl) { $curl = Get-Command curl -CommandType Application -ErrorAction Stop | Select-Object -First 1 }
$curlPath = $curl.Source

function Get-StateValue {
    param(
        [object]$State,
        [string]$Name,
        [object]$DefaultValue = $null
    )
    if ($null -ne $State -and $State.PSObject.Properties.Name -contains $Name) {
        return $State.$Name
    }
    return $DefaultValue
}

foreach ($device in $devices) {
    $script:httpDeviceState[$device.Port] = [pscustomobject]@{
        Name = $device.Name
        Port = $device.Port
        WasSuccessful = $null
        ConsecutiveFailures = 0
        MaxConsecutiveFailures = 0
        Recoveries = 0
        AttemptedCycles = 0
        SuccessfulCycles = 0
    }
}

if ($resumeRequested) {
    if (-not (Test-Path -LiteralPath $statePath -PathType Leaf)) {
        throw "ResumeRunDir does not contain state.json: $runDir"
    }
    try {
        $resumeState = Get-Content -LiteralPath $statePath -Raw -Encoding UTF8 | ConvertFrom-Json
    } catch {
        throw "Resume state is not valid JSON: $($_.Exception.Message)"
    }
    if ([int](Get-StateValue -State $resumeState -Name "stateVersion" -DefaultValue 0) -ne 2) {
        throw "Resume state version is unsupported; start a new strict read-only run."
    }
    if ([string](Get-StateValue -State $resumeState -Name "acceptanceMode" -DefaultValue "") -ne $acceptanceMode) {
        throw "Resume state was not created by the strict read-only monitor."
    }
    $savedOptions = Get-StateValue -State $resumeState -Name "monitorOptions"
    if ($null -eq $savedOptions -or
        [int]$savedOptions.intervalSeconds -ne $IntervalSeconds -or
        [int]$savedOptions.httpTimeoutSec -ne $HttpTimeoutSec -or
        [int]$savedOptions.serialSeconds -ne $SerialSeconds -or
        [bool]$savedOptions.noMqtt -ne [bool]$NoMqtt -or
        [bool]$savedOptions.pinIdentity -ne [bool]$PinIdentity -or
        [bool]$savedOptions.fixedFleet -ne [bool]$FleetFile -or
        [bool]$savedOptions.noHttp -ne [bool]$NoHttp -or
        [bool]$savedOptions.noSerial -ne [bool]$NoSerial) {
        throw "Resume monitor options do not match the original interval/timeouts/coverage mode."
    }
    $savedSkipPorts = @($savedOptions.skipHttpPorts | ForEach-Object { ([string]$_).ToUpperInvariant() } | Sort-Object)
    $currentSkipPorts = @($SkipHttpPorts | ForEach-Object { ([string]$_).ToUpperInvariant() } | Sort-Object)
    if (@(Compare-Object -ReferenceObject $savedSkipPorts -DifferenceObject $currentSkipPorts).Count -gt 0) {
        throw "Resume SkipHttpPorts does not match the original run."
    }
    if ([bool](Get-StateValue -State $resumeState -Name "durationComplete" -DefaultValue $false)) {
        throw "The selected monitor run is already complete."
    }

    $savedFleet = @((Get-StateValue -State $resumeState -Name "devices" -DefaultValue @()) |
        ForEach-Object { "{0}|{1}" -f ([string]$_.port).ToUpperInvariant(), ([string]$_.name) } | Sort-Object)
    $selectedFleet = @($devices | ForEach-Object { "{0}|{1}" -f $_.Port, $_.Name } | Sort-Object)
    $fleetDifference = @(Compare-Object -ReferenceObject $savedFleet -DifferenceObject $selectedFleet)
    if ($fleetDifference.Count -gt 0) {
        throw "Resume fleet does not match the selected device labels and ports. Use the original FleetFile and Ports."
    }

    try {
        $script:startedAt = [datetime]::Parse(
            [string]$resumeState.startedAt,
            [System.Globalization.CultureInfo]::InvariantCulture,
            [System.Globalization.DateTimeStyles]::RoundtripKind
        )
    } catch {
        throw "Resume state has an invalid startedAt timestamp."
    }
    $runId = [string](Get-StateValue -State $resumeState -Name "runId" -DefaultValue $runId)
    $script:cycleCount = [int](Get-StateValue -State $resumeState -Name "lastCycle" -DefaultValue 0)
    $script:httpTotal = [int64](Get-StateValue -State $resumeState -Name "httpTotal" -DefaultValue 0)
    $script:httpFailures = [int64](Get-StateValue -State $resumeState -Name "httpFailures" -DefaultValue 0)
    $script:httpDegraded = [int64](Get-StateValue -State $resumeState -Name "controlled503" -DefaultValue 0)
    $script:httpSkippedAp = [int64](Get-StateValue -State $resumeState -Name "httpSkippedAp" -DefaultValue 0)
    $script:httpSkippedUnavailable = [int64](Get-StateValue -State $resumeState -Name "httpSkippedUnavailable" -DefaultValue 0)
    $script:httpCurl18 = [int64](Get-StateValue -State $resumeState -Name "curl18" -DefaultValue 0)
    $script:httpCurl28 = [int64](Get-StateValue -State $resumeState -Name "curl28" -DefaultValue 0)
    $script:http503 = [int64](Get-StateValue -State $resumeState -Name "http503" -DefaultValue 0)
    $script:serialTotal = [int64](Get-StateValue -State $resumeState -Name "serialTotal" -DefaultValue 0)
    $script:serialFailures = [int64](Get-StateValue -State $resumeState -Name "serialFailures" -DefaultValue 0)
    $script:serialUnknown = [int64](Get-StateValue -State $resumeState -Name "serialUnknown" -DefaultValue 0)
    $script:serialCaptureFailures = [int64](Get-StateValue -State $resumeState -Name "serialCaptureFailures" -DefaultValue 0)
    $script:serialMissingPorts = [int64](Get-StateValue -State $resumeState -Name "serialMissingPorts" -DefaultValue 0)
    $script:uptimeResets = [int64](Get-StateValue -State $resumeState -Name "uptimeResets" -DefaultValue 0)
    $script:events = [int64](Get-StateValue -State $resumeState -Name "events" -DefaultValue 0)
    $script:requiredDurationSeconds = [double](Get-StateValue -State $resumeState -Name "requiredDurationSeconds" -DefaultValue ($DurationHours * 3600))
    $script:elapsedMonitorSeconds = [double](Get-StateValue -State $resumeState -Name "elapsedMonitorSeconds" -DefaultValue 0)
    $script:elapsedAtSessionStart = $script:elapsedMonitorSeconds
    $script:resumeCount = [int](Get-StateValue -State $resumeState -Name "resumeCount" -DefaultValue 0) + 1
    $DurationHours = $script:requiredDurationSeconds / 3600

    foreach ($savedDevice in @(Get-StateValue -State $resumeState -Name "devices" -DefaultValue @())) {
        $device = $devices | Where-Object { $_.Port -eq ([string]$savedDevice.port).ToUpperInvariant() } | Select-Object -First 1
        if ($null -ne $device) {
            if ($FleetFile) {
                if ($savedDevice.url -ne $device.Url -or [string]$savedDevice.expectedMac -ne [string]$device.ExpectedMac -or
                    [string]$savedDevice.usbInstanceSha256 -ne [string]$device.UsbInstanceSha256) {
                    throw "Resume identity differs from the fixed fleet."
                }
            } elseif (-not [string]::IsNullOrWhiteSpace([string]$savedDevice.url)) { $device.Url = [string]$savedDevice.url }
            if (-not [string]::IsNullOrWhiteSpace([string]$savedDevice.scope)) { $device.HttpScope = [string]$savedDevice.scope }
        }
    }
    foreach ($saved in @(Get-StateValue -State $resumeState -Name "httpDeviceState" -DefaultValue @())) {
        $port = ([string]$saved.port).ToUpperInvariant()
        if (-not $script:httpDeviceState.ContainsKey($port)) { continue }
        $script:httpDeviceState[$port] = [pscustomobject]@{
            Name = [string]$saved.name
            Port = $port
            WasSuccessful = Get-StateValue -State $saved -Name "wasSuccessful"
            ConsecutiveFailures = [int](Get-StateValue -State $saved -Name "consecutiveFailures" -DefaultValue 0)
            MaxConsecutiveFailures = [int](Get-StateValue -State $saved -Name "maxConsecutiveFailures" -DefaultValue 0)
            Recoveries = [int](Get-StateValue -State $saved -Name "recoveries" -DefaultValue 0)
            AttemptedCycles = [int](Get-StateValue -State $saved -Name "attemptedCycles" -DefaultValue 0)
            SuccessfulCycles = [int](Get-StateValue -State $saved -Name "successfulCycles" -DefaultValue 0)
        }
    }
    foreach ($sample in @(Get-StateValue -State $resumeState -Name "previousUptime" -DefaultValue @())) {
        $script:previousUptime[([string]$sample.port).ToUpperInvariant()] = [double]$sample.value
    }
    foreach ($sample in @(Get-StateValue -State $resumeState -Name "lastNetworkMode" -DefaultValue @())) {
        $script:lastNetworkMode[([string]$sample.port).ToUpperInvariant()] = [string]$sample.value
    }
}

function Write-Log {
    param([string]$Message)
    $line = "[{0}] {1}" -f (Get-Date -Format "yyyy-MM-dd HH:mm:ss"), $Message
    Write-Host $line
    Add-Content -LiteralPath $stdoutPath -Value $line -Encoding UTF8
}

function Write-Event {
    param([hashtable]$Event)
    $script:events++
    ($Event | ConvertTo-Json -Compress -Depth 8) | Add-Content -LiteralPath $eventsPath -Encoding UTF8
}

function Get-CurlTransportError {
    param([int]$ExitCode)
    switch ($ExitCode) {
        0 { return "" }
        6 { return "host-resolution-failed" }
        7 { return "connection-failed" }
        18 { return "partial-response" }
        23 { return "response-write-failed" }
        28 { return "request-timeout" }
        52 { return "empty-response" }
        55 { return "request-send-failed" }
        56 { return "response-receive-failed" }
        default { return "curl-$ExitCode" }
    }
}

function Invoke-HttpProbe {
    param(
        [object]$Device,
        [object]$Check,
        [int]$Cycle
    )

    $base = $Device.Url.TrimEnd("/")
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    $status = 0
    $bodyText = ""
    $encodingError = $false
    $success = $false
    $degraded = $false
    $message = ""
    $curlExit = -1
    $failureKind = ""
    $connectMs = $firstByteMs = $bodyMs = $wireBytes = $null
    $curlElapsedMs = $waitFirstByteMs = $declaredBytes = $null
    $hostDeadline = $false
    $budgetMs = 1000.0 * $HttpTimeoutSec
    $marker = ""
    $dramFree = $dramLargest = $guardLevel = $null
    $verifiedIdentity = $null
    $bodyPath = Join-Path $runDir ("http-body-{0:D7}-{1}-{2}.tmp" -f $Cycle, $Device.Port, $Check.Name)
    $bodyPath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($bodyPath)
    if (Test-Path -LiteralPath $bodyPath) { throw "HTTP body staging path is already in use." }
    try {
        # The long-run acceptance transport is intentionally constrained to an
        # explicit GET. Do not add authentication, mutation, reboot, or action
        # endpoints here; browser/login coverage belongs to the separate Web run.
        # curl's transfer clock excludes process startup. Start the executable
        # directly and cap process exit and pipe draining by one host deadline.
        $target = $base + $Check.Path
        if ($target -match '["\r\n]' -or $bodyPath -match '["\r\n]') { throw "Invalid HTTP argument." }
        $format = '__FASTBEE_HTTP__%{http_code}|%{time_total}|%{time_connect}|%{time_starttransfer}|%{size_download}|%header{content-length}'
        $start = [Diagnostics.ProcessStartInfo]::new()
        $start.FileName = $curlPath
        $start.UseShellExecute = $false
        $start.CreateNoWindow = $true
        $start.RedirectStandardOutput = $true
        $start.RedirectStandardError = $true
        $start.Arguments = '--disable --noproxy "*" --silent --compressed --request "GET" ' +
            "--connect-timeout $HttpTimeoutSec --max-time $HttpTimeoutSec " +
            ('--output "{0}" --write-out "{1}" "{2}"' -f $bodyPath, $format, $target)
        $process = [Diagnostics.Process]::Start($start)
        try {
            $stdout = $process.StandardOutput.ReadToEndAsync()
            $stderr = $process.StandardError.ReadToEndAsync()
            $remaining = [int][Math]::Max(0.0, [Math]::Ceiling($budgetMs - $sw.Elapsed.TotalMilliseconds))
            if (!$process.WaitForExit($remaining)) {
                $hostDeadline = $true
            } else {
                $curlExit = $process.ExitCode
                $remaining = [int][Math]::Max(0.0, [Math]::Ceiling($budgetMs - $sw.Elapsed.TotalMilliseconds))
                $hostDeadline = ![Threading.Tasks.Task]::WaitAll([Threading.Tasks.Task[]]@($stdout, $stderr), $remaining)
            }
            if (!$hostDeadline) { $marker = $stdout.Result.Trim() }
        } finally {
            try {
                if (!$process.HasExited) {
                    # Only terminate this probe. Windows PowerShell has no
                    # Kill(bool) overload, and there is no command shell.
                    try {
                        if ($PSVersionTable.PSVersion.Major -ge 7) { $process.Kill($true) }
                        else { $process.Kill() }
                    } catch [InvalidOperationException] {
                        if (!$process.HasExited) { throw }
                    }
                    if (!$process.WaitForExit(1000)) { throw "HTTP probe could not be stopped." }
                }
            } finally {
                $process.Dispose()
            }
        }
        if ($marker -match '^__FASTBEE_HTTP__([0-9]{3})\|(\d+(?:\.\d+)?)\|(\d+(?:\.\d+)?)\|(\d+(?:\.\d+)?)\|(\d+)\|(\d*)$') {
            $status = [int]$Matches[1]
            $curlElapsedMs = [Math]::Round(([double]$Matches[2] * 1000), 3)
            if ([double]$Matches[3] -gt 0) { $connectMs = [Math]::Round(([double]$Matches[3] * 1000), 3) }
            if ([double]$Matches[4] -gt 0) {
                $firstByteMs = [Math]::Round(([double]$Matches[4] * 1000), 3)
                if ($null -ne $connectMs) { $waitFirstByteMs = [Math]::Round(($firstByteMs - $connectMs), 3) }
                $bodyMs = [Math]::Round(($curlElapsedMs - $firstByteMs), 3)
            }
            $wireBytes = [long]$Matches[5]
            if ($Matches[6] -ne "") { $declaredBytes = [long]$Matches[6] }
        }
        if (Test-Path -LiteralPath $bodyPath -PathType Leaf) {
            try {
                $utf8 = [System.Text.UTF8Encoding]::new($false, $true)
                $bodyText = $utf8.GetString([System.IO.File]::ReadAllBytes($bodyPath))
            } catch [System.Text.DecoderFallbackException] {
                $encodingError = $true
            }
        }
        $sw.Stop()
        $hostDeadline = $hostDeadline -or $sw.Elapsed.TotalMilliseconds -ge $budgetMs
        $success = ($curlExit -eq 0 -and $status -eq 200 -and !$hostDeadline)
        if ($hostDeadline) {
            $failureKind = "host-deadline"
            $message = $failureKind
        } elseif ($curlExit -ne 0) {
            $failureKind = Get-CurlTransportError -ExitCode $curlExit
            $message = "$failureKind (curl exit=$curlExit)"
        } elseif ($null -eq $curlElapsedMs) {
            $success = $false
            $failureKind = "invalid-transfer-metrics"
            $message = $failureKind
        } elseif ($null -ne $declaredBytes -and $wireBytes -ne $declaredBytes) {
            $success = $false
            $failureKind = "body-length-mismatch"
            $message = $failureKind
        } elseif (-not $success) {
            $failureKind = "http-$status"
            $message = "HTTP $status"
        } else {
            $message = "OK"
        }
    } finally {
        $sw.Stop()
        Remove-Item -LiteralPath $bodyPath -Force -ErrorAction SilentlyContinue
    }

    $body = $null
    if ($Check.Name -ne "web-root" -or $status -eq 503) {
        try {
            $body = $bodyText | ConvertFrom-Json -ErrorAction Stop
        } catch {
            $body = $null
        }
    }

    # A completed transfer alone does not prove the device served the intended page or API.
    if ($success) {
        if ($encodingError) {
            $failureKind = "invalid-utf8"
        } elseif ($Check.Name -eq "web-root") {
            if ($bodyText -notmatch '<html\b' -or $bodyText -notmatch 'id=["'']login-title["'']' -or
                $bodyText -notmatch '</html>\s*$') {
                $failureKind = "invalid-web-body"
            }
        } else {
            $data = $body.data
            $isStatus = $Check.Name -eq "api-status"
            $stamp = if ($isStatus) { $data.uptime } else { $data.timestamp }
            if ($bodyText.TrimStart() -notmatch '^\{' -or $body.success -isnot [bool] -or !$body.success -or
                $data -isnot [pscustomobject] -or ($stamp -isnot [long] -and $stamp -isnot [int]) -or
                $stamp -lt 0 -or $stamp -gt [uint32]::MaxValue -or
                ($isStatus -and $data.ipAddress -ne ([uri]$base).Host) -or
                (!$isStatus -and $data.status -ne "healthy")) {
                $failureKind = "invalid-api-body"
            } elseif ($isStatus -and $PinIdentity -and ($data.macAddress -isnot [string] -or
                $data.macAddress.Replace("-", ":") -ne $Device.ExpectedMac)) {
                $failureKind = "identity-mismatch"
            } elseif ($data.degraded -or $data.memory.critical -or $data.memory.degraded -or
                $data.memoryDegradation.active -or ($data.features -and
                    @($data.features.PSObject.Properties | Where-Object Value -eq "no-memory").Count)) {
                $failureKind = "device-degraded"
            }
            if ($isStatus -and $failureKind -in @("", "device-degraded")) {
                if ($PinIdentity) { $verifiedIdentity = $true }
                $memory = $data.memory
                if (($memory.dram8Free -is [int] -or $memory.dram8Free -is [long]) -and $memory.dram8Free -ge 0) {
                    $dramFree = $memory.dram8Free
                }
                if (($memory.dram8Largest -is [int] -or $memory.dram8Largest -is [long]) -and $memory.dram8Largest -ge 0) {
                    $dramLargest = $memory.dram8Largest
                }
                if ($memory.guardLevel -is [string] -and $memory.guardLevel -in @("NORMAL", "WARN", "SEVERE", "CRITICAL")) {
                    $guardLevel = $memory.guardLevel
                }
                if ($PinIdentity -and !$failureKind -and ($null -eq $dramFree -or $null -eq $dramLargest)) {
                    $failureKind = "missing-internal-memory"
                }
            }
        }
        if ($failureKind) {
            $success = $false
            $message = $failureKind
        }
    }

    if ($status -eq 503) { $script:http503++ }

    # A structured 503 is expected backpressure on no-PSRAM devices, not a crash.
    if (!$hostDeadline -and $failureKind -eq "http-503" -and $curlExit -eq 0 -and $status -eq 503 -and $null -ne $body) {
        $props = @($body.PSObject.Properties.Name)
        $code = if ($props -contains "code") { [string]$body.code } else { "" }
        $hasRetry = $props -contains "retryAfter"
        $text = if ($props -contains "message") { [string]$body.message } else { "" }
        if ($code -eq 503 -and $hasRetry -and $text -match "memory pressure|low memory|memory guard|temporarily unavailable") {
            $success = $true
            $degraded = $true
            $script:httpDegraded++
            $failureKind = "http-503-controlled"
            $message = "controlled 503: memory pressure"
        }
    }

    if ($curlExit -eq 18) { $script:httpCurl18++ }
    if ($curlExit -eq 28) { $script:httpCurl28++ }

    $script:httpTotal++
    if (-not $success) {
        $script:httpFailures++
        Write-Event @{ t = (Get-Date).ToUniversalTime().ToString("o"); type = "http-failure"; cycle = $Cycle; device = $Device.Name; port = $Device.Port; check = $Check.Name; url = $base + $Check.Path; status = $status; curlExit = $curlExit; failureKind = $failureKind; message = $message }
    }

    return [pscustomobject]@{
        Timestamp = (Get-Date).ToUniversalTime().ToString("o")
        Cycle = $Cycle
        Device = $Device.Name
        Port = $Device.Port
        Url = $base + $Check.Path
        Check = $Check.Name
        Scope = $Device.HttpScope
        Status = $status
        CurlExit = $curlExit
        FailureKind = $failureKind
        Success = $success
        Skipped = $false
        Degraded = $degraded
        ElapsedMs = [Math]::Round($sw.Elapsed.TotalMilliseconds, 3)
        CurlElapsedMs = $curlElapsedMs
        HostDeadlineExceeded = $hostDeadline
        WaitFirstByteMs = $waitFirstByteMs
        DeclaredBodyBytes = $declaredBytes
        ConnectMs = $connectMs
        FirstByteMs = $firstByteMs
        BodyMs = $bodyMs
        WireBodyBytes = $wireBytes
        Dram8Free = $dramFree
        Dram8Largest = $dramLargest
        GuardLevel = $guardLevel
        IdentityVerified = $verifiedIdentity
        Message = $message
    }
}

function Write-HttpRows {
    param([object[]]$Rows)
    if ($Rows.Count -eq 0) { return }
    if (-not (Test-Path -LiteralPath $httpPath)) {
        $Rows | Export-Csv -LiteralPath $httpPath -NoTypeInformation -Encoding UTF8
    } else {
        $Rows | Export-Csv -LiteralPath $httpPath -NoTypeInformation -Encoding UTF8 -Append
    }
}

function Get-D6InputHashes {
    return [ordered]@{
        monitor = (Get-FileHash -LiteralPath $PSCommandPath -Algorithm SHA256 -ErrorAction Stop).Hash
        reader = (Get-FileHash -LiteralPath (Join-Path $projectRoot 'scripts/test-device-health.js') -Algorithm SHA256 -ErrorAction Stop).Hash
        fleet = (Get-FileHash -LiteralPath $fleetPath -Algorithm SHA256 -ErrorAction Stop).Hash
    }
}

function Invoke-BoundCapture {
    param([object]$Device, [string[]]$Arguments)
    # Only this child receives the expected address. EOF tells it to close
    # its serial reader if the parent disappears or a USB check fails.
    $start = [Diagnostics.ProcessStartInfo]::new()
    $start.FileName = (Get-Command node -CommandType Application | Select-Object -First 1).Source
    $start.WorkingDirectory = $projectRoot
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.RedirectStandardInput = $true
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    $start.EnvironmentVariables["FASTBEE_EXPECTED_STA"] = ([uri]$Device.Url).Host
    $start.Arguments = (@($Arguments + '--watch-parent' | ForEach-Object {
        if ($_ -match '["\r\n]') { throw "Invalid capture argument." }
        '"' + $_ + '"'
    }) -join ' ')
    Assert-MonitorUsbIdentity -Device $Device
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $nextBeat = 60
    $previousBeat = 0
    $previousWall = [datetime]::UtcNow
    $child = [Diagnostics.Process]::Start($start)
    try {
        $stdout = $child.StandardOutput.ReadToEndAsync()
        $stderr = $child.StandardError.ReadToEndAsync()
        while (!$child.WaitForExit(30000)) {
            if ($timer.Elapsed.TotalSeconds -gt $SerialSeconds + 30) { throw "Serial reader exceeded its time budget." }
            Assert-MonitorUsbIdentity -Device $Device
            if ($pinnedSerialOnly -and $timer.Elapsed.TotalSeconds -ge $nextBeat) {
                $now = [datetime]::UtcNow
                $elapsed = $timer.ElapsedMilliseconds
                Write-Event @{ t = $now.ToString('o'); type = 'd6-heartbeat'
                    elapsedMs = $elapsed; usbMatched = $true }
                if ($elapsed - $previousBeat -gt 90000 -or $now -le $previousWall -or
                    ($now - $previousWall).TotalSeconds -gt 90) { throw "D6 heartbeat interrupted." }
                $previousBeat = $elapsed
                $previousWall = $now
                $nextBeat += 60
            }
        }
        if ($timer.Elapsed.TotalSeconds -gt $SerialSeconds + 30) { throw "Serial reader completed late." }
        Assert-MonitorUsbIdentity -Device $Device
        # Never persist raw output from the restricted path.
        return $child.ExitCode
    } finally {
        $child.StandardInput.Close()
        try {
            if (!$child.WaitForExit(5000)) {
                if ($PSVersionTable.PSVersion.Major -ge 7) { $child.Kill($true) }
                else {
                    # Windows PowerShell lacks Process.Kill(entireProcessTree).
                    & "$env:SystemRoot\System32\taskkill.exe" /PID $child.Id /T /F | Out-Null
                }
                if (!$child.WaitForExit(5000)) { throw "Serial process tree did not stop." }
            }
        } finally { $child.Dispose() }
    }
}

function Invoke-SerialSnapshot {
    param([int]$Cycle, [object[]]$Devices)
    $suffix = if ($PinIdentity) { "-" + $devices[0].Port } else { "" }
    $jsonPath = Join-Path $runDir ("serial-{0:D5}{1}.json" -f $Cycle,$suffix)
    if (Test-Path -LiteralPath $jsonPath) { throw "Capture evidence already exists." }
    $ports = ($devices.Port -join ",")
    $args = @("scripts/test-device-health.js", "--ports", $ports, "--seconds", $SerialSeconds, "--json", $jsonPath)
    if ($NoMqtt) { $args += "--no-mqtt" }
    if ($PinIdentity) {
        $args += "--require-sta"
        foreach ($device in $devices) { Assert-MonitorUsbIdentity -Device $device }
    }
    if ($pinnedSerialOnly) {
        $receipt = [ordered]@{
            started = [datetime]::UtcNow.ToString('o'); formalAcceptance = $false
            before = Get-D6InputHashes; after = $null; inputUnchanged = $null
            childExit = $null; resultSha256 = $null; completed = $false
        }
        $receiptPath = "$jsonPath.receipt.json"
        if (Test-Path -LiteralPath $receiptPath) { throw "Capture receipt already exists." }
        try {
            $exitCode = Invoke-BoundCapture -Device $devices[0] -Arguments $args
            $receipt.childExit = $exitCode
        } finally {
            # Parent-side evidence survives a reader failure or loss of USB.
            # Missing end hashes mean unknown, never a claim of input drift.
            $receipt.ended = [datetime]::UtcNow.ToString('o')
            try {
                $receipt.after = Get-D6InputHashes
                $receipt.inputUnchanged = ($receipt.before | ConvertTo-Json -Compress) -ceq ($receipt.after | ConvertTo-Json -Compress)
            } catch { $receipt.inputUnchanged = $null }
            if (Test-Path -LiteralPath $jsonPath -PathType Leaf) {
                try { $receipt.resultSha256 = (Get-FileHash -LiteralPath $jsonPath -Algorithm SHA256 -ErrorAction Stop).Hash }
                catch { $receipt.resultSha256 = $null }
            }
            $receipt.completed = $receipt.childExit -eq 0 -and $receipt.inputUnchanged -eq $true -and !!$receipt.resultSha256
            $receipt | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $receiptPath -Encoding UTF8
        }
        if (!$receipt.completed) { $exitCode = 1 }
        $output = "Restricted serial capture exited with code $exitCode."
    } elseif ($NoMqtt -and $PinIdentity) {
        $exitCode = Invoke-BoundCapture -Device $devices[0] -Arguments $args
        $output = "Restricted serial capture exited with code $exitCode."
    } else {
        $output = & node @args 2>&1 | Out-String
        $exitCode = $LASTEXITCODE
    }
    if ($exitCode -ne 0) {
        $script:serialCaptureFailures++
        $commandErrorMessage = ($output.Trim() | Select-Object -Last 4) -join " "
        if ($commandErrorMessage -match '系统找不到指定的文件|FileNotFoundError') {
            Write-Event @{ t = (Get-Date).ToUniversalTime().ToString("o"); type = "serial-port-missing"; cycle = $Cycle; exitCode = $exitCode; message = $commandErrorMessage }
        } elseif ($commandErrorMessage -match 'Access is denied|PermissionError') {
            Write-Event @{ t = (Get-Date).ToUniversalTime().ToString("o"); type = "serial-port-busy"; cycle = $Cycle; exitCode = $exitCode; message = $commandErrorMessage }
        } else {
            Write-Event @{ t = (Get-Date).ToUniversalTime().ToString("o"); type = "serial-command-error"; cycle = $Cycle; exitCode = $exitCode; message = $commandErrorMessage }
        }
    }
    $snapshot = $null
    if (Test-Path -LiteralPath $jsonPath) {
        try { $snapshot = Get-Content -LiteralPath $jsonPath -Raw -Encoding UTF8 | ConvertFrom-Json } catch { }
    }
    if ($null -eq $snapshot) {
        $snapshot = [pscustomobject]@{ success = $false; results = @(); duration = $null }
        $script:serialCaptureFailures++
        Write-Event @{ t = (Get-Date).ToUniversalTime().ToString("o"); type = "serial-capture-error"; cycle = $Cycle; message = ($output.Trim() | Select-Object -Last 4) -join " " }
    }

    $results = @($snapshot.results)
    if ($PinIdentity -and ($results.Count -ne 1 -or $results[0].port -ne $devices[0].Port)) {
        throw "Missing or unexpected port in serial capture."
    }
    $observedPorts = @($results | ForEach-Object { [string]$_.port })
    foreach ($missingPort in @($devices.Port | Where-Object { $observedPorts -notcontains $_ })) {
        $script:serialMissingPorts++
        Write-Event @{ t = (Get-Date).ToUniversalTime().ToString("o"); type = "serial-port-missing"; cycle = $Cycle; device = $missingPort }
    }
    foreach ($result in $results) {
        $script:serialTotal++
        $failed = [string]$result.status -eq "failed" -or [string]$result.status -eq "error"
        if ($failed) {
            $script:serialFailures++
            Write-Event @{ t = (Get-Date).ToUniversalTime().ToString("o"); type = "serial-failure"; cycle = $Cycle; device = [string]$result.port; status = [string]$result.status; telemetry = $result.telemetry; bootLog = [string]$result.bootLog }
        } elseif ([string]$result.status -eq "unknown") {
            # A short monitor window may legitimately receive no line. Track
            # that capture gap separately from an explicit health failure.
            $script:serialUnknown++
            if ([string]::IsNullOrWhiteSpace([string]$result.bootLog)) {
                Write-Event @{ t = (Get-Date).ToUniversalTime().ToString("o"); type = "serial-capture-silent"; cycle = $Cycle; device = [string]$result.port; telemetry = $result.telemetry }
            } else {
                Write-Event @{ t = (Get-Date).ToUniversalTime().ToString("o"); type = "serial-capture-gap"; cycle = $Cycle; device = [string]$result.port; telemetry = $result.telemetry }
            }
        }

        $port = [string]$result.port
        $telemetry = $result.telemetry
        $uptime = $null
        if ($telemetry -and $telemetry.PSObject.Properties.Name -contains "uptime") {
            # test-device-health exposes telemetry summaries. Accept the new
            # `{ last: seconds }` shape and the legacy numeric shape so a
            # parser enhancement cannot stop a long-running monitor.
            $uptimeValue = $telemetry.uptime
            if ($uptimeValue -and $uptimeValue.PSObject.Properties.Name -contains "last" -and
                $uptimeValue.samples -gt 0 -and $null -ne $uptimeValue.last) {
                $uptime = [double]$uptimeValue.last
            } elseif ($uptimeValue -is [ValueType]) {
                $uptime = [double]$uptimeValue
            }
        }
        # Uptime is reported in seconds; tolerate a short capture gap but
        # record any real reboot/reset immediately.
        if ($null -ne $uptime -and $script:previousUptime.ContainsKey($port) -and $uptime -lt ($script:previousUptime[$port] - 5)) {
            $previous = $script:previousUptime[$port]
            $window = [Math]::Max(600.0, [double]($IntervalSeconds + $devices.Count * ($SerialSeconds + 3 * $HttpTimeoutSec)))
            if ($previous -le 4294967 -and (4294967 - $previous + $uptime) -le $window) {
                $script:serialCaptureFailures++
                Write-Event @{ t = (Get-Date).ToUniversalTime().ToString("o"); type = "uptime-ambiguous"; cycle = $Cycle; device = $port; previous = $previous; current = $uptime }
                $telemetry | Add-Member -NotePropertyName uptimeAmbiguous -NotePropertyValue 1 -Force
            } else {
                $script:uptimeResets++
                Write-Event @{ t = (Get-Date).ToUniversalTime().ToString("o"); type = "uptime-reset"; cycle = $Cycle; device = $port; previous = $previous; current = $uptime }
                $telemetry | Add-Member -NotePropertyName uptimeResets -NotePropertyValue ([long]$telemetry.uptimeResets + 1) -Force
            }
        }
        if ($null -ne $uptime) { $script:previousUptime[$port] = $uptime }

        $record = [ordered]@{
            t = (Get-Date).ToUniversalTime().ToString("o")
            cycle = $Cycle
            port = $port
            status = [string]$result.status
            telemetry = $telemetry
            capture = $result.capture
            bootLog = [string]$result.bootLog
        }
        ($record | ConvertTo-Json -Compress -Depth 8) | Add-Content -LiteralPath $serialPath -Encoding UTF8
    }

    return [pscustomobject]@{ ExitCode = $exitCode; Snapshot = $snapshot; Results = $results }
}

function Update-DeviceHttpScopes {
    param([object[]]$SerialResults, [int]$Cycle, [object[]]$Targets = $devices)

    if ($PinIdentity) {
        foreach ($device in $Targets) {
            $serial = @($SerialResults | Where-Object { $_.port -eq $device.Port })
            if ($serial.Count -ne 1 -or $serial[0].status -ne "success" -or
                $serial[0].telemetry.networkMode -ne "STA" -or
                $serial[0].telemetry.staReports -lt 2 -or $serial[0].telemetry.staAddressChanged -or
                $serial[0].telemetry.staInterrupted -or $serial[0].telemetry.uptimeResets -or
                $serial[0].telemetry.uptimeAmbiguous -or $serial[0].telemetry.serialOverflows -or $serial[0].telemetry.serialDecodeErrors -or
                $serial[0].telemetry.taskStack.bootMarkers -or
                ($NoMqtt -and ($true -ne $serial[0].telemetry.staMatched -or $true -ne $serial[0].telemetry.staCoverage)) -or
                (!$NoMqtt -and $serial[0].telemetry.ip -ne ([uri]$device.Url).Host)) {
                throw "STA identity missing or changed on $($device.Port)."
            }
            Assert-MonitorUsbIdentity -Device $device
        }
    }
    foreach ($result in $SerialResults) {
        $device = $devices | Where-Object { $_.Port -eq [string]$result.port } | Select-Object -First 1
        if ($null -eq $device -or $null -eq $result.telemetry) { continue }
        if ($device.HttpSkip) {
            $device.HttpScope = "unavailable"
            continue
        }
        $mode = [string]$result.telemetry.networkMode
        if ([string]::IsNullOrWhiteSpace($mode)) { continue }

        $previousMode = if ($script:lastNetworkMode.ContainsKey($device.Port)) {
            [string]$script:lastNetworkMode[$device.Port]
        } else { "" }
        $script:lastNetworkMode[$device.Port] = $mode

        # The AP address (normally 192.168.4.1) is local to the device hotspot
        # and is not routed from the monitor host's STA LAN. Do not turn that
        # expected topology into three HTTP service failures every cycle.
        if ($mode -eq "AP") {
            $device.HttpScope = "ap-not-routed"
        } elseif ($mode -eq "STA") {
            $device.HttpScope = "sta"
            if (-not [string]::IsNullOrWhiteSpace([string]$result.telemetry.ip)) {
                if ($FleetFile) {
                    if ($result.telemetry.ip -ne ([uri]$device.Url).Host) {
                        throw "STA address changed on $($device.Port). Verify the fleet before restarting."
                    }
                } else {
                    $device.Url = "http://$([string]$result.telemetry.ip)"
                }
            }
        } else {
            $device.HttpScope = "unavailable"
        }

        if ($mode -ne $previousMode) {
            Write-Event @{
                t = (Get-Date).ToUniversalTime().ToString("o")
                type = "network-scope-change"
                cycle = $Cycle
                device = $device.Name
                port = $device.Port
                previousMode = $previousMode
                mode = $mode
                scope = $device.HttpScope
                ip = [string]$result.telemetry.ip
            }
        }
    }
}

function Update-ElapsedMonitorTime {
    $sessionSeconds = $script:sessionTimer.Elapsed.TotalSeconds
    $script:elapsedMonitorSeconds = $script:elapsedAtSessionStart + $sessionSeconds
    $script:durationComplete = $script:elapsedMonitorSeconds -ge $script:requiredDurationSeconds -and
        $script:elapsedMonitorSeconds -ge $script:sampleDeadline -and
        (!$script:windowClosed -or $script:coverageComplete)
}

function Add-MonitorSample {
    param([string]$Key, [double]$Mono, [double]$Wall)
    if (!$script:sampleSpans.ContainsKey($Key)) {
        $script:sampleSpans[$Key] = [ordered]@{
            key = $Key; samples = 1; firstMono = $Mono; firstWall = $Wall
            lastMono = $Mono; lastWall = $Wall; maxGap = 0.0; invalidClock = $false
        }
        return
    }
    $span = $script:sampleSpans[$Key]
    $monoGap = $Mono - $span.lastMono
    $wallGap = $Wall - $span.lastWall
    if ($monoGap -le 0 -or $wallGap -le 0) { $span.invalidClock = $true }
    $span.maxGap = [Math]::Max($span.maxGap, [Math]::Max($monoGap, $wallGap))
    $span.lastMono = $Mono
    $span.lastWall = $Wall
    $span.samples++
}

function Test-MonitorCoverage {
    param([object[]]$SerialStats)
    if ($script:resumeCount -or !$script:cycleCount) { return $false }
    if ($pinnedSerialOnly -and $script:requiredDurationSeconds -ge 86400) {
        return ($SerialStats.Count -eq 1 -and $SerialStats[0].windows -eq 1 -and
            $SerialStats[0].d6Continuous24hWindows -eq 1 -and
            $SerialStats[0].d6LongestObservedSpanMs -ge 1000 * $script:requiredDurationSeconds -and
            $SerialStats[0].d6LongestObservedWallSpanMs -ge 1000 * $script:requiredDurationSeconds)
    }
    foreach ($device in $devices) {
        $channels = @()
        if (!$NoSerial) { $channels += "serial" }
        if (!$NoHttp) { $channels += $httpChecks.Name }
        foreach ($channel in $channels) {
            $span = $script:sampleSpans["$($device.Port)/$channel"]
            if (!$span -or $span.samples -lt 2 -or $span.samples -ne $script:cycleCount -or
                $span.invalidClock -or $span.maxGap -gt 600 -or
                $span.lastMono - $span.firstMono -lt $script:requiredDurationSeconds -or
                $span.lastWall - $span.firstWall -lt $script:requiredDurationSeconds) { return $false }
        }
    }
    return $true
}

function Test-HttpRowOperational {
    param([object]$Row)
    return ([string]$Row.Success -eq "True" -and
        [string]$Row.Degraded -ne "True" -and
        [int]$Row.CurlExit -eq 0 -and
        [int]$Row.Status -ge 200 -and [int]$Row.Status -lt 300)
}

function Update-DeviceHttpAvailability {
    param(
        [object]$Device,
        [object[]]$Rows,
        [int]$Cycle
    )
    $attempted = @($Rows | Where-Object { -not $_.Skipped })
    if ($attempted.Count -eq 0) { return }

    $state = $script:httpDeviceState[$Device.Port]
    $cycleSuccessful = @($attempted | Where-Object { -not (Test-HttpRowOperational -Row $_) }).Count -eq 0
    $state.AttemptedCycles++
    if ($cycleSuccessful) {
        $state.SuccessfulCycles++
        if ($state.WasSuccessful -eq $false) {
            $state.Recoveries++
            Write-Event @{
                t = (Get-Date).ToUniversalTime().ToString("o")
                type = "http-recovered"
                cycle = $Cycle
                device = $Device.Name
                port = $Device.Port
                afterConsecutiveFailures = $state.ConsecutiveFailures
            }
        }
        $state.ConsecutiveFailures = 0
        $state.WasSuccessful = $true
        return
    }

    $state.ConsecutiveFailures++
    if ($state.ConsecutiveFailures -gt $state.MaxConsecutiveFailures) {
        $state.MaxConsecutiveFailures = $state.ConsecutiveFailures
    }
    if ($state.WasSuccessful -ne $false) {
        $failures = @($attempted | Where-Object { -not (Test-HttpRowOperational -Row $_) } | ForEach-Object {
            [ordered]@{ check = $_.Check; status = $_.Status; curlExit = $_.CurlExit; failureKind = $_.FailureKind }
        })
        Write-Event @{
            t = (Get-Date).ToUniversalTime().ToString("o")
            type = "http-outage-start"
            cycle = $Cycle
            device = $Device.Name
            port = $Device.Port
            failures = $failures
        }
    }
    $state.WasSuccessful = $false
}

function Get-MonitorPercentile {
    param([double[]]$Values, [double]$Percentile)
    if ($null -eq $Values -or $Values.Count -eq 0) { return $null }
    $sorted = @($Values | Sort-Object)
    $index = [Math]::Max(0, [Math]::Min($sorted.Count - 1, [Math]::Ceiling($Percentile * $sorted.Count) - 1))
    return [double]$sorted[$index]
}

function Get-SerialCoverage {
    # A window without a D6 summary is unobserved. Its duration alone
    # cannot establish whether a snapshot was due, skipped or lost.
    $stats = @{}
    foreach ($device in $devices) {
        $stats[$device.Port] = [ordered]@{
            port = $device.Port; windows = 0; windowsWithoutDram = 0
            windowsWithoutLargest = 0; windowsWithoutD6 = 0
            d6Summaries = 0; d6Skips = 0; d6MinHwmBytes = $null; d6ObservedMinimumBytes = $null
            windowsWithoutD6GroupChecks = 0; windowsWithoutD6Timing = 0
            d6ValidGroups = 0; d6BadFrames = 0; d6IncompleteGroups = 0
            d6UnknownOwnerRows = 0; d6EventsOmitted = 0
            d6GateSamples = 0; d6GateChanges = 0; d6GateEventsOmitted = 0
            d6GateOutputFailures = 0; d6GateFlagErrors = 0; d6GateFlagMask = 0
            d6BadFrameMissingPrefix = 0; d6BadFrameMultiplePrefixes = 0
            d6BadFrameMissingEnd = 0; d6BadFrameUnterminated = 0
            serialOverflows = 0; serialDecodeErrors = 0
            d6GapsOver600s = 0; d6GapsUnder300s = 0
            d6BootMarkers = 0; d6Below512Windows = 0; windowsWithoutD6WallTiming = 0
            d6WallGapsOver600s = 0; d6WallGapsUnder300s = 0
            d6WallMaxGapMs = $null; d6LongestObservedWallSpanMs = $null
            d6MaxGapMs = $null; d6LongestObservedSpanMs = $null; d6Continuous24hWindows = 0
            observedDramSpanMs = $null; dramMinimum = $null; largestMinimum = $null
        }
    }
    if (Test-Path -LiteralPath $serialPath -PathType Leaf) {
        Get-Content -LiteralPath $serialPath -Encoding UTF8 | ForEach-Object {
            $row = $_ | ConvertFrom-Json -ErrorAction Stop
            $stat = $stats[$row.port]
            $stat.windows++
            $t = $row.telemetry
            if (!$t.dramFree.samples) { $stat.windowsWithoutDram++ }
            if (!$t.largestBlock.samples) { $stat.windowsWithoutLargest++ }
            if (!$t.taskStack.summaries) { $stat.windowsWithoutD6++ }
            $stat.d6Summaries += [long]$t.taskStack.summaries
            $windowSkips = 0
            foreach ($reason in $t.taskStack.skips.PSObject.Properties) {
                $windowSkips += [long]$reason.Value
            }
            $stat.d6Skips += $windowSkips
            $stack = $t.taskStack
            $lowStack = ($null -ne $stack.minHwmBytes -and $stack.minHwmBytes -lt 512) -or
                ($null -ne $stack.observedMinimumBytes -and $stack.observedMinimumBytes -lt 512)
            if ($lowStack) { $stat.d6Below512Windows++ }
            $stat.d6BootMarkers += [long]$stack.bootMarkers
            $stat.serialOverflows += [long]$t.serialOverflows
            $stat.serialDecodeErrors += [long]$t.serialDecodeErrors
            if ($null -eq $stack.validGroups) {
                # Older snapshots counted summary lines only. Their groups are unknown.
                $stat.windowsWithoutD6GroupChecks++
            } else {
                $stat.d6ValidGroups += [long]$stack.validGroups
                $stat.d6BadFrames += [long]$stack.badFrames
                $stat.d6IncompleteGroups += [long]$stack.incompleteGroups
                $stat.d6UnknownOwnerRows += [long]$stack.unknownOwnerRows
                $stat.d6EventsOmitted += [long]$stack.eventsOmitted
                $stat.d6GateSamples += [long]$stack.gateSamples
                $stat.d6GateChanges += [long]$stack.gateChanges
                $stat.d6GateEventsOmitted += [long]$stack.gateEventsOmitted
                $stat.d6GateOutputFailures += [long]$stack.gateOutputFailures
                $stat.d6GateFlagErrors += [long]$stack.gateFlagErrors
                $stat.d6GateFlagMask = $stat.d6GateFlagMask -bor [long]$stack.gateFlagMask
                $stat.d6BadFrameMissingPrefix += [long]$stack.badFrameMissingPrefix
                $stat.d6BadFrameMultiplePrefixes += [long]$stack.badFrameMultiplePrefixes
                $stat.d6BadFrameMissingEnd += [long]$stack.badFrameMissingEnd
                $stat.d6BadFrameUnterminated += [long]$stack.badFrameUnterminated
            }
            # Offsets are local to one open serial handle. Never join windows,
            # infer a missed count from elapsed time or reuse a prior boot's task IDs.
            if ($stack.timingAvailable -ne $true -or $null -eq $stack.wallSpanMs) {
                $stat.windowsWithoutD6WallTiming++
            } else {
                $stat.d6WallGapsOver600s += [long]$stack.wallGapsOver600s
                $stat.d6WallGapsUnder300s += [long]$stack.wallGapsUnder300s
                if ($null -ne $stack.wallMaxGapMs -and ($null -eq $stat.d6WallMaxGapMs -or $stack.wallMaxGapMs -gt $stat.d6WallMaxGapMs)) {
                    $stat.d6WallMaxGapMs = $stack.wallMaxGapMs
                }
                if ($null -eq $stat.d6LongestObservedWallSpanMs -or $stack.wallSpanMs -gt $stat.d6LongestObservedWallSpanMs) {
                    $stat.d6LongestObservedWallSpanMs = $stack.wallSpanMs
                }
            }
            if ($stack.timingAvailable -ne $true -or $null -eq $stack.validSpanMs) {
                $stat.windowsWithoutD6Timing++
            } else {
                $stat.d6GapsOver600s += [long]$stack.gapsOver600s
                $stat.d6GapsUnder300s += [long]$stack.gapsUnder300s
                if ($null -ne $stack.maxGapMs -and ($null -eq $stat.d6MaxGapMs -or $stack.maxGapMs -gt $stat.d6MaxGapMs)) {
                    $stat.d6MaxGapMs = $stack.maxGapMs
                }
                if ($null -eq $stat.d6LongestObservedSpanMs -or $stack.validSpanMs -gt $stat.d6LongestObservedSpanMs) {
                    $stat.d6LongestObservedSpanMs = $stack.validSpanMs
                }
                # Coverage and the 512 B safety threshold are distinct. A low
                # watermark still fails the health check and monitor exit.
                if (($row.status -eq "success" -or ($row.status -eq "failed" -and $lowStack)) -and
                    $true -eq $t.staMatched -and $true -eq $t.staCoverage -and $t.staReports -ge 2 -and
                    $stack.continuous24h -eq $true -and !$stack.bootMarkers -and
                    !$t.uptimeResets -and !$t.uptimeAmbiguous -and !$t.staAddressChanged -and !$t.staInterrupted -and
                    !$t.serialOverflows -and !$t.serialDecodeErrors -and !$stack.gateEventsOmitted -and
                    !$stack.gateOutputFailures -and !$stack.gateFlagErrors -and
                    $stack.wallSpanMs -ge 86400000 -and $stack.wallMinGapMs -ge 300000 -and
                    $null -ne $stack.wallMaxGapMs -and $stack.wallMaxGapMs -le 600000 -and
                    !$stack.wallGapsOver600s -and !$stack.wallGapsUnder300s -and
                    $stack.validSpanMs -ge 86400000 -and $stack.minGapMs -ge 300000 -and
                    $null -ne $stack.maxGapMs -and $stack.maxGapMs -le 600000 -and
                    $stack.validGroups -ge 145 -and $stack.validGroups -eq $stack.summaries -and
                    !$stack.incompleteGroups -and !$stack.badFrames -and !$stack.eventsOmitted -and
                    !$stack.gapsOver600s -and !$stack.gapsUnder300s -and !$windowSkips) {
                    $stat.d6Continuous24hWindows++
                }
            }
            if ($null -ne $row.capture.dramSpanMs) {
                $stat.observedDramSpanMs = [long]$stat.observedDramSpanMs + [long]$row.capture.dramSpanMs
            }
            $values = @{
                dramMinimum = $t.dramFree.min; largestMinimum = $t.largestBlock.min
                d6MinHwmBytes = $t.taskStack.minHwmBytes
                d6ObservedMinimumBytes = $stack.observedMinimumBytes
            }
            foreach ($key in $values.Keys) {
                if ($null -ne $values[$key] -and ($null -eq $stat[$key] -or $values[$key] -lt $stat[$key])) {
                    $stat[$key] = $values[$key]
                }
            }
        }
    }
    foreach ($device in $devices) { [pscustomobject]$stats[$device.Port] }
}

function Get-HttpDeviceSummaries {
    $allRows = if (Test-Path -LiteralPath $httpPath -PathType Leaf) {
        @(Import-Csv -LiteralPath $httpPath)
    } else { @() }

    $summaries = @()
    foreach ($device in $devices) {
        $deviceRows = @($allRows | Where-Object { ([string]$_.Port).ToUpperInvariant() -eq $device.Port })
        $attempted = @($deviceRows | Where-Object { [string]$_.Skipped -ne "True" })
        $successfulChecks = @($attempted | Where-Object { Test-HttpRowOperational -Row $_ })
        $cycleGroups = @($attempted | Group-Object Cycle | Sort-Object { [int]$_.Name })
        $successfulCycles = 0
        $currentFailures = 0
        $maxFailures = 0
        $recoveries = 0
        $wasSuccessful = $null
        foreach ($group in $cycleGroups) {
            $cycleSuccessful = @($group.Group | Where-Object { -not (Test-HttpRowOperational -Row $_) }).Count -eq 0
            if ($cycleSuccessful) {
                $successfulCycles++
                if ($wasSuccessful -eq $false) { $recoveries++ }
                $currentFailures = 0
                $wasSuccessful = $true
            } else {
                $currentFailures++
                if ($currentFailures -gt $maxFailures) { $maxFailures = $currentFailures }
                $wasSuccessful = $false
            }
        }

        $latencies = @($attempted | ForEach-Object { [double]$_.ElapsedMs })
        $statusRows = @($attempted | Where-Object Check -eq "api-status")
        $memory = foreach ($key in @("Dram8Free", "Dram8Largest")) {
            $measurements = @($statusRows | Where-Object { [string]$_.$key -match '^\d+$' } | ForEach-Object { [long]$_.$key })
            [ordered]@{
                metric = $key; samples = $measurements.Count; missing = $statusRows.Count - $measurements.Count
                minimum = ($measurements | Measure-Object -Minimum).Minimum
                first = $measurements[0]; last = $measurements[-1]
                drop = if ($measurements.Count -ge 2) { $measurements[0] - $measurements[-1] } else { $null }
            }
        }
        $statusCounts = @($attempted | Group-Object Status | Sort-Object { [int]$_.Name } | ForEach-Object {
            [ordered]@{ status = [int]$_.Name; count = $_.Count }
        })
        $curlExitCounts = @($attempted | Group-Object CurlExit | Sort-Object { [int]$_.Name } | ForEach-Object {
            [ordered]@{ exitCode = [int]$_.Name; count = $_.Count }
        })
        $liveState = $script:httpDeviceState[$device.Port]
        $checkRate = if ($attempted.Count -gt 0) { [Math]::Round(100.0 * $successfulChecks.Count / $attempted.Count, 4) } else { 0.0 }
        $cycleRate = if ($cycleGroups.Count -gt 0) { [Math]::Round(100.0 * $successfulCycles / $cycleGroups.Count, 4) } else { 0.0 }
        $summaries += [pscustomobject][ordered]@{
            name = $device.Name
            port = $device.Port
            url = $device.Url
            attemptedChecks = $attempted.Count
            internalMemory = $memory
            successfulChecks = $successfulChecks.Count
            failedChecks = $attempted.Count - $successfulChecks.Count
            successRatePct = $checkRate
            attemptedCycles = $cycleGroups.Count
            successfulCycles = $successfulCycles
            cycleSuccessRatePct = $cycleRate
            p95Ms = Get-MonitorPercentile -Values $latencies -Percentile 0.95
            p99Ms = Get-MonitorPercentile -Values $latencies -Percentile 0.99
            statusCounts = $statusCounts
            curlExitCounts = $curlExitCounts
            curl18 = @($attempted | Where-Object { [int]$_.CurlExit -eq 18 }).Count
            curl28 = @($attempted | Where-Object { [int]$_.CurlExit -eq 28 }).Count
            http503 = @($attempted | Where-Object { [int]$_.Status -eq 503 }).Count
            controlled503 = @($attempted | Where-Object { [string]$_.Degraded -eq "True" }).Count
            currentConsecutiveFailures = if ($null -ne $liveState) { $liveState.ConsecutiveFailures } else { $currentFailures }
            maxConsecutiveFailures = [Math]::Max($maxFailures, $(if ($null -ne $liveState) { $liveState.MaxConsecutiveFailures } else { 0 }))
            recoveries = [Math]::Max($recoveries, $(if ($null -ne $liveState) { $liveState.Recoveries } else { 0 }))
        }
    }
    return $summaries
}

function Restore-ResumeArtifacts {
    if (-not $resumeRequested) { return }

    $httpRows = if (Test-Path -LiteralPath $httpPath -PathType Leaf) {
        @(Import-Csv -LiteralPath $httpPath)
    } else { @() }
    if ($httpRows.Count -gt 0) {
        $attempted = @($httpRows | Where-Object { [string]$_.Skipped -ne "True" })
        $script:httpTotal = $attempted.Count
        $script:httpFailures = @($attempted | Where-Object { [string]$_.Success -ne "True" }).Count
        $script:httpDegraded = @($attempted | Where-Object { [string]$_.Degraded -eq "True" }).Count
        $script:httpCurl18 = @($attempted | Where-Object { [int]$_.CurlExit -eq 18 }).Count
        $script:httpCurl28 = @($attempted | Where-Object { [int]$_.CurlExit -eq 28 }).Count
        $script:http503 = @($attempted | Where-Object { [int]$_.Status -eq 503 }).Count
        $script:httpSkippedAp = @($httpRows | Where-Object { [string]$_.Skipped -eq "True" -and [string]$_.Scope -eq "ap-not-routed" }).Count
        $script:httpSkippedUnavailable = @($httpRows | Where-Object { [string]$_.Skipped -eq "True" -and [string]$_.Scope -ne "ap-not-routed" }).Count
        $maxHttpCycle = @($httpRows | ForEach-Object { [int]$_.Cycle } | Measure-Object -Maximum).Maximum
        if ($null -ne $maxHttpCycle) { $script:cycleCount = [Math]::Max($script:cycleCount, [int]$maxHttpCycle) }

        foreach ($device in $devices) {
            $state = $script:httpDeviceState[$device.Port]
            $state.WasSuccessful = $null
            $state.ConsecutiveFailures = 0
            $state.MaxConsecutiveFailures = 0
            $state.Recoveries = 0
            $state.AttemptedCycles = 0
            $state.SuccessfulCycles = 0
            $deviceRows = @($attempted | Where-Object { ([string]$_.Port).ToUpperInvariant() -eq $device.Port })
            foreach ($group in @($deviceRows | Group-Object Cycle | Sort-Object { [int]$_.Name })) {
                $cycleSuccessful = @($group.Group | Where-Object { -not (Test-HttpRowOperational -Row $_) }).Count -eq 0
                $state.AttemptedCycles++
                if ($cycleSuccessful) {
                    $state.SuccessfulCycles++
                    if ($state.WasSuccessful -eq $false) { $state.Recoveries++ }
                    $state.ConsecutiveFailures = 0
                    $state.WasSuccessful = $true
                } else {
                    $state.ConsecutiveFailures++
                    if ($state.ConsecutiveFailures -gt $state.MaxConsecutiveFailures) {
                        $state.MaxConsecutiveFailures = $state.ConsecutiveFailures
                    }
                    $state.WasSuccessful = $false
                }
            }
        }
    }

    $serialRows = @()
    if (Test-Path -LiteralPath $serialPath -PathType Leaf) {
        $serialRows = @(Get-Content -LiteralPath $serialPath -Encoding UTF8 | ForEach-Object {
            try { $_ | ConvertFrom-Json -ErrorAction Stop } catch { $null }
        } | Where-Object { $null -ne $_ })
    }
    if ($serialRows.Count -gt 0) {
        $script:serialTotal = $serialRows.Count
        $script:serialFailures = @($serialRows | Where-Object { [string]$_.status -in @("failed", "error") }).Count
        $script:serialUnknown = @($serialRows | Where-Object { [string]$_.status -eq "unknown" }).Count
        $maxSerialCycle = @($serialRows | ForEach-Object { [int]$_.cycle } | Measure-Object -Maximum).Maximum
        if ($null -ne $maxSerialCycle) { $script:cycleCount = [Math]::Max($script:cycleCount, [int]$maxSerialCycle) }
    }

    $eventRows = @()
    if (Test-Path -LiteralPath $eventsPath -PathType Leaf) {
        $eventRows = @(Get-Content -LiteralPath $eventsPath -Encoding UTF8 | ForEach-Object {
            try { $_ | ConvertFrom-Json -ErrorAction Stop } catch { $null }
        } | Where-Object { $null -ne $_ })
    }
    if ($eventRows.Count -gt 0) {
        $script:events = $eventRows.Count
        $script:serialCaptureFailures = @($eventRows | Where-Object {
            [string]$_.type -in @("serial-command-error", "serial-capture-error", "serial-port-busy", "uptime-ambiguous") -or
            ([string]$_.type -eq "serial-port-missing" -and $_.PSObject.Properties.Name -contains "exitCode")
        }).Count
        $script:serialMissingPorts = @($eventRows | Where-Object {
            [string]$_.type -eq "serial-port-missing" -and $_.PSObject.Properties.Name -notcontains "exitCode"
        }).Count
        $script:uptimeResets = @($eventRows | Where-Object { [string]$_.type -eq "uptime-reset" }).Count
        $maxEventCycle = @($eventRows | ForEach-Object { [int]$_.cycle } | Measure-Object -Maximum).Maximum
        if ($null -ne $maxEventCycle) { $script:cycleCount = [Math]::Max($script:cycleCount, [int]$maxEventCycle) }
    }
}

function Write-State {
    param([string]$Status)
    Update-ElapsedMonitorTime
    $remainingSeconds = [Math]::Max(0, $script:requiredDurationSeconds - $script:elapsedMonitorSeconds)
    $estimatedEndAt = (Get-Date).AddSeconds($remainingSeconds)
    [ordered]@{
        stateVersion = 2
        acceptanceMode = $acceptanceMode
        readOnly = $true
        httpMethod = "GET"
        status = $Status
        runId = $runId
        startedAt = $script:startedAt.ToUniversalTime().ToString("o")
        lastUpdatedAt = (Get-Date).ToUniversalTime().ToString("o")
        estimatedEndAt = $estimatedEndAt.ToUniversalTime().ToString("o")
        requiredDurationSeconds = $script:requiredDurationSeconds
        elapsedMonitorSeconds = $script:elapsedMonitorSeconds
        resumeCount = $script:resumeCount
        monitorOptions = [ordered]@{
            intervalSeconds = $IntervalSeconds
            httpTimeoutSec = $HttpTimeoutSec
            serialSeconds = $SerialSeconds
            noMqtt = [bool]$NoMqtt
            pinIdentity = [bool]$PinIdentity
            fixedFleet = [bool]$FleetFile
            noHttp = [bool]$NoHttp
            noSerial = [bool]$NoSerial
            skipHttpPorts = @($SkipHttpPorts)
        }
        lastCycle = $script:cycleCount
        httpTotal = $script:httpTotal
        httpFailures = $script:httpFailures
        controlled503 = $script:httpDegraded
        httpSkippedAp = $script:httpSkippedAp
        httpSkippedUnavailable = $script:httpSkippedUnavailable
        curl18 = $script:httpCurl18
        curl28 = $script:httpCurl28
        http503 = $script:http503
        serialTotal = $script:serialTotal
        serialFailures = $script:serialFailures
        serialUnknown = $script:serialUnknown
        serialCaptureFailures = $script:serialCaptureFailures
        serialMissingPorts = $script:serialMissingPorts
        uptimeResets = $script:uptimeResets
        events = $script:events
        durationComplete = $script:durationComplete
        exitCode = $script:monitorExitCode
        outputDir = (Resolve-Path $runDir).Path
        devices = @($devices | ForEach-Object { [ordered]@{ name = $_.Name; port = $_.Port; url = $_.Url; scope = $_.HttpScope; expectedMac = $_.ExpectedMac; usbInstanceSha256 = $_.UsbInstanceSha256 } })
        httpDeviceState = @($devices | ForEach-Object {
            $state = $script:httpDeviceState[$_.Port]
            [ordered]@{
                name = $state.Name; port = $state.Port; wasSuccessful = $state.WasSuccessful
                consecutiveFailures = $state.ConsecutiveFailures; maxConsecutiveFailures = $state.MaxConsecutiveFailures
                recoveries = $state.Recoveries; attemptedCycles = $state.AttemptedCycles
                successfulCycles = $state.SuccessfulCycles
            }
        })
        previousUptime = @($script:previousUptime.GetEnumerator() | ForEach-Object { [ordered]@{ port = $_.Key; value = $_.Value } })
        lastNetworkMode = @($script:lastNetworkMode.GetEnumerator() | ForEach-Object { [ordered]@{ port = $_.Key; value = $_.Value } })
    } | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $statePath -Encoding UTF8
}

Restore-ResumeArtifacts
Write-State -Status "running"
$startVerb = if ($resumeRequested) { "resumed" } else { "started" }
Write-Log "Long-term monitor ${startVerb}: mode=$acceptanceMode, duration=$DurationHours h, interval=$IntervalSeconds s, run=$runId, resumeCount=$($script:resumeCount)"
Write-Log "Output: $((Resolve-Path $runDir).Path)"
Write-Log "Devices: $($devices.Name -join ', ')"

try {
    $script:sessionTimer.Start()
    Update-ElapsedMonitorTime
    while (-not $script:durationComplete -and ($MaxCycles -le 0 -or $script:cycleCount -lt $MaxCycles)) {
        $script:cycleCount++
        $cycleStarted = $script:sessionTimer.Elapsed.TotalSeconds
        Write-Log "Cycle $($script:cycleCount) started"

        $rows = @()
        foreach ($device in $devices) {
          if (!$NoSerial -and ($PinIdentity -or $device.Port -eq $devices[0].Port)) {
            $selected = if ($PinIdentity) { @($device) } else { $devices }
            $serialResult = Invoke-SerialSnapshot -Cycle $script:cycleCount -Devices $selected
            if ($PinIdentity -and $serialResult.ExitCode -ne 0) {
                throw "Serial capture failed before HTTP identity verification."
            }
            Update-DeviceHttpScopes -SerialResults $serialResult.Results -Cycle $script:cycleCount -Targets $selected
            foreach ($result in $serialResult.Results) {
                if ($result.status -eq "success") {
                    Add-MonitorSample "$($result.port)/serial" $script:sessionTimer.Elapsed.TotalSeconds ([DateTime]::UtcNow.Ticks / 1e7)
                }
            }
            $failedCount = @($serialResult.Results | Where-Object { $_.status -in @("failed", "error") }).Count
            Write-Log "Cycle $($script:cycleCount) serial: $(@($serialResult.Results).Count) ports, failures=$failedCount"
          }
          if (-not $NoHttp) {
                $deviceRows = @()
                if ($device.HttpScope -in @("ap-not-routed", "unavailable")) {
                    $isAp = $device.HttpScope -eq "ap-not-routed"
                    $skipMessage = if ($device.HttpSkip) {
                        "HTTP check explicitly skipped for this port"
                    } elseif ($isAp) {
                        "AP fallback is not routed from monitor STA; HTTP check skipped"
                    } else {
                        "Device is not connected to STA; HTTP check skipped"
                    }
                    foreach ($check in $httpChecks) {
                        $deviceRows += [pscustomobject]@{
                            Timestamp = (Get-Date).ToUniversalTime().ToString("o"); Cycle = $script:cycleCount; Device = $device.Name; Port = $device.Port; Url = $device.Url + $check.Path; Check = $check.Name; Scope = $device.HttpScope; Status = -1; Success = $null; Skipped = $true; Degraded = $false; CurlExit = -1; FailureKind = "skipped"; ElapsedMs = $null; Message = $skipMessage
                            ConnectMs = $null; FirstByteMs = $null; BodyMs = $null; WireBodyBytes = $null
                            CurlElapsedMs = $null; HostDeadlineExceeded = $null; WaitFirstByteMs = $null; DeclaredBodyBytes = $null
                            Dram8Free = $null; Dram8Largest = $null; GuardLevel = $null; IdentityVerified = $null
                        }
                        if ($isAp) { $script:httpSkippedAp++ } else { $script:httpSkippedUnavailable++ }
                    }
                    $rows += $deviceRows
                    Update-DeviceHttpAvailability -Device $device -Rows $deviceRows -Cycle $script:cycleCount
                    continue
                }
                foreach ($check in $httpChecks) {
                    if ($PinIdentity) {
                        try { Assert-MonitorNeighborIdentity -Device $device }
                        catch {
                            Write-HttpRows -Rows ($rows + $deviceRows)
                            Write-Event @{ t = (Get-Date).ToUniversalTime().ToString("o"); type = "binding-failure"; cycle = $script:cycleCount; port = $device.Port; check = $check.Name }
                            throw
                        }
                    }
                    $deviceRows += Invoke-HttpProbe -Device $device -Check $check -Cycle $script:cycleCount
                    if (Test-HttpRowOperational -Row $deviceRows[-1]) {
                        Add-MonitorSample "$($device.Port)/$($check.Name)" $script:sessionTimer.Elapsed.TotalSeconds ([DateTime]::UtcNow.Ticks / 1e7)
                    }
                    if ($PinIdentity -and $check.Name -eq "api-status" -and !$deviceRows[-1].IdentityVerified) {
                        Write-HttpRows -Rows ($rows + $deviceRows)
                        throw "HTTP identity missing or changed on $($device.Port)."
                    }
                }
                $rows += $deviceRows
                Update-DeviceHttpAvailability -Device $device -Rows $deviceRows -Cycle $script:cycleCount
          }
        }
        Write-HttpRows -Rows $rows

        $httpCycleFailures = @($rows | Where-Object { -not $_.Skipped -and -not (Test-HttpRowOperational -Row $_) }).Count
        $httpCycleDegraded = @($rows | Where-Object { $_.Degraded }).Count
        $httpCycleSkippedAp = @($rows | Where-Object { $_.Scope -eq "ap-not-routed" }).Count
        Write-Log "Cycle $($script:cycleCount) web: checks=$($rows.Count), failures=$httpCycleFailures, controlled503=$httpCycleDegraded, curl18=$(@($rows | Where-Object CurlExit -eq 18).Count), curl28=$(@($rows | Where-Object CurlExit -eq 28).Count), skippedAp=$httpCycleSkippedAp"
        # Take a final sample after the requested interval. Sleeping to a
        # deadline or combining two sessions never completes the window.
        if ($script:cycleCount -eq 1 -and !($pinnedSerialOnly -and $DurationHours -ge 24)) {
            $script:sampleDeadline += $script:sessionTimer.Elapsed.TotalSeconds
        }
        Write-State -Status "running"

        $elapsed = $script:sessionTimer.Elapsed.TotalSeconds - $cycleStarted
        $sleepSeconds = [Math]::Max(1, [int]($IntervalSeconds - $elapsed))
        Update-ElapsedMonitorTime
        if ($script:durationComplete -and !$resumeRequested -and !($pinnedSerialOnly -and $DurationHours -ge 24) -and $cycleStarted -lt $script:sampleDeadline) {
            $script:durationComplete = $false
        }
        if (!$script:durationComplete -and ($MaxCycles -le 0 -or $script:cycleCount -lt $MaxCycles)) {
            Start-Sleep -Seconds $sleepSeconds
        }
    }
    $script:sessionTimer.Stop()
    $serialStats = @(Get-SerialCoverage)
    $script:windowClosed = $true
    $script:coverageComplete = Test-MonitorCoverage -SerialStats $serialStats
    Update-ElapsedMonitorTime
    $stackIssues = @($serialStats | Where-Object {
        $_.d6Below512Windows -or $_.d6BootMarkers -or $_.d6BadFrames -or $_.d6IncompleteGroups -or
        $_.d6Skips -or $_.d6GapsOver600s -or $_.d6GapsUnder300s -or $_.d6WallGapsOver600s -or
        $_.d6WallGapsUnder300s -or $_.serialOverflows -or $_.serialDecodeErrors -or
        $_.d6EventsOmitted -or $_.d6GateEventsOmitted -or $_.d6GateOutputFailures -or $_.d6GateFlagErrors
    }).Count
    $hasCoverageGaps = (-not $NoHttp -and ($script:httpSkippedAp -gt 0 -or $script:httpSkippedUnavailable -gt 0))
    $hasIssues = $script:httpFailures -gt 0 -or $script:httpDegraded -gt 0 -or
        $script:serialFailures -gt 0 -or $script:serialUnknown -gt 0 -or
        $script:serialCaptureFailures -gt 0 -or $script:serialMissingPorts -gt 0 -or
        $script:uptimeResets -gt 0 -or $hasCoverageGaps -or $stackIssues
    $script:completionStatus = if (-not $script:durationComplete -or $script:cycleCount -eq 0) {
        $script:monitorExitCode = 2
        "incomplete"
    } elseif ($hasIssues) {
        $script:monitorExitCode = 1
        "completed_with_issues"
    } else {
        $script:monitorExitCode = 0
        "completed"
    }
    Write-State -Status $script:completionStatus
    Write-Log "Long-term monitor $($script:completionStatus): cycles=$($script:cycleCount), httpFailures=$($script:httpFailures), curl18=$($script:httpCurl18), curl28=$($script:httpCurl28), http503=$($script:http503), httpSkippedAp=$($script:httpSkippedAp), httpSkippedUnavailable=$($script:httpSkippedUnavailable), serialFailures=$($script:serialFailures), serialUnknown=$($script:serialUnknown), serialCaptureFailures=$($script:serialCaptureFailures), serialMissingPorts=$($script:serialMissingPorts), uptimeResets=$($script:uptimeResets), events=$($script:events)"
}
catch {
    $script:sessionTimer.Stop()
    $script:windowClosed = $true
    $script:coverageComplete = $false
    Update-ElapsedMonitorTime
    $script:monitorExitCode = 1
    $script:completionStatus = "failed"
    Write-Event @{ t = (Get-Date).ToUniversalTime().ToString("o"); type = "monitor-error"; cycle = $script:cycleCount; message = $_.Exception.Message }
    Write-State -Status $script:completionStatus
    Write-Log "Long-term monitor failed: $($_.Exception.Message)"
    throw
}
finally {
    Update-ElapsedMonitorTime
    $httpByDevice = @(Get-HttpDeviceSummaries)
    $summary = [ordered]@{
        stateVersion = 2
        acceptanceMode = $acceptanceMode
        readOnly = $true
        status = $script:completionStatus
        runId = $runId
        startedAt = $script:startedAt.ToUniversalTime().ToString("o")
        finishedAt = (Get-Date).ToUniversalTime().ToString("o")
        durationHoursRequested = $DurationHours
        durationHoursActive = $script:elapsedMonitorSeconds / 3600
        durationHoursActual = $script:elapsedMonitorSeconds / 3600
        sampleSpans = @($script:sampleSpans.Values)
        coverageComplete = $script:coverageComplete
        formalAcceptance = $false
        durationHoursWallClock = ((Get-Date) - $script:startedAt).TotalHours
        durationComplete = $script:durationComplete
        resumeCount = $script:resumeCount
        intervalSeconds = $IntervalSeconds
        monitorOptions = [ordered]@{
            intervalSeconds = $IntervalSeconds; httpTimeoutSec = $HttpTimeoutSec; serialSeconds = $SerialSeconds
            noMqtt = [bool]$NoMqtt; pinIdentity = [bool]$PinIdentity; fixedFleet = [bool]$FleetFile
            noHttp = [bool]$NoHttp; noSerial = [bool]$NoSerial; skipHttpPorts = @($SkipHttpPorts)
        }
        cycles = $script:cycleCount
        httpTotal = $script:httpTotal
        httpFailures = $script:httpFailures
        controlled503 = $script:httpDegraded
        httpSkippedAp = $script:httpSkippedAp
        httpSkippedUnavailable = $script:httpSkippedUnavailable
        curl18 = $script:httpCurl18
        curl28 = $script:httpCurl28
        http503 = $script:http503
        serialTotal = $script:serialTotal
        serialFailures = $script:serialFailures
        serialUnknown = $script:serialUnknown
        serialCaptureFailures = $script:serialCaptureFailures
        serialMissingPorts = $script:serialMissingPorts
        uptimeResets = $script:uptimeResets
        events = $script:events
        exitCode = $script:monitorExitCode
        httpByDevice = $httpByDevice
        serialByDevice = @(Get-SerialCoverage)
        devices = @($devices | ForEach-Object { [ordered]@{ name = $_.Name; port = $_.Port; url = $_.Url; scope = $_.HttpScope } })
        files = [ordered]@{ http = $httpPath; serial = $serialPath; events = $eventsPath; state = $statePath }
    }
    $summary | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $summaryPath -Encoding UTF8
}

if ($script:monitorExitCode -ne 0) { exit $script:monitorExitCode }
