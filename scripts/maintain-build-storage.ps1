#requires -Version 7.2
# Local maintenance. Preview is the default. No caller-supplied root or file patterns.
[CmdletBinding()]
param(
    [switch]$Apply,
    [switch]$HistoryOnly,
    [ValidateRange(1,7200)][int]$TimeoutSeconds = 120
)
$ErrorActionPreference = 'Stop'
$root = [IO.Path]::GetFullPath((Split-Path -Parent $PSScriptRoot))
$archive = Join-Path $root 'artifacts'
$outDir = Join-Path $archive 'storage-maintenance'
$run = [datetime]::UtcNow.ToString('yyyyMMddTHHmmssfffffffZ')
$cold = [datetime]::UtcNow.AddDays(-30)
$stale = [datetime]::UtcNow.AddDays(-14)
$changes = [Collections.Generic.List[object]]::new()
$summary = [ordered]@{
    run = $run; apply = [bool]$Apply; historyOnly = [bool]$HistoryOnly
    files = 0; logicalBytes = 0L; zipBytes = 0L; compressed = 0; skipped = 0
}

# Reject redirects at every level, including PowerShell junctions and hidden ancestors.
function Test-StoragePath([string]$Path) {
    $full = [IO.Path]::GetFullPath($Path)
    $rel = [IO.Path]::GetRelativePath($root, $full)
    if ($full -cne $Path -or $rel -notmatch '^(artifacts|\.pio)([\\/]|$)') { return $false }
    for ($p = $full; $p -ne $root; $p = [IO.Path]::GetDirectoryName($p)) {
        if (!$p -or (![IO.Directory]::Exists($p) -and ![IO.File]::Exists($p)) -or
            ([IO.File]::GetAttributes($p) -band [IO.FileAttributes]::ReparsePoint)) { return $false }
    }
    return $true
}

function Get-StorageHash([string]$Path) {
    $stream = [IO.File]::OpenRead($Path)
    try { [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($stream)) }
    finally { $stream.Dispose() }
}

function Test-ColdFile([IO.FileInfo]$File) {
    $File.Refresh()
    return $File.Exists -and $File.LastWriteTimeUtc -lt $cold -and
        !($File.Attributes -band [IO.FileAttributes]::ReadOnly) -and !$File.LinkType
}

function Add-StorageRecord($Action, $Path, $Count, $Bytes) {
    $changes.Add([ordered]@{
        action = $Action; path = [IO.Path]::GetRelativePath($root, $Path)
        files = $Count; bytes = $Bytes
    })
    if ($Action -eq 'compress') { $summary.compressed += $Count }
    else { $summary.files += $Count; $summary.logicalBytes += $Bytes }
}

# Do not follow links or descend into unrelated projects, private materials or backups.
function Get-CacheFiles([IO.DirectoryInfo]$Dir) {
    foreach ($entry in $Dir.EnumerateFileSystemInfos()) {
        if ($entry.Attributes -band [IO.FileAttributes]::ReparsePoint) { continue }
        if ($entry -is [IO.FileInfo]) { $entry }
        elseif ($entry.Name -match '^[a-z0-9_-]+$' -and $entry.Name -notmatch 'backup|private|secret|credentials|archive|vendor|node_modules') {
            Get-CacheFiles $entry
        }
    }
}

function Save-ObjectArchive($Dir, $Files, $Hashes) {
    # The original relocation manifest remains authoritative. Never derive an
    # input or deletion path from a manifest entry or a ZIP entry.
    $zipPath = Join-Path $outDir "r4-$($Dir.Name)-$run.zip"
    $part = "$zipPath.partial"
    $stream = [IO.File]::Open($part, 'CreateNew', 'Write', 'None')
    try {
        $zip = [IO.Compression.ZipArchive]::new($stream, 'Create', $true)
        try {
            foreach ($f in $Files) {
                $key = [IO.Path]::GetRelativePath($Dir.FullName, $f.FullName).Replace('\','/')
                [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, $f.FullName, $key, 'Optimal')
            }
        } finally { $zip.Dispose() }
    } finally { $stream.Dispose() }

    $zip = [IO.Compression.ZipFile]::OpenRead($part)
    try {
        if ($zip.Entries.Count -ne $Files.Count) { throw 'Incomplete archive' }
        foreach ($entry in $zip.Entries) {
            $inputStream = $entry.Open()
            try { $digest = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($inputStream)) }
            finally { $inputStream.Dispose() }
            if ($digest -ne $Hashes[$entry.FullName]) { throw 'Archive SHA-256 mismatch' }
        }
    } finally { $zip.Dispose() }
    [IO.File]::Move($part, $zipPath)
    $summary.zipBytes += [IO.FileInfo]::new($zipPath).Length
    foreach ($f in $Files) {
        $key = [IO.Path]::GetRelativePath($Dir.FullName, $f.FullName).Replace('\','/')
        if (!(Test-StoragePath $f.FullName) -or !(Test-ColdFile $f) -or
            (Get-StorageHash $f.FullName) -ne $Hashes[$key]) { throw 'Source changed after archiving' }
        Remove-Item -LiteralPath $f.FullName
    }
    Add-StorageRecord 'archive' $zipPath $Files.Count (($Files | Measure-Object Length -Sum).Sum)
}

function Invoke-RelocatedCache {
    $path = Join-Path $archive 'system-plan-r4-build-cache-preserved-20261001'
    if (!(Test-StoragePath $path)) { return }
    $report = Join-Path $path 'report.json'
    if (!(Test-StoragePath $report)) { return }
    $records = Get-Content -LiteralPath $report -Raw | ConvertFrom-Json
    foreach ($dir in [IO.DirectoryInfo]::new($path).EnumerateDirectories()) {
        if ($dir.Name -notmatch '^esp32(c3|c6|s3)?-F(4|8|16)R[08]$' -or !(Test-StoragePath $dir.FullName)) { continue }
        $match = @($records | Where-Object { $_.environment -eq $dir.Name -and $_.status -eq 'VERIFIED_RELOCATED' })
        $manifest = Join-Path $path "$($dir.Name)-manifest.json"
        if ($match.Count -ne 1 -or $match[0].preservedPath -ne $dir.FullName -or
            !(Test-StoragePath $manifest) -or [IO.Directory]::Exists($match[0].source)) { continue }
        $hashes = @{}
        foreach ($line in (Get-Content -LiteralPath $manifest -Raw | ConvertFrom-Json)) {
            $hashes.Add($line.path.Replace('\','/'), $line.sha256)
        }
        $files = @(foreach ($f in (Get-CacheFiles $dir)) {
            if ($f.Extension -notin '.o','.d' -and $f.Name -notmatch '^\.sconsign\d+\.dblite$') { continue }
            $key = [IO.Path]::GetRelativePath($dir.FullName, $f.FullName).Replace('\','/')
            if ((Test-ColdFile $f) -and $hashes.ContainsKey($key) -and (Get-StorageHash $f.FullName) -eq $hashes[$key]) { $f }
            else { $summary.skipped++ }
        })
        if (!$files.Count) { continue }
        if ($Apply) { Save-ObjectArchive $dir $files $hashes }
        else { Add-StorageRecord 'archive' $dir.FullName $files.Count (($files | Measure-Object Length -Sum).Sum) }
    }
}

function Invoke-OldIndexes {
    $r6 = 'system-plan-r6-build-cache-20261001'
    foreach ($name in $r6,'c6-r13-capacity-20261006-r1','c6-save-restore-capacity-20261006-r1') {
        $parent = Join-Path $archive $name
        if (!(Test-StoragePath $parent)) { continue }
        if ($name -eq $r6) {
            $path = Join-Path $parent 'build'
            $meta = Join-Path $parent 'storage-report.json'
            if (!(Test-StoragePath $meta)) { continue }
            $record = Get-Content -LiteralPath $meta -Raw | ConvertFrom-Json
            if ($record.status -ne 'PASS' -or $record.buildDirectory -ne $path -or
                [IO.Directory]::Exists($record.accessPath)) { continue }
        } else {
            $path = Join-Path $parent 'build-cache'
            $config = Join-Path $path 'config'
            if (!(Test-StoragePath $config) -or (Get-Content -LiteralPath $config -Raw | ConvertFrom-Json).prefix_len -ne 2) { continue }
        }
        if (!(Test-StoragePath $path)) { continue }
        $count = 0; $size = 0L
        foreach ($f in (Get-CacheFiles ([IO.DirectoryInfo]::new($path)))) {
            $rel = [IO.Path]::GetRelativePath($path, $f.FullName)
            $signature = $f.Name -match '^\.sconsign\d+\.dblite$'
            $cacheEntry = $name -ne $r6 -and $rel -match '^([a-f0-9]{2})[\\/]\1[a-f0-9]{30}$'
            if (!($signature -or $cacheEntry) -or !(Test-ColdFile $f)) { continue }
            if (!(Test-StoragePath $f.FullName)) { throw 'Index path changed' }
            $size += $f.Length; $count++
            if ($Apply) { Remove-Item -LiteralPath $f.FullName }
        }
        if ($count) { Add-StorageRecord 'index' $path $count $size }
    }
}

function Compress-ColdSymbols {
    # Keep the symbol paths used by crash analysis. Do not touch bin images.
    if (!$IsWindows -or !(Test-StoragePath $archive)) { return }
    foreach ($dir in [IO.DirectoryInfo]::new($archive).EnumerateDirectories('*-release')) {
        if ($dir.Name -notmatch '^[a-z0-9_-]+-release$' -or $dir.Name -match 'backup|private|secret' -or
            !(Test-StoragePath $dir.FullName) -or $dir.LastWriteTimeUtc -ge $cold) { continue }
        foreach ($leaf in 'firmware.elf','firmware.map') {
            $f = [IO.FileInfo]::new((Join-Path $dir.FullName $leaf))
            if (!$f.Exists -or !(Test-StoragePath $f.FullName) -or !(Test-ColdFile $f) -or
                $f.Attributes -band [IO.FileAttributes]::Compressed) { continue }
            if ($Apply) {
                $digest = Get-StorageHash $f.FullName
                & "$env:SystemRoot\System32\compact.exe" /C /Q $f.FullName | Out-Null
                $rc = $LASTEXITCODE
                $f.Refresh()
                if ((Get-StorageHash $f.FullName) -ne $digest) { throw 'Symbol SHA-256 changed' }
                if ($rc -ne 0 -or !($f.Attributes -band [IO.FileAttributes]::Compressed)) {
                    $summary.skipped++; continue
                }
            }
            Add-StorageRecord 'compress' $f.FullName 1 $f.Length
        }
    }
}

# Limit weekly cleanup to reproducible compiler objects in inactive PIO
# environments. Keep libraries, symbols, binaries and all validation records.
function Clear-ColdBuildObjects {
    $parent = Join-Path $root '.pio/build'
    if (!(Test-StoragePath $parent)) { return }
    foreach ($dir in [IO.DirectoryInfo]::new($parent).EnumerateDirectories()) {
        if ($dir.Name -notmatch '^(native|esp32(c3|c6|s3)?-F(4|8|16)R[08])$' -or
            !(Test-StoragePath $dir.FullName) -or $dir.LastWriteTimeUtc -ge $cold) { continue }
        $entries = @(Get-ChildItem -LiteralPath $dir.FullName -Force -Recurse)
        if ($entries | Where-Object {
            $_.LastWriteTimeUtc -ge $cold -or $_.Attributes -band [IO.FileAttributes]::ReparsePoint -or
            $_.Name -in '.git','AGENTS.md','artifacts','backup','backups','private'
        } | Select-Object -First 1) { continue }
        $count = 0; $bytes = 0L
        foreach ($f in $entries) {
            if ($f.PSIsContainer -or $f.Name -notmatch '\.(c|cc|cpp|cxx|s)\.(o|obj)$' -or
                !(Test-StoragePath $f.FullName) -or !(Test-ColdFile $f)) { continue }
            $count++; $bytes += $f.Length
            if ($Apply) { Remove-Item -LiteralPath $f.FullName }
        }
        if ($count) { Add-StorageRecord 'compiler-object' $dir.FullName $count $bytes }
    }
}

# Only retire a whole dependency if an active environment has the same
# relative files and contents. Keep locally patched or older versions intact.
function Clear-RetiredDependencies {
    $ini = Get-Content -LiteralPath (Join-Path $root 'platformio.ini') -Raw
    foreach ($chip in 'esp32','esp32s3') {
        if ($ini -match "(?i)$chip-F8R4" -or $ini -notmatch "(?im)^\[env:$chip-F8R0\]\s*$") { continue }
        $old = Join-Path $root ".pio/libdeps/$chip-F8R4"
        $active = Join-Path $root ".pio/libdeps/$chip-F8R0"
        if (!(Test-StoragePath $old) -or !(Test-StoragePath $active)) { continue }
        foreach ($lib in [IO.DirectoryInfo]::new($old).EnumerateDirectories()) {
            $copy = Join-Path $active $lib.Name
            if (!(Test-StoragePath $lib.FullName) -or !(Test-StoragePath $copy) -or
                $lib.LastWriteTimeUtc -ge $cold -or $lib.Name.StartsWith('.')) { continue }
            $entries = @(Get-ChildItem -LiteralPath $lib.FullName -Recurse -Force)
            $files = [Collections.Generic.List[object]]::new()
            $identical = $true
            $bytes = 0L
            foreach ($entry in $entries) {
                if ($entry.Attributes -band [IO.FileAttributes]::ReparsePoint -or
                    $entry.Name -in '.git','AGENTS.md' -or $entry.LastWriteTimeUtc -ge $cold) {
                    $identical = $false; break
                }
                if ($entry.PSIsContainer) { continue }
                $peer = Join-Path $copy ([IO.Path]::GetRelativePath($lib.FullName, $entry.FullName))
                if (!(Test-ColdFile $entry) -or !(Test-StoragePath $entry.FullName) -or
                    !(Test-StoragePath $peer) -or ![IO.File]::Exists($peer) -or
                    (Get-StorageHash $entry.FullName) -ne (Get-StorageHash $peer)) {
                    $identical = $false; break
                }
                $files.Add($entry); $bytes += $entry.Length
            }
            if (!$identical -or !$files.Count) { $summary.skipped++; continue }
            if ($Apply) {
                foreach ($file in $files) {
                    $peer = Join-Path $copy ([IO.Path]::GetRelativePath($lib.FullName, $file.FullName))
                    if (!(Test-StoragePath $file.FullName) -or !(Test-StoragePath $peer) -or
                        !(Test-ColdFile $file) -or (Get-StorageHash $file.FullName) -ne (Get-StorageHash $peer)) {
                        throw 'Dependency changed during maintenance'
                    }
                    Remove-Item -LiteralPath $file.FullName
                }
                foreach ($sub in ($entries | Where-Object PSIsContainer | Sort-Object { $_.FullName.Length } -Descending)) {
                    if (!(Test-StoragePath $sub.FullName)) { throw 'Dependency path changed' }
                    [IO.Directory]::Delete($sub.FullName, $false)
                }
                if (!(Test-StoragePath $lib.FullName)) { throw 'Dependency path changed' }
                [IO.Directory]::Delete($lib.FullName, $false)
            }
            Add-StorageRecord 'retired-library' $lib.FullName $files.Count $bytes
        }
    }
}

function Clear-OldStages {
    $path = Join-Path $root '.pio/fs-staging'
    if (!(Test-StoragePath $path)) { return }
    foreach ($dir in [IO.DirectoryInfo]::new($path).EnumerateDirectories()) {
        if ($dir.Name -notmatch '^((full-)?esp32(c3|s3|c6)?-F(4|8|16)R[08]-\d{8}-\d{6}|run-\d{13})(-\d+(-[a-f0-9]{8})?)?$' -or
            !(Test-StoragePath $dir.FullName) -or $dir.LastWriteTimeUtc -ge $stale) { continue }
        $files = [Collections.Generic.List[object]]::new()
        $queue = [Collections.Generic.Stack[IO.DirectoryInfo]]::new()
        $subdirs = [Collections.Generic.Stack[string]]::new()
        $queue.Push($dir)
        $valid = $true
        while ($queue.Count -and $valid) {
            foreach ($item in $queue.Pop().EnumerateFileSystemInfos()) {
                $rel = [IO.Path]::GetRelativePath($dir.FullName, $item.FullName).Replace('\','/')
                if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint -or $item.LastWriteTimeUtc -ge $stale -or
                    $item.Name.StartsWith('.') -or $rel -match 'backup|private|cookie|password|secret|token') { $valid = $false; break }
                if ($item -is [IO.DirectoryInfo]) {
                    if ($rel -notmatch '^(config|logs|www(/.+)?)$') { $valid = $false; break }
                    $queue.Push($item); $subdirs.Push($item.FullName); continue
                }
                if ($item.LinkType -or $item.IsReadOnly) { $valid = $false; break }
                if ($rel -match '^config/[\w-]+\.json$') {
                    $factory = Join-Path $root "data/$rel"
                    if (![IO.File]::Exists($factory) -or (Get-StorageHash $factory) -ne (Get-StorageHash $item.FullName)) { $valid = $false; break }
                } elseif ($rel -eq 'logs/system.log') {
                    if ($item.Length) { $valid = $false; break }
                } elseif ($rel -notmatch '^www/.+\.(gz|png|ico|svg|woff2?|json)$') { $valid = $false; break }
                $files.Add($item)
            }
        }
        if (!$valid -or ![IO.File]::Exists((Join-Path $dir.FullName 'www/index.html.gz'))) { $summary.skipped++; continue }
        $bytes = ($files | Measure-Object Length -Sum).Sum
        if ($Apply) {
            foreach ($f in $files) {
                if (!(Test-StoragePath $f.FullName) -or !$f.FullName.StartsWith($dir.FullName + [IO.Path]::DirectorySeparatorChar) -or
                    [IO.File]::GetLastWriteTimeUtc($f.FullName) -ne $f.LastWriteTimeUtc) { throw 'Stage changed' }
                Remove-Item -LiteralPath $f.FullName
            }
            # Remove only empty directories. A newly arrived file must survive.
            foreach ($sub in $subdirs) {
                if (!(Test-StoragePath $sub)) { throw 'Stage link detected' }
                [IO.Directory]::Delete($sub, $false)
            }
            [IO.Directory]::Delete($dir.FullName, $false)
        }
        Add-StorageRecord 'stage' $dir.FullName $files.Count $bytes
    }
}

$top = git -C $root rev-parse --show-toplevel
if ($LASTEXITCODE -or [IO.Path]::GetFullPath($top) -ne $root -or (Get-Item -LiteralPath $root -Force).LinkType) {
    throw 'Run from a real repository checkout'
}
$tracked = git -C $root ls-files -- artifacts .pio
if ($LASTEXITCODE -or $tracked) { throw 'Maintenance roots must be untracked' }
foreach ($dir in $archive,$outDir,(Join-Path $root '.pio'),(Join-Path $root '.pio/locks')) {
    if ((Test-Path -LiteralPath $dir) -and !(Test-StoragePath $dir)) { throw 'Redirected maintenance root' }
}
$lock = $null
$exclusive = $null
try {
    if ($Apply) {
        if (!$HistoryOnly) {
            . (Join-Path $PSScriptRoot 'firmware-build-lock.ps1')
            $lock = Enter-FastBeeFirmwareBuildLock -ProjectRoot $root -Label 'storage-maintenance' -TimeoutSeconds $TimeoutSeconds
        }
        [void][IO.Directory]::CreateDirectory($outDir)
        if (!(Test-StoragePath $outDir)) { throw 'Unsafe maintenance output' }
        $guard = Join-Path $outDir 'maintenance.lock'
        if ((Test-Path -LiteralPath $guard) -and !(Test-StoragePath $guard)) { throw 'Redirected mutex' }
        $exclusive = [IO.File]::Open($guard, 'OpenOrCreate', 'ReadWrite', 'None')
    }
    Invoke-RelocatedCache
    Invoke-OldIndexes
    Compress-ColdSymbols
    if (!$HistoryOnly) {
        Clear-OldStages
        Clear-RetiredDependencies
        Clear-ColdBuildObjects
    }
    $summary.actions = $changes
    $result = $summary | ConvertTo-Json -Depth 5
    if ($Apply) {
        $report = Join-Path $outDir "$run.json"
        [IO.File]::WriteAllText($report, $result)
        Write-Host "Report: $report"
    }
    $result
} finally {
    if ($exclusive) { $exclusive.Dispose() }
    if ($lock) { Exit-FastBeeFirmwareBuildLock -Handle $lock }
}
