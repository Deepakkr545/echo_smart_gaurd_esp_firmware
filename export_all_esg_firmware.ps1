# Echo Smart Guard - read-only firmware baseline exporter, v1.0
# Windows PowerShell 5.1 / PowerShell 7. No build, install, serial access or flash.
[CmdletBinding()]
param(
    [string]$FirmwareRoot = (Get-Location).Path,
    [string]$SensorFirmwareRoot = '',
    [string]$BuzzerFirmwareRoot = '',
    [string]$DocumentationRoot = '',
    [string]$OutputDirectory = '',
    [string[]]$AdditionalDependencyRoots = @(),
    [switch]$IncludeBuildArtifacts,
    [switch]$AllowSensitiveSource,
    [switch]$CheckOnly
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
$utf8 = New-Object System.Text.UTF8Encoding($false)
$files = New-Object 'System.Collections.Generic.List[object]'
$dirs = New-Object 'System.Collections.Generic.List[string]'
$excluded = New-Object 'System.Collections.Generic.List[object]'
$tree = New-Object 'System.Collections.Generic.List[string]'
$findings = New-Object 'System.Collections.Generic.List[object]'
$manifest = New-Object 'System.Collections.Generic.List[object]'
$dependencies = New-Object 'System.Collections.Generic.List[object]'
$notes = New-Object 'System.Collections.Generic.List[string]'
$seen = @{}
function Say([string]$message) { Write-Host ('[{0}] {1}' -f (Get-Date -Format 'HH:mm:ss'),$message) -ForegroundColor Cyan }
function Assert-NoReparse([string]$pathValue) {
    $probe = [IO.Path]::GetFullPath($pathValue)
    while ($probe) {
        if (Test-Path -LiteralPath $probe) {
            if ((Get-Item -LiteralPath $probe -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Reparse point not allowed: $probe" }
        }
        $parent = [IO.Path]::GetDirectoryName($probe)
        if (!$parent -or $parent -eq $probe) { break }; $probe = $parent
    }
}
function Resolve-Directory([string]$value) {
    if (!(Test-Path -LiteralPath $value -PathType Container)) { throw "Directory missing: $value" }
    Assert-NoReparse $value
    return (Get-Item -LiteralPath $value -Force).FullName.TrimEnd('\','/')
}
function Is-Within([string]$child,[string]$parent) {
    return ($child.Equals($parent,[StringComparison]::OrdinalIgnoreCase) -or $child.StartsWith($parent.TrimEnd('\','/') + [IO.Path]::DirectorySeparatorChar,[StringComparison]::OrdinalIgnoreCase))
}
function Exclude([string]$rel,[string]$reason) {
    $excluded.Add([pscustomobject]@{Path=$rel;Reason=$reason}); $tree.Add("[EXCLUDED] $rel -- $reason")
}
function Add-Source($item,[string]$rel) {
    if ($seen.ContainsKey($rel)) { throw "Duplicate archive path: $rel" }; $seen[$rel]=$true
    $files.Add([pscustomobject]@{Path=$rel;FullName=$item.FullName;Length=$item.Length;Hash=(Get-FileHash -LiteralPath $item.FullName -Algorithm SHA256).Hash})
    $tree.Add("[FILE] $rel")
}
function Private-Reason($item) {
    if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { return 'Symlink/junction not followed' }
    if ($item.Name -match '(?i)^(\.env($|\.)|.*(?:secret|credentials?|passwords?|tokens?)[._-].*|id_rsa|id_ed25519|\.netrc|\.npmrc|arduino_secrets\.h|wifi_config\.h|local\.ini|local\.properties|platformio\.local\.ini)$' -and $item.Name -notmatch '(?i)\.(example|sample|template)(\.|$)') { return 'Potential private configuration; inspect locally' }
    if ($item.Extension -match '(?i)^\.(pem|key|p12|pfx|jks|keystore|kdbx|dmp|dump|eep|eeprom)$') { return 'Private key or device memory material' }
    if ($item.Name -match '(?i)(eeprom|flash|spiffs|littlefs|nvs)[_-]?(dump|backup|image)|^(spiffs|littlefs|eeprom)\.bin$') { return 'Possible device data or filesystem image' }
    if ($item.Name -match '(?i)^ESG_.*(?:Export|Full_Source).*\.zip(?:\.partial)?$') { return 'Prior export' }
    return ''
}
function Walk([string]$folder,[string]$label,[bool]$generated=$false) {
    foreach ($item in @(Get-ChildItem -LiteralPath $folder -Force | Sort-Object Name)) {
        $rel = "$label/$($item.Name)"
        $reason = Private-Reason $item
        if ($reason) { Exclude $rel $reason; continue }
        if ($item.PSIsContainer) {
            if ($item.Name -in @('.git','.svn','.hg','node_modules','__pycache__','.venv','.cache','.pioenvs','.piolibdeps','libdeps','packages','.platformio','ESG_Firmware_Exports')) { Exclude $rel 'Repository history or generated dependency cache'; continue }
            $nextGenerated = $generated -or ($item.Name -in @('.pio','build','out','dist','Debug','Release'))
            # Traverse generated folders only to locate narrowly allowed build metadata.
            if ($nextGenerated -and $item.Name -in @('CMakeFiles','obj','objects','.sconsign','FrameworkArduino')) { Exclude $rel 'Generated compiler intermediates'; continue }
            $dirs.Add($rel); $tree.Add("[DIR] $rel/"); Walk $item.FullName $rel $nextGenerated
        } else {
            if ($generated -or $item.Extension -match '(?i)^\.(bin|elf|hex|map|o|a|d|obj|log)$') {
                if ($item.Name -notin @('idedata.json','compile_commands.json','build_info.json','firmware.json') -and (!$IncludeBuildArtifacts -or $item.Name -notmatch '(?i)^(firmware|ESG_(Sensor|Buzzer)_Unit)([-_.][a-z0-9_-]+)*\.(bin|elf|hex|map)$')) { Exclude $rel 'Generated output or unreviewed binary/log'; continue }
            }
            if ($item.Extension -match '(?i)^\.(zip|7z|rar|tar|gz|bak|old|tmp|swp)$') { Exclude $rel 'Archive or temporary/backup file; inspect separately'; continue }
            Add-Source $item $rel
        }
    }
}
function Add-Text($archive,[string]$name,[string]$value) {
    $entry = $archive.CreateEntry($name,[IO.Compression.CompressionLevel]::Optimal)
    $writer = New-Object IO.StreamWriter($entry.Open(),$utf8)
    try { $writer.Write($value) } finally { $writer.Dispose() }
}
function Entry-Hash($entry) {
    $stream=$entry.Open(); $sha=[Security.Cryptography.SHA256]::Create()
    try { return ([BitConverter]::ToString($sha.ComputeHash($stream))).Replace('-','') } finally { $stream.Dispose(); $sha.Dispose() }
}
function Json-Array($items) { return (ConvertTo-Json -InputObject @($items.ToArray()) -Depth 10) }
function Read-Metadata([string]$folder,[string]$scope) {
    # Read only known metadata files, never run package managers or IDEs.
    if (!(Test-Path -LiteralPath $folder -PathType Container)) { return }
    Assert-NoReparse $folder
    foreach ($candidate in @(Get-ChildItem -LiteralPath $folder -Directory -Force | Sort-Object Name)) {
        if ($candidate.Attributes -band [IO.FileAttributes]::ReparsePoint) { continue }
        foreach ($metaName in @('package.json','platform.json','library.json','library.properties','platform.txt')) {
            $metaPath=Join-Path $candidate.FullName $metaName
            if (!(Test-Path -LiteralPath $metaPath -PathType Leaf)) { continue }
            if ((Get-Item -LiteralPath $metaPath -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) { continue }
            try {
                $content=[IO.File]::ReadAllText($metaPath); $name=$candidate.Name; $version='unknown'
                if ($metaName.EndsWith('.json')) {
                    $obj=ConvertFrom-Json -InputObject $content
                    if ($obj.PSObject.Properties['name']) { $name=[string]$obj.name }
                    if ($obj.PSObject.Properties['version']) { $version=[string]$obj.version }
                } else {
                    if ($content -match '(?m)^name\s*=\s*(.+)$') { $name=$Matches[1].Trim() }
                    if ($content -match '(?m)^version\s*=\s*(.+)$') { $version=$Matches[1].Trim() }
                }
                $dependencies.Add([pscustomobject]@{Scope=$scope;Name=$name;Version=$version;Metadata=$metaName;SHA256=(Get-FileHash -LiteralPath $metaPath -Algorithm SHA256).Hash})
            } catch { $notes.Add("Could not parse $scope/$($candidate.Name)/$metaName") }
        }
    }
}
function Assert-Originals {
    foreach ($file in $files) {
        Assert-NoReparse $file.FullName
        if (!(Test-Path -LiteralPath $file.FullName -PathType Leaf) -or (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash -ne $file.Hash) { throw "Source changed during export: $($file.Path)" }
    }
}
Say '1/6 - Locate firmware roots and validate paths'
$base = Resolve-Directory $FirmwareRoot
if (!$SensorFirmwareRoot -and !$BuzzerFirmwareRoot -and !(Test-Path -LiteralPath (Join-Path $base 'ESG_Sensor_Unit') -PathType Container)) {
    $nested=Join-Path $base 'ESP_Module_Firmware'
    if (Test-Path -LiteralPath $nested -PathType Container) { $base=Resolve-Directory $nested }
}
if (!$SensorFirmwareRoot) { $SensorFirmwareRoot=Join-Path $base 'ESG_Sensor_Unit' }
if (!$BuzzerFirmwareRoot) { $BuzzerFirmwareRoot=Join-Path $base 'ESG_Buzzer_Unit' }
$missing=@(); foreach ($candidate in @($SensorFirmwareRoot,$BuzzerFirmwareRoot)) { if (!(Test-Path -LiteralPath $candidate -PathType Container)) { $missing += $candidate } }
if ($missing.Count) { throw ('Missing firmware directories: ' + ($missing -join '; ') + '. Pass both explicit firmware root parameters.') }
$sensorRoot=Resolve-Directory $SensorFirmwareRoot; $buzzerRoot=Resolve-Directory $BuzzerFirmwareRoot
if ((Is-Within $sensorRoot $buzzerRoot) -or (Is-Within $buzzerRoot $sensorRoot)) { throw 'Sensor and Buzzer roots must be separate, non-overlapping directories.' }
$missing=@(); foreach ($candidate in @((Join-Path $sensorRoot 'ESG_Sensor_Unit.ino'),(Join-Path $buzzerRoot 'ESG_Buzzer_Unit.ino'))) { if (!(Test-Path -LiteralPath $candidate -PathType Leaf)) { $missing += $candidate } }
if ($missing.Count) { throw ('Missing expected sketch entry points: ' + ($missing -join '; ')) }
$commonParent = Split-Path -Parent $sensorRoot
$sharedRoot = ''; if ($commonParent -eq (Split-Path -Parent $buzzerRoot)) { $sharedRoot=$commonParent }
$docRoots=@()
if ($DocumentationRoot) { $docRoots += (Resolve-Directory $DocumentationRoot) }
elseif ($sharedRoot) {
    $outer=Split-Path -Parent $sharedRoot
    foreach ($parent in @($sharedRoot,$outer)) { foreach ($name in @('docs','Documentation','01. Start Here','2. Documentation')) { $candidate=Join-Path $parent $name; if (Test-Path -LiteralPath $candidate -PathType Container) { $docRoots += (Resolve-Directory $candidate) } } }
}
if (!$OutputDirectory) { $OutputDirectory=Join-Path (Split-Path -Parent $base) 'ESG_Firmware_Exports' }
$out=[IO.Path]::GetFullPath($OutputDirectory); Assert-NoReparse $out
foreach ($protected in (@($base,$sensorRoot,$buzzerRoot)+$docRoots)) { if (Is-Within $out $protected) { throw "Output must be outside source directories: $protected" } }
Say '2/6 - Inventory source, existing configurations and documentation'
Walk $sensorRoot 'firmware/ESG_Sensor_Unit'; Walk $buzzerRoot 'firmware/ESG_Buzzer_Unit'
if ($sharedRoot) {
    foreach ($item in @(Get-ChildItem -LiteralPath $sharedRoot -File -Force | Sort-Object Name)) {
        $rel="firmware/shared/$($item.Name)"; $reason=Private-Reason $item
        if ($reason) { Exclude $rel $reason }
        elseif ($item.Name -match '(?i)^\.(gitignore|gitattributes)$|\.(md|txt|ini|json|yaml|yml|ps1|h|hpp|cpp|c|ino|py|cmake)$') { Add-Source $item $rel }
        else { Exclude $rel 'Shared root file not recognized as source/configuration; inspect separately' }
    }
    foreach ($item in @(Get-ChildItem -LiteralPath $sharedRoot -Directory -Force | Sort-Object Name)) {
        if ($item.FullName -eq $sensorRoot -or $item.FullName -eq $buzzerRoot) { continue }
        $reason=Private-Reason $item; if ($reason) { Exclude "firmware/shared/$($item.Name)" $reason; continue }
        if ($item.Name -in @('common','shared','lib','include','libraries','scripts','tools','test','tests')) { Walk $item.FullName "firmware/shared/$($item.Name)" }
        else { Exclude "firmware/shared/$($item.Name)" 'Other shared-root directory not included; specify separately if needed' }
    }
}
$docIndex=0; foreach ($docRoot in @($docRoots | Select-Object -Unique)) { $docIndex++; Walk $docRoot ('documentation/{0:D2}_{1}' -f $docIndex,(Split-Path -Leaf $docRoot)) }
Say '3/6 - Collect dependency and firmware version evidence (no executable tools invoked)'
$pioRoot=Join-Path ([Environment]::GetFolderPath('UserProfile')) '.platformio'
if ($env:PLATFORMIO_CORE_DIR) { $pioRoot=$env:PLATFORMIO_CORE_DIR }
Read-Metadata (Join-Path $pioRoot 'packages') 'PlatformIO installed packages'
Read-Metadata (Join-Path $pioRoot 'platforms') 'PlatformIO installed platforms'
foreach ($pair in @(@{Root=$sensorRoot;Name='Sensor'},@{Root=$buzzerRoot;Name='Buzzer'})) {
    $libdeps=Join-Path $pair.Root '.pio/libdeps'
    if (Test-Path -LiteralPath $libdeps -PathType Container) { Assert-NoReparse $libdeps; foreach ($item in @(Get-ChildItem -LiteralPath $libdeps -Directory -Force)) { if (!($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) { Read-Metadata $item.FullName "$($pair.Name) environment $($item.Name)" } } }
    Read-Metadata (Join-Path $pair.Root 'lib') "$($pair.Name) project libraries"
}
$arduinoData=Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'Arduino15/packages'
if (Test-Path -LiteralPath $arduinoData -PathType Container) {
    Assert-NoReparse $arduinoData
    foreach ($vendor in @(Get-ChildItem -LiteralPath $arduinoData -Directory -Force)) {
        if ($vendor.Attributes -band [IO.FileAttributes]::ReparsePoint) { continue }
        $hw=Join-Path $vendor.FullName 'hardware'
        if (Test-Path -LiteralPath $hw -PathType Container) { Assert-NoReparse $hw; foreach ($arch in @(Get-ChildItem -LiteralPath $hw -Directory -Force)) { if (!($arch.Attributes -band [IO.FileAttributes]::ReparsePoint)) { Read-Metadata $arch.FullName "Arduino core $($vendor.Name)/$($arch.Name)" } } }
    }
}
Read-Metadata (Join-Path ([Environment]::GetFolderPath('MyDocuments')) 'Arduino/libraries') 'Arduino sketchbook libraries (default location)'
foreach ($depRoot in $AdditionalDependencyRoots) { Read-Metadata (Resolve-Directory $depRoot) 'Additional dependency inventory' }
$toolsFound=@(); foreach ($toolName in @('pio','platformio','arduino-cli','arduino','python','py','git')) { $cmd=Get-Command $toolName -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1; $toolsFound += [pscustomobject]@{Name=$toolName;OnPath=($null -ne $cmd)} }
$versions=New-Object 'System.Collections.Generic.List[object]'
$includes=New-Object 'System.Collections.Generic.List[object]'
$scanExtensions=@('.ino','.h','.hpp','.cpp','.c','.cc','.cxx','.ini','.json','.yaml','.yml','.toml','.md','.txt','.ps1','.py','.html','.js','.xml','.properties','.cfg','.csv','.env','.sh','.bat','.cmake')
Say '4/6 - Scan text source for likely embedded secrets (values never printed)'
foreach ($file in $files) {
    $ext=[IO.Path]::GetExtension($file.FullName).ToLowerInvariant()
    if ($file.FullName -eq $PSCommandPath) { continue }
    if ($scanExtensions -notcontains $ext) { continue }
    if ($file.Length -gt 20MB) { $notes.Add("Secret scan skipped oversized text: $($file.Path)"); continue }
    $lineNo=0
    foreach ($line in [IO.File]::ReadLines($file.FullName)) {
        $lineNo++
        if ($line -match '^\s*#\s*include\s*[<\"]([^>\"]+)[>\"]') { $includes.Add([pscustomobject]@{Path=$file.Path;Line=$lineNo;Include=$Matches[1]}) }
        if ($line -match '^\s*#\s*define\s+(FIRMWARE_VERSION|FW_VERSION|STORAGE_VERSION|EEPROM_VERSION)\s+(["A-Za-z0-9_.-]+)') { $versions.Add([pscustomobject]@{Path=$file.Path;Line=$lineNo;Symbol=$Matches[1];Value=$Matches[2].Trim('"')}) }
        $category=''
        if ($line -match '-----BEGIN (?:[A-Z0-9 ]+ )?PRIVATE KEY-----') { $category='Private key marker' }
        elseif ($line -match '(?<![0-9])[0-9]{6,12}:[A-Za-z0-9_-]{25,}(?![A-Za-z0-9_-])') { $category='Possible Telegram bot token' }
        elseif ($line -match '(?i)(?:password|passwd|master_pass|master_user|api[_-]?key|bot[_-]?token|wifi[_-]?pass|secret|credential|auth_pass|admin_pass|ssid)[A-Za-z0-9_]*\s*(?:\[\s*\])?\s*(?:=|:)\s*"[^"\r\n]{1,}"|^\s*#\s*define\s+\w*(?:PASS|TOKEN|SECRET|MASTER_USER|SSID)\w*\s+"[^"\r\n]+"') { $category='Possible hardcoded credential/configuration' }
        if ($category) { $findings.Add([pscustomobject]@{Path=$file.Path;Line=$lineNo;Category=$category}) }
    }
}
$checks=@(); foreach ($pair in @(@{Root=$sensorRoot;Name='Sensor'},@{Root=$buzzerRoot;Name='Buzzer'})) {
    $config=Join-Path $pair.Root 'platformio.ini'; $release=Join-Path $pair.Root 'manifest.json'; $releaseMeta=$null
    if (Test-Path -LiteralPath $release -PathType Leaf) { Assert-NoReparse $release; try { $obj=ConvertFrom-Json -InputObject ([IO.File]::ReadAllText($release)); $releaseMeta=@{}; foreach ($prop in @('latest_version','min_supported_version','file_size_bytes','sha256','release_date')) { if ($obj.PSObject.Properties[$prop]) { $releaseMeta[$prop]=$obj.$prop } } } catch { $notes.Add("Invalid manifest for $($pair.Name)") } }
    $checks += [pscustomobject]@{Unit=$pair.Name;PlatformIOConfigPresent=(Test-Path -LiteralPath $config -PathType Leaf);ReleaseManifest=$releaseMeta}
    if (!(Test-Path -LiteralPath $config -PathType Leaf)) { $notes.Add("$($pair.Name): platformio.ini missing; no replacement generated.") }
}
Write-Host "Source files: $($files.Count); exclusions: $($excluded.Count); credential review hits: $($findings.Count); dependency metadata records: $($dependencies.Count)"
if ($findings.Count) { $findings | Select-Object -First 30 Path,Line,Category | Format-Table -AutoSize | Out-Host }
if ($CheckOnly) { Write-Host 'CHECK ONLY COMPLETE - no archive or source changes. Review findings locally.'; return }
if ($findings.Count -and !$AllowSensitiveSource) { throw 'Potential embedded credentials found. No ZIP written. Review the listed locations locally. Use -AllowSensitiveSource only for a private exact-source archive after review; never share unreviewed secrets.' }
if ($IncludeBuildArtifacts -and !$AllowSensitiveSource) { throw 'Firmware binaries may contain embedded secrets. -IncludeBuildArtifacts requires -AllowSensitiveSource after local review.' }
if (!$files.Count) { throw 'No files selected.' }
Say '5/6 - Write unique ZIP outside all source roots'
[void][IO.Directory]::CreateDirectory($out)
$stamp=(Get-Date -Format 'yyyyMMdd-HHmmss')+'-'+[Guid]::NewGuid().ToString('N').Substring(0,8)
$zipPath=Join-Path $out "ESG_Firmware_Full_Source_$stamp.zip"; $partial="$zipPath.partial"
try {
    $archive=[IO.Compression.ZipFile]::Open($partial,[IO.Compression.ZipArchiveMode]::Create)
    try {
        foreach ($dir in $dirs) { [void]$archive.CreateEntry("$dir/") }
        $index=0
        foreach ($file in $files) {
            $index++; Write-Progress -Activity 'Firmware export' -Status "$index / $($files.Count): $($file.Path)" -PercentComplete (100*$index/$files.Count)
            Assert-NoReparse $file.FullName
            [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive,$file.FullName,$file.Path,[IO.Compression.CompressionLevel]::Optimal)
            $manifest.Add([pscustomobject]@{Path=$file.Path;SizeBytes=$file.Length;SHA256=$file.Hash})
        }
        Add-Text $archive 'export_metadata/FILE_MANIFEST.json' (Json-Array $manifest)
        Add-Text $archive 'export_metadata/EXCLUDED_ITEMS.json' (Json-Array $excluded)
        Add-Text $archive 'export_metadata/PROJECT_TREE.txt' ($tree -join "`r`n")
        Add-Text $archive 'export_metadata/SECRET_REVIEW.json' (Json-Array $findings)
        Add-Text $archive 'export_metadata/DEPENDENCY_INVENTORY.json' (Json-Array $dependencies)
        Add-Text $archive 'export_metadata/INCLUDE_INVENTORY.json' (Json-Array $includes)
        Add-Text $archive 'export_metadata/FIRMWARE_VERSION_SYMBOLS.json' (Json-Array $versions)
        Add-Text $archive 'export_metadata/PROJECT_CHECKS.json' (ConvertTo-Json -InputObject @($checks) -Depth 10)
        Add-Text $archive 'export_metadata/TOOL_AVAILABILITY.json' (ConvertTo-Json -InputObject @($toolsFound) -Depth 5)
        Add-Text $archive 'export_metadata/EXPORT_INFO.json' (ConvertTo-Json -InputObject @{ExporterVersion='1.0';CreatedUtc=[DateTime]::UtcNow.ToString('o');PowerShell=$PSVersionTable.PSVersion.ToString();SourceCount=$files.Count;ExclusionCount=$excluded.Count;SensitiveSourceOverride=[bool]$AllowSensitiveSource;BuildArtifactsRequested=[bool]$IncludeBuildArtifacts;Notes=@($notes.ToArray());Limitations=@('Installed dependency metadata is not a resolved build graph or lockfile.','No tool commands, builds, downloads, device reads or flashing were performed.','Secret scan is heuristic; binary files and document internals are not scanned.','Source files are copied verbatim; archive is not encrypted. Review locally before sharing.','Excluded directory contents are not enumerated.')} -Depth 10)
    } finally { $archive.Dispose(); Write-Progress -Activity 'Firmware export' -Completed }
    Say '6/6 - Independently reopen ZIP and verify source entries'
    $archive=[IO.Compression.ZipFile]::OpenRead($partial)
    try {
        $actual=@($archive.Entries | Where-Object { $_.FullName -notlike 'export_metadata/*' -and !$_.FullName.EndsWith('/') })
        if ($actual.Count -ne $manifest.Count) { throw 'Archived source entry count mismatch.' }
        $archiveSeen=@{}
        foreach ($entry in $actual) { if ($archiveSeen.ContainsKey($entry.FullName)) { throw "Duplicate ZIP entry: $($entry.FullName)" }; $archiveSeen[$entry.FullName]=$true }
        foreach ($record in $manifest) { $entry=$archive.GetEntry($record.Path); if ($null -eq $entry -or $entry.Length -ne $record.SizeBytes -or (Entry-Hash $entry) -ne $record.SHA256) { throw "Archive verification failed: $($record.Path)" } }
        foreach ($entry in $archive.Entries) { if ($entry.FullName.StartsWith('export_metadata/')) { [void](Entry-Hash $entry) } }
    } finally { $archive.Dispose() }
    Assert-Originals
    [IO.File]::Move($partial,$zipPath)
    Write-Host "SUCCESS: $zipPath" -ForegroundColor Green
    Write-Host "Verified source files: $($manifest.Count); excluded entries: $($excluded.Count)"
    Write-Host "ZIP SHA256: $((Get-FileHash -LiteralPath $zipPath -Algorithm SHA256).Hash)"
    Write-Warning 'This ZIP is not encrypted. Review source, docs and binaries for secrets before sharing. No project files were written by this exporter.'
} catch { if (Test-Path -LiteralPath $partial -PathType Leaf) { Remove-Item -LiteralPath $partial -Force }; throw }
