# Makes the shared code visible to the Arduino IDE. Run once on each computer.
# It creates a link in your Arduino libraries folder; nothing is copied.
[CmdletBinding()]
param([string]$Sketchbook = (Join-Path ([Environment]::GetFolderPath('MyDocuments')) 'Arduino'))
$ErrorActionPreference = 'Stop'
$source = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..\shared\EsgShared')).ProviderPath
$libraries = Join-Path $Sketchbook 'libraries'
$link = Join-Path $libraries 'EsgShared'
[void][IO.Directory]::CreateDirectory($libraries)
if (Test-Path -LiteralPath $link) {
    $item = Get-Item -LiteralPath $link -Force
    if (!($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) { throw "$link already exists and is not a link. Move it away first." }
    [IO.Directory]::Delete($link) # removes the link only
}
New-Item -ItemType Junction -Path $link -Target $source | Out-Null
Write-Host "Done. Restart the Arduino IDE. EsgShared now points to $source"
