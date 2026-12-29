# FastBee 统一测试矩阵入口。
# 默认使用 ESP-IDF 构建并校验同源 PIO 对照。-Framework pio 可显式回退。
# -SkipFs 只适用于 PIO 回退入口。
# 日常抽测容量两端。-AllEnvironments 或 artifacts 默认覆盖发布矩阵，显式 -Environments 优先。
[CmdletBinding()]
param(
    [ValidateSet("doctor", "static", "native", "build", "artifacts", "device-smoke", "device-soak", "browser-quick", "browser", "all")]
    [string[]]$Checks = @("static", "native", "build"),

    [string[]]$Environments = @("esp32-F4R0", "esp32s3-F16R8"),

    [string]$BaseUrl = "",
    [string]$Port = "",

    [ValidateSet("unified")]
    [string]$DeviceProfile = "unified",

    [string]$Username = "admin",
    [string]$Password = "admin123",
    [int]$TimeoutSec = 15,
    [int]$RetryCount = 2,
    [int]$DelayMs = 500,
    [int]$SoakRounds = 10,
    [ValidateSet("disabled", "release")]
    [string]$StabilityPreset = "disabled",
    [double]$MaxFailureRatePercent = 0,
    [int]$MaxP95LatencyMs = 0,
    [int]$MaxConsecutiveFailures = 0,
    [double]$MaxEndpointFailureRatePercent = 0,
    [int]$MaxUptimeResetCount = -1,
    [int]$MinHeapFreeBytes = 0,
    [int]$MinHeapMaxAllocBytes = 0,
    [int]$MaxHeapFreeDropBytes = 0,
    [int]$MaxHeapMaxAllocDropBytes = 0,
    [int]$MinPsramFreeBytes = 0,
    [int]$MaxPsramFreeDropBytes = 0,
    [string]$ReportDir = ".pio\test-results",
    [switch]$RequireNetworkConnected,
    [switch]$RequireMqttConnected,
    [switch]$CleanArtifacts,
    [switch]$SkipBuildForArtifacts,
    [switch]$SkipFs,
    [string]$DeviceSerial = "",
    [switch]$BrowserHeaded,
    [switch]$ContinueOnError,
    [ValidateSet("idf", "pio")]
    [string]$Framework = "idf",
    [switch]$AllEnvironments
)

$ErrorActionPreference = "Stop"

# 平台检测：$IsWindows 在 PowerShell 7+ 内置，Windows PowerShell 5.1 中不存在（默认 true）
$IsWin = if (Test-Path Variable:IsWindows) { $IsWindows } else { $true }
$psExe = if ($IsWin) { "powershell" } else { "pwsh" }

$ProjectDir = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot ".."))
$script:RootBoundParameters = @{} + $PSBoundParameters
Set-Location $ProjectDir
. (Join-Path $PSScriptRoot "firmware-build-lock.ps1")
. (Join-Path $PSScriptRoot "lib\pio-runner.ps1")

# 非 Windows 平台规范化路径分隔符
if (-not $IsWin) {
    $ReportDir = $ReportDir -replace '\\', '/'
}

if ($Checks -contains "all") {
    $Checks = @("doctor", "static", "native", "build", "artifacts", "device-smoke", "device-soak", "browser-quick")
}
if ($SkipFs -and $Framework -ne "pio") { throw "-SkipFs requires -Framework pio" }

[string[]]$ReleaseEnvironments = @(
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
)
if ($script:RootBoundParameters.ContainsKey("Environments")) {
    # powershell -File 会把逗号分隔的环境列表作为一个字符串传入。
    $Environments = @($Environments -split "," | Select-Object -Unique)
} elseif ($AllEnvironments -or $Checks -contains "artifacts") {
    $Environments = $ReleaseEnvironments
}
if (!$Environments) { throw "Missing firmware environment" }
foreach ($envName in $Environments) {
    # 旧专版名和待验目标不可折叠为同容量的通用构建。
    if ($envName -cnotin $ReleaseEnvironments) { throw "Unknown or unapproved firmware environment: $envName" }
}

$Results = @()

function Invoke-TestStep {
    param(
        [string]$Name,
        [scriptblock]$Action
    )

    Write-Host ""
    Write-Host "=== $Name ===" -ForegroundColor Cyan
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    try {
        & $Action
        $sw.Stop()
        $script:Results += [pscustomobject]@{
            Name = $Name
            Passed = $true
            DurationSec = [Math]::Round($sw.Elapsed.TotalSeconds, 2)
            Message = "OK"
        }
        Write-Host "PASS $Name ($([Math]::Round($sw.Elapsed.TotalSeconds, 2))s)" -ForegroundColor Green
    }
    catch {
        $sw.Stop()
        $message = $_.Exception.Message
        $script:Results += [pscustomobject]@{
            Name = $Name
            Passed = $false
            DurationSec = [Math]::Round($sw.Elapsed.TotalSeconds, 2)
            Message = $message
        }
        Write-Host "FAIL ${Name}: $message" -ForegroundColor Red
        if (-not $ContinueOnError) {
            throw
        }
    }
}

function Invoke-External {
    param([string[]]$Arguments)

    $exe = $Arguments[0]
    $rest = @()
    if ($Arguments.Count -gt 1) {
        $rest = $Arguments[1..($Arguments.Count - 1)]
    }
    Write-Host "$exe $($rest -join ' ')" -ForegroundColor DarkCyan

    # Prevent native-command stderr from triggering $ErrorActionPreference=Stop
    # (e.g. git diff --check CRLF warnings). Exit code is the failure signal.
    $prevEAP = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        & $exe @rest
    } finally {
        $ErrorActionPreference = $prevEAP
    }
    if ($LASTEXITCODE -ne 0) {
        throw "Command failed with exit code ${LASTEXITCODE}: $exe $($rest -join ' ')"
    }
}
function Test-CommandAvailable {
    param([string]$Command)
    return $null -ne (Get-Command $Command -ErrorAction SilentlyContinue)
}

function Get-NativeToolchainBinCandidates {
    $candidates = @()

    if (-not [string]::IsNullOrWhiteSpace($env:FASTBEE_NATIVE_TOOLCHAIN_BIN)) {
        $candidates += $env:FASTBEE_NATIVE_TOOLCHAIN_BIN
    }

    # MSYS2/MinGW 路径仅在 Windows 下有效
    if ($IsWin) {
        $candidates += @(
            "D:\msys64\ucrt64\bin",
            "C:\msys64\ucrt64\bin",
            "D:\msys64\mingw64\bin",
            "C:\msys64\mingw64\bin",
            "D:\msys64\clang64\bin",
            "C:\msys64\clang64\bin"
        )
    }

    return $candidates | Where-Object {
        -not [string]::IsNullOrWhiteSpace($_)
    } | Select-Object -Unique
}

function Ensure-NativeToolchainPath {
    if ((Test-CommandAvailable "gcc") -and (Test-CommandAvailable "g++")) {
        $gccBin = Split-Path -Parent (Get-Command "gcc").Source
        $gppBin = Split-Path -Parent (Get-Command "g++").Source
        if ($gccBin -eq $gppBin) {
            $pathParts = $env:Path -split [System.IO.Path]::PathSeparator
            if ($pathParts.Count -eq 0 -or $pathParts[0] -ne $gccBin) {
                $env:Path = "$gccBin$([System.IO.Path]::PathSeparator)$env:Path"
            }
            Write-Host "Using native toolchain: $gccBin" -ForegroundColor DarkCyan
        }
        return
    }

    # Windows 下可执行文件带 .exe 后缀，Linux/macOS 不带
    $gccExe = if ($IsWin) { "gcc.exe" } else { "gcc" }
    $gppExe = if ($IsWin) { "g++.exe" } else { "g++" }

    foreach ($candidate in Get-NativeToolchainBinCandidates) {
        $resolved = ""
        try {
            $resolved = [System.IO.Path]::GetFullPath($candidate)
        }
        catch {
            continue
        }

        if ((Test-Path (Join-Path $resolved $gccExe)) -and
            (Test-Path (Join-Path $resolved $gppExe))) {
            $pathParts = $env:Path -split [System.IO.Path]::PathSeparator
            if ($pathParts -notcontains $resolved) {
                $env:Path = "$resolved$([System.IO.Path]::PathSeparator)$env:Path"
            }
            Write-Host "Using native toolchain: $resolved" -ForegroundColor DarkCyan
            return
        }
    }
}

function Invoke-StaticChecks {
    # Keep local and CI host regression coverage identical. package.json is the
    # single registration point; validate-test-coverage.js guards that list.
    Invoke-External @("npm", "test")
    $psArgs = @($psExe)
    if ($IsWin) { $psArgs += @("-ExecutionPolicy", "Bypass") }
    $psArgs += @("-File", (Join-Path "scripts" "validate-powershell-syntax.ps1"))
    Invoke-External $psArgs
}

function Assert-DeviceTarget {
    param([string]$CheckName)

    if ([string]::IsNullOrWhiteSpace($BaseUrl)) {
        throw "$CheckName requires an explicit STA -BaseUrl (for example http://192.168.5.55)"
    }
    if ($BaseUrl -match '^https?://192\.168\.4\.1(?::\d+)?/?$') {
        throw "$CheckName refuses the device AP address 192.168.4.1; use the device STA address"
    }
}

function Invoke-Doctor {
    $args = @($psExe)
    if ($IsWin) { $args += @("-ExecutionPolicy", "Bypass") }
    $args += @("-File", (Join-Path "scripts" "doctor.ps1"))
    if (-not [string]::IsNullOrWhiteSpace($Port)) {
        $args += @("-Port", $Port)
    }
    if ($Checks -contains "native" -or $Checks -contains "all") {
        $args += "-RequireNativeToolchain"
    }
    Invoke-External $args
}

function Invoke-NativeTests {
    Ensure-NativeToolchainPath
    # Ensure build directory exists (may be removed by clean operations)
    $nativeBuildDir = Join-Path (Join-Path (Join-Path $ProjectDir ".pio") "build") "native"
    if (-not (Test-Path $nativeBuildDir)) {
        New-Item -ItemType Directory -Force -Path $nativeBuildDir | Out-Null
    }
    # On Windows the pio.exe launcher can exit before its Python child finishes,
    # leaving an incomplete log and a second build still running in the background.
    # Invoke PlatformIO through its Python environment so WaitForExit owns the
    # complete test process. File redirection also avoids PowerShell treating
    # normal compiler stderr as a terminating error.
    Write-Host "pio test -e native" -ForegroundColor DarkCyan
    $stdoutFile = Join-Path (Join-Path $ProjectDir ".pio") "native-test-stdout.log"
    $stderrFile = Join-Path (Join-Path $ProjectDir ".pio") "native-test-stderr.log"
    Remove-Item -LiteralPath $stdoutFile, $stderrFile -Force -ErrorAction SilentlyContinue

    $nativeTestCommand = "pio"
    $nativeTestArguments = @("test", "-e", "native")
    if ($IsWin) {
        $pioCommand = Get-Command "pio" -ErrorAction Stop
        $pioPython = Join-Path (Split-Path -Parent $pioCommand.Source) "python.exe"
        if (-not (Test-Path -LiteralPath $pioPython)) {
            throw "PlatformIO Python runtime not found beside pio.exe: $pioPython"
        }
        $nativeTestCommand = $pioPython
        $nativeTestArguments = @("-m", "platformio", "test", "-e", "native")
    }

    $prevEAP = $ErrorActionPreference
    $ErrorActionPreference = 'SilentlyContinue'
    try {
        $proc = Start-Process -FilePath $nativeTestCommand -ArgumentList $nativeTestArguments `
            -NoNewWindow -PassThru `
            -RedirectStandardOutput $stdoutFile `
            -RedirectStandardError $stderrFile
        $proc.WaitForExit() | Out-Null
    } finally {
        $ErrorActionPreference = $prevEAP
    }

    # Stream both channels only after the complete process has exited.
    if (Test-Path $stdoutFile) { Get-Content $stdoutFile | Write-Host }
    if ((Test-Path $stderrFile) -and (Get-Item $stderrFile).Length -gt 0) {
        Get-Content $stderrFile | Write-Host
    }

    # Parse summary: "=== N test cases: N succeeded in X ===". PlatformIO can
    # emit the final summary on either channel, so inspect both current logs.
    $logContent = @()
    $logContent += Get-Content -Path $stdoutFile -ErrorAction SilentlyContinue
    $logContent += Get-Content -Path $stderrFile -ErrorAction SilentlyContinue
    if ($logContent) {
        $summaryLine = $logContent | Where-Object { [string]$_ -match '===+ \d+ test cases?:' } | Select-Object -Last 1
        if ($summaryLine) {
            $summaryLine = [string]$summaryLine
            if ($summaryLine -match '(\d+) test cases?:.*?(\d+) succeeded') {
                $total = [int]$Matches[1]
                $passed = [int]$Matches[2]
                # Windows may surface PlatformIO's successful 0xFFFFFFFF
                # launcher status as either signed -1 or unsigned 4294967295.
                # The parsed all-passed summary remains mandatory, so accepting
                # both representations cannot hide a failed test run.
                $nativeExitCode = [int64]$proc.ExitCode
                $nativeExitAccepted = $nativeExitCode -eq 0 -or
                                      $nativeExitCode -eq -1 -or
                                      $nativeExitCode -eq 4294967295
                if ($passed -eq $total -and $total -gt 0 -and $nativeExitAccepted) {
                    Write-Host "All $total tests passed" -ForegroundColor Green
                    return
                }
                $failed = $total - $passed
                throw "Native tests failed: $failed/$total test case(s) did not pass (exit code $nativeExitCode)"
            }
        }
    }
    throw "Could not parse native test summary (PlatformIO exit code $($proc.ExitCode)); inspect $stdoutFile and $stderrFile"
}

function Invoke-BuildMatrix {
    if ($Framework -eq "idf") {
        Invoke-External (@("node", (Join-Path "scripts" "run-firmware-tests.js"), "--framework=idf") + $Environments)
        return
    }
    # C8: pre-flight penv platformio core pin check (scripts/platformio-core-pin.json)
    Assert-PioCoreVersion
    # Build environments one by one to avoid long-running timeout. Keep local
    # parity with CI: each environment also builds the LittleFS image and
    # validates the current build artifacts (ci.yml firmware-build). -SkipFs
    # restores the fast firmware-only path.
    foreach ($envName in $Environments) {
        Invoke-External @("pio", "run", "-e", $envName, "--silent")
        if ($SkipFs) {
            continue
        }
        Invoke-External @("pio", "run", "-e", $envName, "--target", "buildfs", "--silent")
        Invoke-External @("node", (Join-Path "scripts" "test-build-artifacts.js"), "--env=$envName", "--current-build", "--framework=pio")
    }
}

function Invoke-ArtifactMatrix {
    $scriptPath = Join-Path (Join-Path $ProjectDir "scripts") "build-all-artifacts.ps1"
    $params = @{
        Environments = $Environments
        Framework = $Framework
    }
    if ($CleanArtifacts) {
        $params.CleanOutput = $true
    }
    if ($SkipBuildForArtifacts -or ($Framework -eq "idf" -and $Checks -contains "build")) {
        $params.SkipBuild = $true
    }

    $switches = @()
    if ($CleanArtifacts) { $switches += "-CleanOutput" }
    if ($params.SkipBuild) { $switches += "-SkipBuild" }
    $switches += "-Framework $Framework"
    $execPolicyArg = if ($IsWin) { "-ExecutionPolicy Bypass " } else { "" }
    Write-Host "${psExe} ${execPolicyArg}-File $(Join-Path scripts build-all-artifacts.ps1) -Environments $($Environments -join ',') $($switches -join ' ')" -ForegroundColor DarkCyan
    & $scriptPath @params
    if ($LASTEXITCODE -ne 0) {
        throw "Artifact build failed with exit code $LASTEXITCODE"
    }
}

function Protect-DeviceCheckMessage {
    param([string]$Message)
    if ($Password) { $Message = $Message.Replace($Password, "[redacted]") }
    return $Message
}

function Invoke-DeviceCheck {
    param([ValidateSet("smoke", "soak")][string]$Kind)

    # 用脚本作用域隔离结果，凭据只通过内存中的参数表传递。
    $scriptPath = Join-Path $PSScriptRoot "$Kind-test-device.ps1"
    $options = @{
        BaseUrl = $BaseUrl
        Profile = $DeviceProfile
        Username = $Username
        Password = $Password
        TimeoutSec = $TimeoutSec
        RetryCount = $RetryCount
        DelayMs = $DelayMs
    }
    if ($RequireNetworkConnected) { $options.RequireNetworkConnected = $true }
    if ($RequireMqttConnected) { $options.RequireMqttConnected = $true }
    if ($Kind -eq "soak") {
        $options.Rounds = $SoakRounds
        $options.StabilityPreset = $StabilityPreset
        $options.ReportPath = Join-Path $ReportDir ("soak-{0}-{1}.csv" -f $DeviceProfile, (Get-Date -Format "yyyyMMdd-HHmmss"))
        # 只传显式覆盖值，避免默认的 0 覆盖 release 预设。
        foreach ($name in @(
            "MaxFailureRatePercent", "MaxP95LatencyMs", "MaxConsecutiveFailures",
            "MaxEndpointFailureRatePercent", "MaxUptimeResetCount", "MinHeapFreeBytes",
            "MinHeapMaxAllocBytes", "MaxHeapFreeDropBytes", "MaxHeapMaxAllocDropBytes",
            "MinPsramFreeBytes", "MaxPsramFreeDropBytes"
        )) {
            if ($script:RootBoundParameters.ContainsKey($name)) {
                $options[$name] = $script:RootBoundParameters[$name]
            }
        }
    }

    # 子脚本可能抛出异常或显式 exit。不可沿用之前构建命令的退出码。
    $previousExitCode = $global:LASTEXITCODE
    try {
        $global:LASTEXITCODE = 0
        & $scriptPath @options *>&1 | Out-String -Stream -Width 4096 | ForEach-Object {
            Write-Host (Protect-DeviceCheckMessage $_)
        }
        if ($global:LASTEXITCODE -ne 0) {
            throw "Device $Kind check exited with code $global:LASTEXITCODE"
        }
    } catch {
        throw (Protect-DeviceCheckMessage $_.Exception.Message)
    } finally {
        $global:LASTEXITCODE = $previousExitCode
    }
}

function Invoke-BrowserQuick {
    $browserDir = Join-Path $ProjectDir "test\browser"
    Push-Location $browserDir
    try {
        $env:DEVICE_IP = $BaseUrl -replace "^https?://", "" -replace ":\d+$", ""
        $env:DEVICE_PORT = if ($Port) { $Port } else { "80" }
        $env:TEST_DELAY_MS = "500"
        $env:FAST_MODE = "1"
        if ($DeviceSerial) { $env:DEVICE_SERIAL = $DeviceSerial }
        Write-Host "运行快速浏览器核心用例..." -ForegroundColor Yellow
        Invoke-External @("npx", "playwright", "test", "-c", "playwright.quick.config.ts")
    } finally {
        Pop-Location
    }
}

function Invoke-BrowserFull {
    $browserDir = Join-Path $ProjectDir "test\browser"
    Push-Location $browserDir
    try {
        $env:DEVICE_IP = $BaseUrl -replace "^https?://", "" -replace ":\d+$", ""
        $env:DEVICE_PORT = if ($Port) { $Port } else { "80" }
        if ($DeviceSerial) { $env:DEVICE_SERIAL = $DeviceSerial }
        Write-Host "运行完整浏览器测试（以 test/browser 当前用例集为准）..." -ForegroundColor Yellow
        Invoke-External @("npx", "playwright", "test")
    } finally {
        Pop-Location
    }
}

$requestedDeviceChecks = @(
    $Checks | Where-Object {
        $_ -in @("device-smoke", "device-soak", "browser-quick", "browser")
    }
)
if ($requestedDeviceChecks.Count -gt 0) {
    Assert-DeviceTarget -CheckName ($requestedDeviceChecks -join ",")
}

Write-Host "FastBee test matrix" -ForegroundColor Green
$lockChecks = @("static", "native", "build", "artifacts")
$requiresFirmwareLock = @($Checks | Where-Object { $_ -in $lockChecks }).Count -gt 0
$firmwareLock = $null
if ($requiresFirmwareLock) {
    $firmwareLock = Enter-FastBeeFirmwareBuildLock `
        -ProjectRoot $ProjectDir `
        -Label "test-all:$($Checks -join ',')" `
        -Environment ($Environments -join ",")
}
try {
Write-Host "  Checks       : $($Checks -join ', ')"
Write-Host "  Environments : $($Environments -join ', ')"
Write-Host "  Device       : $BaseUrl ($DeviceProfile)"
Write-Host "  Stability    : $StabilityPreset"
if ($Port) {
    Write-Host "  Port         : $Port"
}

if ($Checks -contains "doctor") {
    Invoke-TestStep -Name "doctor" -Action { Invoke-Doctor }
}
if ($Checks -contains "static") {
    Invoke-TestStep -Name "static" -Action { Invoke-StaticChecks }
}
if ($Checks -contains "native") {
    Invoke-TestStep -Name "native" -Action { Invoke-NativeTests }
}
if ($Checks -contains "build") {
    Invoke-TestStep -Name "build" -Action { Invoke-BuildMatrix }
}
if ($Checks -contains "artifacts") {
    Invoke-TestStep -Name "artifacts" -Action { Invoke-ArtifactMatrix }
}
if ($Checks -contains "device-smoke") {
    Assert-DeviceTarget -CheckName "device-smoke"
    Invoke-TestStep -Name "device-smoke" -Action { Invoke-DeviceCheck -Kind smoke }
}
if ($Checks -contains "device-soak") {
    Assert-DeviceTarget -CheckName "device-soak"
    Invoke-TestStep -Name "device-soak" -Action { Invoke-DeviceCheck -Kind soak }
}
if ($Checks -contains "browser-quick") {
    Assert-DeviceTarget -CheckName "browser-quick"
    Invoke-TestStep -Name "browser-quick" -Action { Invoke-BrowserQuick }
}
if ($Checks -contains "browser") {
    Assert-DeviceTarget -CheckName "browser"
    Invoke-TestStep -Name "browser" -Action { Invoke-BrowserFull }
}

Write-Host ""
$Results | Format-Table Name, Passed, DurationSec, Message -AutoSize

$failed = @($Results | Where-Object { -not $_.Passed })
if ($failed.Count -gt 0) {
    throw "Test matrix failed: $($failed.Count) step(s)."
}

Write-Host "Test matrix passed: $($Results.Count) step(s)." -ForegroundColor Green
}
finally {
    if ($null -ne $firmwareLock) {
        Exit-FastBeeFirmwareBuildLock -Handle $firmwareLock
    }
}
