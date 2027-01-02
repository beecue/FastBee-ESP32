# FastBee-ESP32: Build All Artifacts Script
# ==========================================
# Unified Architecture v2.0 - Single Firmware Variant
#
# BUILD MATRIX (One firmware architecture across hardware targets):
#   • esp32-F4R0       → ESP32 Classic, 4MB Flash, no PSRAM
#   • esp32-F8R0       → ESP32 Classic, 8MB Flash, no PSRAM
#   • esp32-F8R8       → ESP32 Classic/WROVER, 8MB Flash + 8MB PSRAM
#   • esp32c3-F4R0     → ESP32-C3, 4MB Flash, no PSRAM
#   • esp32c6-F4R0     → ESP32-C6, 4MB Flash, no PSRAM
#   • esp32c6-F8R0     → ESP32-C6, 8MB Flash, no PSRAM
#   • esp32s3-F8R0     → ESP32-S3, 8MB Flash, no PSRAM
#   • esp32s3-F8R8     → ESP32-S3, 8MB Flash + 8MB PSRAM
#   • esp32s3-F16R0    → ESP32-S3, 16MB Flash, no PSRAM
#   • esp32s3-F16R8    → ESP32-S3, 16MB Flash + 8MB PSRAM
#
# Generic releases require the recommended compile-time capabilities.
# Runtime feature selection and budget checks remain independent.
#
# USAGE:
#   powershell scripts\build-all-artifacts.ps1                    # Build all 10 variants
#   powershell scripts\build-all-artifacts.ps1 -Env s3,F4R0       # Build specific env(s)
#   powershell scripts\build-all-artifacts.ps1 -SyncFimDocs       # Build, then sync merged images
#                                                                 # to the FastBee-doc fim directory
#                                                                 # for the online flasher page
#
# OUTPUT:
#   dist\firmware\all-latest\manifest.json
#   dist\firmware\all-latest\fastbee-{chip}-{config}.bin
#
# ARTIFACT NAMING SCHEME:
#   fastbee-esp32-F4R0.bin
#   fastbee-esp32c3-F4R0.bin
#   fastbee-esp32c6-F4R0.bin
#   fastbee-esp32-F8R0.bin
#   fastbee-esp32-F8R8.bin
#   fastbee-esp32c6-F8R0.bin
#   fastbee-esp32s3-F8R0.bin
#   fastbee-esp32s3-F8R8.bin
#   fastbee-esp32s3-F16R0.bin
#   fastbee-esp32s3-F16R8.bin
#

[CmdletBinding()]
param(
    [string[]]$Environments = @(
        "esp32-F4R0",
        "esp32-F8R0",
        "esp32-F8R8",
        "esp32c3-F4R0",
        "esp32c6-F4R0",
        "esp32c6-F8R0",
        "esp32s3-F8R0",
        "esp32s3-F8R8",
        "esp32s3-F16R0",
        "esp32s3-F16R8"
    ),
    [string]$OutputDir = "dist\firmware\all-latest",
    [switch]$SkipBuild,
    [switch]$CleanOutput,
    [switch]$SyncFimDocs,
    [ValidateSet("idf", "pio")]
    [string]$Framework = "idf"
)

$ErrorActionPreference = "Stop"

# All supported targets use the same unified runtime/web profile. Keep this
# explicit so manifest commands do not depend on an undefined shell variable.
$Profile = "unified"

function ConvertTo-Hashtable {
    param([Parameter(Mandatory = $true, ValueFromPipeline = $true)][object]$InputObject)

    if ($null -eq $InputObject) { return $null }

    if ($InputObject -is [System.Collections.IDictionary]) {
        $table = @{}
        foreach ($key in $InputObject.Keys) {
            $table[$key] = ConvertTo-Hashtable $InputObject[$key]
        }
        return $table
    }

    if ($InputObject -is [System.Collections.IEnumerable] -and
        $InputObject -isnot [string]) {
        return @($InputObject | ForEach-Object { ConvertTo-Hashtable $_ })
    }

    if ($InputObject -is [pscustomobject]) {
        $table = @{}
        foreach ($property in $InputObject.PSObject.Properties) {
            $table[$property.Name] = ConvertTo-Hashtable $property.Value
        }
        return $table
    }

    return $InputObject
}

$ProjectDir = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot ".."))
. (Join-Path $PSScriptRoot "firmware-build-lock.ps1")

# The repository lock serializes this workspace. Other compiler and serial
# processes can belong to independent workspaces and must remain untouched.
# Release naming: fastbee-{chip}-F{flash}R{psram}.bin
# Examples: fastbee-esp32-F4R0.bin, fastbee-esp32s3-F16R8.bin
$OutputNameByEnv = @{
    "esp32-F4R0"     = "fastbee-esp32-F4R0.bin"
    "esp32-F8R0"     = "fastbee-esp32-F8R0.bin"
    "esp32-F8R8"     = "fastbee-esp32-F8R8.bin"
    "esp32c3-F4R0"   = "fastbee-esp32c3-F4R0.bin"
    "esp32c6-F4R0"   = "fastbee-esp32c6-F4R0.bin"
    "esp32c6-F8R0"   = "fastbee-esp32c6-F8R0.bin"
    "esp32s3-F8R0"   = "fastbee-esp32s3-F8R0.bin"
    "esp32s3-F8R8"   = "fastbee-esp32s3-F8R8.bin"
    "esp32s3-F16R0"  = "fastbee-esp32s3-F16R0.bin"
    "esp32s3-F16R8"  = "fastbee-esp32s3-F16R8.bin"
}
$HardwareByEnv = @{
    "esp32-F4R0"     = "ESP32 4MB Flash"
    "esp32-F8R0"     = "ESP32 8MB Flash"
    "esp32-F8R8"     = "ESP32 8MB Flash + 8MB PSRAM"
    "esp32c3-F4R0"   = "ESP32-C3 4MB Flash"
    "esp32c6-F4R0"   = "ESP32-C6 4MB Flash"
    "esp32c6-F8R0"   = "ESP32-C6 8MB Flash"
    "esp32s3-F8R0"   = "ESP32-S3 8MB Flash"
    "esp32s3-F8R8"   = "ESP32-S3 8MB Flash + 8MB PSRAM"
    "esp32s3-F16R0"  = "ESP32-S3 16MB Flash"
    "esp32s3-F16R8"  = "ESP32-S3 16MB Flash + 8MB PSRAM"
}
# 只收集完整固件文件(包含 bootloader + partitions + firmware + filesystem)
$FilesToCollect = @(
    "factory-with-fs.bin"
)
$RequiredFiles = @(
    "factory-with-fs.bin"
)

function Resolve-ProjectPath {
    param([string]$Path)

    if ([System.IO.Path]::IsPathRooted($Path)) {
        $FullPath = [System.IO.Path]::GetFullPath($Path)
    }
    else {
        $FullPath = [System.IO.Path]::GetFullPath((Join-Path $ProjectDir $Path))
    }

    $DistRoot = [System.IO.Path]::GetFullPath((Join-Path $ProjectDir "dist"))
    $DistRootWithSlash = $DistRoot.TrimEnd("\", "/") + [System.IO.Path]::DirectorySeparatorChar
    if (($FullPath -eq $DistRoot) -or (-not $FullPath.StartsWith($DistRootWithSlash, [System.StringComparison]::OrdinalIgnoreCase))) {
        throw "Output path must be a subdirectory under dist: $FullPath"
    }
    return $FullPath
}

function Get-ProjectRelativePath {
    param([string]$Path)

    $FullPath = [System.IO.Path]::GetFullPath($Path)
    $ProjectRoot = [System.IO.Path]::GetFullPath($ProjectDir).TrimEnd("\", "/") + [System.IO.Path]::DirectorySeparatorChar
    if ($FullPath.StartsWith($ProjectRoot, [System.StringComparison]::OrdinalIgnoreCase)) {
        return $FullPath.Substring($ProjectRoot.Length).Replace("\", "/")
    }
    return $FullPath.Replace("\", "/")
}

function Invoke-Pio {
    param([string[]]$Arguments)

    Write-Host ""
    Write-Host "pio $($Arguments -join ' ')" -ForegroundColor Cyan
    & pio @Arguments
    if ($LASTEXITCODE -ne 0) {
        throw "PlatformIO command failed: pio $($Arguments -join ' ')"
    }
}

function Test-BuildCacheIntegrity {
    param([string]$BuildEnv)

    $buildDir = Join-Path $ProjectDir ".pio\build\$BuildEnv"
    if (-not (Test-Path -LiteralPath $buildDir -PathType Container)) { return }

    $libFile = Join-Path $buildDir "libFrameworkArduino.a"
    $hasArchive = Test-Path -LiteralPath $libFile -PathType Leaf
    $hasObjects = @(
        Get-ChildItem -LiteralPath $buildDir -Filter "*.o" -Recurse -ErrorAction SilentlyContinue
    ).Count -gt 0

    if ($hasObjects -and -not $hasArchive) {
        Write-Host "[Integrity] Build cache corrupted for $BuildEnv (archive missing). Cleaning..." -ForegroundColor Yellow
        & pio run -e $BuildEnv -t clean 2>$null | Out-Null
        return
    }

    $bootloader = Join-Path $buildDir "bootloader.bin"
    if (Test-Path -LiteralPath $bootloader -PathType Leaf) {
        try {
            $handle = [System.IO.File]::Open($bootloader, 'Open', 'ReadWrite', 'None')
            $handle.Close()
        }
        catch {
            Write-Host "[Integrity] bootloader.bin locked for $BuildEnv. Cleaning..." -ForegroundColor Yellow
            & pio run -e $BuildEnv -t clean 2>$null | Out-Null
        }
    }
}

function Invoke-PioWithRetry {
    param([string[]]$Arguments)

    Write-Host ""
    Write-Host "pio $($Arguments -join ' ')" -ForegroundColor Cyan
    & pio @Arguments
    if ($LASTEXITCODE -eq 0) { return }

    # 构建失败 → 清理缓存后重试一次
    Write-Host ""
    Write-Host "[Retry] Build failed, cleaning cache and rebuilding..." -ForegroundColor Yellow
    $envArg = $null
    for ($i = 0; $i -lt $Arguments.Count; $i++) {
        if ($Arguments[$i] -eq '-e' -and ($i + 1) -lt $Arguments.Count) {
            $envArg = $Arguments[$i + 1]
            break
        }
    }
    if ($envArg) {
        & pio run -e $envArg -t clean 2>$null | Out-Null
    }

    Write-Host ""
    Write-Host "[Retry] pio $($Arguments -join ' ')" -ForegroundColor Cyan
    & pio @Arguments
    if ($LASTEXITCODE -ne 0) {
        throw "Build failed after retry: pio $($Arguments -join ' ')"
    }
    Write-Host "[Retry] Build succeeded after clean rebuild." -ForegroundColor Green
}

function Get-GitCommitSha {
    try {
        $sha = (& git rev-parse --short=12 HEAD 2>$null) -as [string]
        return $sha.Trim()
    }
    catch {
        return ""
    }
}

function Get-FileSha256 {
    param([string]$Path)

    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
        return ""
    }
    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}

function Get-EnvironmentMetadata {
    param([string]$Environment)

    $match = [regex]::Match($Environment, '^(esp32|esp32c3|esp32c6|esp32s3)-F(4|8|16)R(0|8)$')
    if (-not $match.Success) {
        throw "Unsupported release environment metadata: $Environment"
    }
    $flashMB = [int]$match.Groups[2].Value
    $psramMB = [int]$match.Groups[3].Value
    return [ordered]@{
        chip = $match.Groups[1].Value
        flashMB = $flashMB
        psramMB = $psramMB
        partition = "partitions/$($flashMB)MB.csv"
        otaCapable = $flashMB -ge 8
        otaSlots = if ($flashMB -ge 8) { 2 } else { 1 }
        signature = [ordered]@{
            signed = $false
            algorithm = "none"
            reason = "Secure Boot signing key is not configured for this open build"
        }
    }
}

function Copy-Artifact {
    param(
        [string]$SourceDir,
        [string]$SourceName,
        [string]$DestDir,
        [string]$DestName
    )

    if ([string]::IsNullOrWhiteSpace($DestName)) {
        throw "Destination artifact name is empty for $SourceName"
    }

    $SourcePath = Join-Path $SourceDir $SourceName
    if (-not (Test-Path -LiteralPath $SourcePath -PathType Leaf)) {
        return $null
    }

    $DestPath = Join-Path $DestDir $DestName
    Copy-Item -LiteralPath $SourcePath -Destination $DestPath -Force
    return $DestName
}

function Invoke-WebArchiveVerifier {
    param(
        [string]$Environment,
        [string]$WebDirectory
    )

    $Verifier = Join-Path $ProjectDir "scripts\verify-web-release-assets.js"
    $Json = & node $Verifier "--env=$Environment" "--www-dir=$WebDirectory"
    if ($LASTEXITCODE -ne 0) {
        throw "Target Web archive verification failed for $Environment"
    }
    return ($Json | ConvertFrom-Json)
}

function Assert-PioArtifacts {
    param([string]$Environment)
    if (-not $OutputNameByEnv.ContainsKey($Environment)) { throw "Unsupported PIO environment: $Environment" }
    & node (Join-Path $PSScriptRoot "test-build-artifacts.js") "--env=$Environment" "--current-build" "--framework=pio"
    if ($LASTEXITCODE -ne 0) { throw "PIO artifact verification failed for $Environment" }
}

function Copy-WebArtifactDirectory {
    param(
        [string]$SourceDirectory,
        [string]$DestinationDirectory
    )

    $DestinationParent = Split-Path -Parent $DestinationDirectory
    New-Item -ItemType Directory -Path $DestinationParent -Force | Out-Null
    if (Test-Path -LiteralPath $DestinationDirectory) {
        Remove-Item -LiteralPath $DestinationDirectory -Recurse -Force
    }
    Copy-Item -LiteralPath $SourceDirectory -Destination $DestinationDirectory -Recurse
}

function Clear-OutputDirectory {
    param([string]$Path)

    if (-not (Test-Path -LiteralPath $Path -PathType Container)) {
        return
    }

    Get-ChildItem -LiteralPath $Path -Force -Recurse | ForEach-Object {
        try {
            $_.Attributes = [System.IO.FileAttributes]::Normal
        }
        catch {
            Write-Warning "Unable to reset attributes: $($_.FullName)"
        }
    }
    Get-ChildItem -LiteralPath $Path -Force | ForEach-Object {
        $ItemPath = $_.FullName
        try {
            Remove-Item -LiteralPath $ItemPath -Recurse -Force -ErrorAction Stop
        }
        catch {
            Write-Warning "Unable to remove old artifact, will overwrite if possible: $ItemPath"
        }
    }
}

$firmwareLock = Enter-FastBeeFirmwareBuildLock `
    -ProjectRoot $ProjectDir `
    -Label "build-all-artifacts"
$buildBlocked = $false
try {

$OutputPath = Resolve-ProjectPath $OutputDir
Set-Location $ProjectDir

if (Select-String -LiteralPath "platformio.ini" -Pattern '^\s*-DFASTBEE_CUSTOM_FEATURES=1(?:\s|$)' -Quiet) {
    throw "Custom feature selection is active. Reset it and rebuild before archiving a release."
}
if (Test-Path -LiteralPath $OutputPath -PathType Leaf) {
    throw "Output path points to a file, not a directory: $OutputPath"
}
# Reject stale IDF exports and incomplete PIO builds before touching a previous archive.
if ($Framework -eq "pio" -and $SkipBuild) {
    foreach ($EnvName in $Environments) {
        Assert-PioArtifacts -Environment $EnvName
        $prior = Get-Content -LiteralPath "dist/firmware/$EnvName/manifest.json" -Raw | ConvertFrom-Json
        if ($prior.PSObject.Properties['customFeatures']) {
            throw "Rebuild $EnvName with the recommended features before archiving."
        }
    }
}
if ((Test-Path -LiteralPath $OutputPath) -and $CleanOutput) {
    Clear-OutputDirectory $OutputPath
}
New-Item -ItemType Directory -Path $OutputPath -Force | Out-Null

$ReleaseManifest = [ordered]@{
    framework = $Framework.ToLowerInvariant()
    generatedAt = [System.DateTime]::UtcNow.ToString("o")
    gitSha = Get-GitCommitSha
    outputDir = Get-ProjectRelativePath $OutputPath
    environments = @()
}

foreach ($EnvName in $Environments) {
    # 所有硬件目标使用统一固件架构。
    $ReleaseName = [string]$OutputNameByEnv[$EnvName]
    if ([string]::IsNullOrWhiteSpace($ReleaseName)) {
        throw "Missing release file name mapping for $EnvName"
    }

    Write-Host ""
    Write-Host "=== FastBee $EnvName ===" -ForegroundColor Green
    $Metadata = Get-EnvironmentMetadata -Environment $EnvName

    if ($Framework -eq "idf") {
        $IdfArgs = @("scripts/run-firmware-tests.js", "--framework=idf", $EnvName)
        if ($SkipBuild) { $IdfArgs += "--archive-only" }
        & node @IdfArgs
        if ($LASTEXITCODE -ne 0) { throw "IDF archive failed for $EnvName" }
    } elseif (-not $SkipBuild) {
        Test-BuildCacheIntegrity -BuildEnv $EnvName
        Invoke-PioWithRetry -Arguments @("run", "-e", $EnvName)
        Invoke-PioWithRetry -Arguments @("run", "-e", $EnvName, "--target", "buildfs")
        Assert-PioArtifacts -Environment $EnvName
    }

    $EnvDist = Join-Path $ProjectDir "dist\firmware\$EnvName"
    if (-not (Test-Path -LiteralPath $EnvDist -PathType Container)) {
        throw "Missing artifact directory: $EnvDist"
    }
    $EnvWebDir = Join-Path $EnvDist "www"
    $Built = Get-Content -LiteralPath (Join-Path $EnvDist "manifest.json") -Raw | ConvertFrom-Json
    if ($Built.PSObject.Properties['customFeatures'] -or $Built.PSObject.Properties['boardProfile'] -or
        ($Built.PSObject.Properties['imageId'] -and $Built.imageId -cne $EnvName) -or
        ($Built.PSObject.Properties['releaseApproved'] -and $Built.releaseApproved -ne $true)) {
        throw "Restricted or custom image cannot be archived as a generic release: $EnvName"
    }
    if ($Built.environment -ne $EnvName -or
        ($Framework -eq "idf" -and $Built.framework -ne "idf") -or
        ($Framework -eq "pio" -and $Built.framework -and $Built.framework -ne "pio")) {
        throw "Framework or target mismatch for $EnvName"
    }
    $SourceWebValidation = Invoke-WebArchiveVerifier -Environment $EnvName -WebDirectory $EnvWebDir
    $ReleaseWebDir = Join-Path (Join-Path $OutputPath $EnvName) "www"
    Copy-WebArtifactDirectory -SourceDirectory $EnvWebDir -DestinationDirectory $ReleaseWebDir
    $ReleaseWebValidation = Invoke-WebArchiveVerifier -Environment $EnvName -WebDirectory $ReleaseWebDir
    if ($SourceWebValidation.treeSha256 -ne $ReleaseWebValidation.treeSha256) {
        throw "Archived Web tree differs from the buildfs source for $EnvName"
    }

    $DeployCommand = "powershell -ExecutionPolicy Bypass -File scripts\deploy.ps1 -Env $EnvName -Framework $Framework -Port COMx"
    if ($Framework -eq "idf") { $DeployCommand += ' -UseExistingBuild' }
    $DeployCommand += ' -FieldBackup "<same-device-backup.bin>" -ExpectedBackupSha256 "<backup-sha256>" -ExpectedMacSha256 "<mac-sha256>" -ExpectedPsramMiB <measured-psram-mib>'

    $Entry = [ordered]@{
        environment = $EnvName
        framework = $Framework.ToLowerInvariant()
        filesystemProfile = $Profile
        hardware = $HardwareByEnv[$EnvName]
        chip = $Metadata.chip
        flashMB = $Metadata.flashMB
        psramMB = $Metadata.psramMB
        partition = $Metadata.partition
        otaCapable = $Metadata.otaCapable
        otaSlots = $Metadata.otaSlots
        signature = $Metadata.signature
        releaseFile = $ReleaseName
        deployCommand = $DeployCommand
        sourceDir = Get-ProjectRelativePath $EnvDist
        webAssets = [ordered]@{
            directory = Get-ProjectRelativePath $ReleaseWebDir
            fileCount = $ReleaseWebValidation.fileCount
            treeSha256 = $ReleaseWebValidation.treeSha256
            requestGovernor = $ReleaseWebValidation.requestGovernor
        }
        smokeTest = [ordered]@{
            required = $true
            command = "powershell -ExecutionPolicy Bypass -File scripts\smoke-test-device.ps1 -BaseUrl http://<device-ip> -Profile $Profile"
            status = "not-run"
        }
        files = [ordered]@{}
        sizes = [ordered]@{}
        sha256 = [ordered]@{}
    }

    if ($EnvName -in @('esp32s3-F8R8', 'esp32s3-F16R8')) {
        $bus = if ($EnvName -eq 'esp32s3-F8R8') { 'qspi' } else { 'opi' }
        if ($Built.psramBus -cne $bus) { throw "Missing or incompatible PSRAM bus for $EnvName" }
        $Entry.psramBus = $bus
    }
    if ($Framework -eq "idf") {
        $Entry.source = $Built.source
        $Entry.build = $Built.build
        if ($ReleaseManifest.environments.Count -and $ReleaseManifest.environments[0].source -ne $Built.source) {
            throw "IDF inputs changed during archive for $EnvName"
        }
    }
    foreach ($SourceName in $FilesToCollect) {
        $DestName = $ReleaseName
        $CopiedName = Copy-Artifact -SourceDir $EnvDist -SourceName $SourceName -DestDir $OutputPath -DestName $DestName
        if ($CopiedName) {
            $CopiedPath = Join-Path $OutputPath $CopiedName
            $Entry.files[$SourceName] = $CopiedName
            $Entry.sizes[$CopiedName] = (Get-Item -LiteralPath $CopiedPath).Length
            $Entry.sha256[$CopiedName] = Get-FileSha256 -Path $CopiedPath
        }
    }

    $MissingFiles = @()
    foreach ($RequiredFile in $RequiredFiles) {
        if (-not $Entry.files.Contains($RequiredFile)) {
            $MissingFiles += $RequiredFile
        }
    }
    if ($MissingFiles.Count -gt 0) {
        throw "Missing required artifacts for ${EnvName}: $($MissingFiles -join ', ')"
    }

    $ReleaseManifest.environments += $Entry
}

$ManifestPath = Join-Path $OutputPath "manifest.json"
$ManifestJson = $ReleaseManifest | ConvertTo-Json -Depth 8
$Utf8NoBom = New-Object System.Text.UTF8Encoding($false)
[System.IO.File]::WriteAllText($ManifestPath, $ManifestJson, $Utf8NoBom)

# ─── WP-71: 构建体积 delta 摘要和红线门禁 ──────────────────────────────
$ReportPath = Join-Path $ProjectDir "artifacts\build-size-report.json"
$BaselinePath = Join-Path $ProjectDir "scripts\.pio\build-baseline.json"
if ($Framework -eq "idf") {
    $BaselinePath = Join-Path $ProjectDir "scripts\.pio\build-baseline-idf.json"
}
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $ReportPath) | Out-Null

function Get-FirmwareSizeInfo {
    param([string]$Environment)

    # Both validators compare the archived app with the selected build. A
    # default PIO cache may be stale when PLATFORMIO_BUILD_DIR is set.
    $App = Join-Path $ProjectDir "dist\firmware\$Environment\firmware.bin"
    return [pscustomobject]@{
        size = [int64](Get-Item -LiteralPath $App).Length
        path = Get-ProjectRelativePath $App
    }
}

$currentSizes = @{}
foreach ($env in $Environments) {
    $sizeInfo = Get-FirmwareSizeInfo $env
    $size = $sizeInfo.size
    $currentSizes[$env] = @{
        firmwareBin = $size
        firmwarePath = $sizeInfo.path
        # Compare the application image only. factory-with-fs.bin is a padded
        # full-flash image and must not be added to the application size.
        total = $size
    }
}

# 读取基线对比
$baseline = @{}
if (Test-Path $BaselinePath) {
    $baseline = Get-Content $BaselinePath -Raw | ConvertFrom-Json | ConvertTo-Hashtable
}

$deltaReport = [ordered]@{
    timestamp = Get-Date -Format "yyyy-MM-ddTHH:mm:ssZ"
    platformioIniHash = if (Test-Path "platformio.ini") { 
        (Get-FileHash "platformio.ini" -Algorithm SHA256).Hash 
    } else { "unknown" }
}

$totalDeltaBytes = [int64]0
$thresholdFlashKB = 2048  # KiB
$thresholdWarningKB = 512 # KiB
$appCapacityByFlashMB = @{
    4 = 0x340000  # partitions/4MB.csv app0 (3.25MB; single app)
    8 = 0x3A0000  # partitions/8MB.csv app0/app1
    16 = 0x700000 # partitions/16MB.csv app0/app1
}
$capacityWarningPercent = 90
$capacityBlockPercent = 98

function Get-FlashSizeMBFromEnvironment {
    param([string]$Environment)
    $match = [regex]::Match($Environment, '-F(4|8|16)R(?:0|4|8)$')
    if ($match.Success) { return [int]$match.Groups[1].Value }
    return 0
}

foreach ($env in $currentSizes.Keys) {
    $flashMB = Get-FlashSizeMBFromEnvironment $env
    $appCapacity = $appCapacityByFlashMB[$flashMB]
    $usagePercent = if ($appCapacity) {
        [math]::Round(($currentSizes[$env].total / $appCapacity) * 100, 2)
    } else { 0 }
    $capacityGate = "pass"
    if ($usagePercent -ge $capacityBlockPercent) {
        $capacityGate = "block"
    } elseif ($usagePercent -ge $capacityWarningPercent) {
        $capacityGate = "warn"
    }

    $baselineEntry = $baseline[$env]
    $baselineTotal = if ($baselineEntry) { [int64]$baselineEntry.total } else { 0 }
    if (-not $baselineEntry -or $baselineTotal -le 0) {
        $deltaReport[$env] = @{
            status = "baseline-reset"
            flashKB = [math]::Round($currentSizes[$env].total / 1024, 2)
            deltaKB = "N/A (baseline missing)"
            gate = $capacityGate
            artifact = $currentSizes[$env].firmwarePath
            appCapacityKB = [math]::Round($appCapacity / 1024, 2)
            usagePercent = $usagePercent
            capacityGate = $capacityGate
        }
    } else {
        $prev = $baselineTotal
        $curr = $currentSizes[$env].total
        $delta = $curr - $prev
        $deltaKB = [math]::Round($delta / 1024, 2)
        $totalDeltaBytes += $delta
        
        $gate = "pass"
        if ($delta -gt ($thresholdFlashKB * 1024)) {
            $gate = "block"
        } elseif ($delta -gt ($thresholdWarningKB * 1024)) {
            $gate = "warn"
        }
        
        $deltaReport[$env] = @{
            status = "updated"
            flashKB = [math]::Round($curr / 1024, 2)
            prevKB = [math]::Round($prev / 1024, 2)
            deltaKB = $deltaKB
            gate = if ($capacityGate -eq "block" -or $gate -eq "block") { "block" } elseif ($capacityGate -eq "warn" -or $gate -eq "warn") { "warn" } else { "pass" }
            artifact = $currentSizes[$env].firmwarePath
            appCapacityKB = [math]::Round($appCapacity / 1024, 2)
            usagePercent = $usagePercent
            capacityGate = $capacityGate
            explanation = $null  # 超过 500B 需要人工补充解释字段
        }
    }
}

# Apply both per-image and aggregate limits before rounding for display.
$deltaReport.totalDeltaAcrossAllEnvsKB = [math]::Round($totalDeltaBytes / 1024, 2)
$hasBlock = @($currentSizes.Keys | Where-Object { $deltaReport[$_].gate -eq 'block' }).Count -gt 0
$hasWarning = @($currentSizes.Keys | Where-Object { $deltaReport[$_].gate -eq 'warn' }).Count -gt 0
$deltaReport.gateSummary = if ($hasBlock -or $totalDeltaBytes -gt ($thresholdFlashKB * 1024)) {
    "BLOCKED"
} elseif ($hasWarning -or $totalDeltaBytes -gt ($thresholdWarningKB * 1024)) {
    "WARNING"
} else {
    "PASSED"
}

# 保存报告
$Utf8NoBom = New-Object System.Text.UTF8Encoding($false)
[System.IO.File]::WriteAllText($ReportPath, ($deltaReport | ConvertTo-Json -Depth 5), $Utf8NoBom)

# Keep the last accepted baseline intact on failure and retain untested environments.
if ($deltaReport.gateSummary -ne "BLOCKED") {
    foreach ($env in $currentSizes.Keys) {
        $baseline[$env] = @{
            total = $currentSizes[$env].total
            firmwareBin = $currentSizes[$env].firmwareBin
            firmwarePath = $currentSizes[$env].firmwarePath
            recordedAt = Get-Date -Format "yyyy-MM-ddTHH:mm:ssZ"
        }
    }
    if (-not (Test-Path (Split-Path $BaselinePath -Parent))) {
        New-Item -ItemType Directory -Force -Path (Split-Path $BaselinePath -Parent) | Out-Null
    }
    [System.IO.File]::WriteAllText($BaselinePath, ($baseline | ConvertTo-Json -Depth 3), $Utf8NoBom)
}

if ($deltaReport.gateSummary -eq "BLOCKED") {
    Write-Host "[WP-71 GATE] BUILD BLOCKED: size delta or app partition capacity threshold exceeded!" -ForegroundColor Red
    Write-Host "Details: $ReportPath" -ForegroundColor Red
    $buildBlocked = $true
} elseif ($deltaReport.gateSummary -eq "WARNING") {
    Write-Host "[WP-71 GATE] WARNING: size delta or app partition usage requires review!" -ForegroundColor Yellow
    Write-Host "Details: $ReportPath" -ForegroundColor Yellow
} else {
    Write-Host "[WP-71] Build size delta within limits: $($deltaReport.totalDeltaAcrossAllEnvsKB) KB" -ForegroundColor Green
    Write-Host "Report saved to: $ReportPath" -ForegroundColor Gray
}
# ────────────────────────────────────────────────────────────────────────────
}
finally {
    Exit-FastBeeFirmwareBuildLock -Handle $firmwareLock
}

if ($buildBlocked) { exit 1 }

if ($SyncFimDocs) {
    Write-Host ""
    Write-Host "[FIM sync] Publishing merged images to FastBee-doc online-flasher directory..." -ForegroundColor Cyan
    & node (Join-Path $ProjectDir "scripts\sync-fim-to-docs.js") "--source=$(Get-ProjectRelativePath $OutputPath)"
    if ($LASTEXITCODE -ne 0) {
        throw "FIM sync to FastBee-doc failed (exit $LASTEXITCODE)"
    }
}

Write-Host ""
Write-Host "All artifacts are ready:" -ForegroundColor Green
Write-Host $OutputPath
exit 0
