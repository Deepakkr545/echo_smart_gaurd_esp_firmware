<#
.SYNOPSIS
  Builds, signs and publishes firmware so that the app can install it over Wi-Fi.

.DESCRIPTION
  One command for a release:
    1. builds the Sensor and/or Buzzer with PlatformIO,
    2. signs each image and its manifest (tools/make_release.py),
    3. creates the GitHub release <unit>-v<version> with the signed .bin,
    4. publishes manifest.json, after which the app offers the update.

  Everything goes to the PUBLIC repo Deepakkr545/esg-firmware-releases, which
  holds only signed images and manifests. The firmware source stays private.

  Needs: PlatformIO (pio), Python, openssl (comes with Git for Windows) and the
  GitHub CLI signed in once (gh auth login). The private keys stay outside the
  repository: pass them, or set ESG_SENSOR_KEY and ESG_BUZZER_KEY once.

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File tools\release.ps1 -New "Mode sync between units" -Fix "Restart diagnostics"

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File tools\release.ps1 -Units buzzer -BuzzerKey D:\private\buzzer-ota.pem
#>
param(
  [ValidateSet('sensor', 'buzzer')] [string[]] $Units = @('sensor', 'buzzer'),
  [string] $SensorKey = $env:ESG_SENSOR_KEY,
  [string] $BuzzerKey = $env:ESG_BUZZER_KEY,
  [string[]] $New = @(),
  [string[]] $Fix = @(),
  [string] $Repo = 'Deepakkr545/esg-firmware-releases',
  [switch] $SkipBuild
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$folders = @{ sensor = 'ESG_Sensor_Unit'; buzzer = 'ESG_Buzzer_Unit' }
$keys = @{ sensor = $SensorKey; buzzer = $BuzzerKey }

function Stop-Release([string] $text) { Write-Host "Stopped: $text" -ForegroundColor Red; exit 1 }
function Run([string] $what, [scriptblock] $step) {
  Write-Host "`n== $what" -ForegroundColor Cyan
  & $step
  if ($LASTEXITCODE -and $LASTEXITCODE -ne 0) { Stop-Release "$what failed (exit $LASTEXITCODE)" }
}

# ---- Checks before anything is built or uploaded ----------------------------
foreach ($tool in 'pio', 'python', 'openssl', 'gh', 'git') {
  if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) { Stop-Release "'$tool' is not installed or not in PATH" }
}
gh auth status *> $null
if ($LASTEXITCODE -ne 0) { Stop-Release "sign in to GitHub first: gh auth login" }

$header = Get-Content (Join-Path $root 'shared\EsgShared\src\esg_version.h') -Raw
if ($header -notmatch '#define FIRMWARE_VERSION "([0-9]+\.[0-9]+\.[0-9]+)"') { Stop-Release 'FIRMWARE_VERSION not found' }
$version = $Matches[1]

foreach ($unit in $Units) {
  if (-not $keys[$unit] -or -not (Test-Path $keys[$unit])) {
    Stop-Release "no signing key for the $unit. Pass -$((Get-Culture).TextInfo.ToTitleCase($unit))Key or set ESG_$($unit.ToUpper())_KEY"
  }
  gh release view "$unit-v$version" --repo $Repo *> $null
  if ($LASTEXITCODE -eq 0) { Stop-Release "$unit-v$version is already published. Raise FIRMWARE_VERSION in esg_version.h first" }
}

# The public release repo: created on first use, with a note that it holds no source.
gh repo view $Repo *> $null
if ($LASTEXITCODE -ne 0) {
  Run "Creating public release repo $Repo" { gh repo create $Repo --public --description 'Signed Echo Smart Guard firmware images and update manifests. No source code.' --add-readme }
}

Write-Host "Releasing firmware $version for: $($Units -join ', ')" -ForegroundColor Green
$work = Join-Path $env:TEMP "esg-release-$version-$(Get-Date -Format yyyyMMddHHmmss)"
New-Item -ItemType Directory -Path $work | Out-Null

# ---- Build and sign ---------------------------------------------------------
foreach ($unit in $Units) {
  $folder = $folders[$unit]
  if (-not $SkipBuild) { Run "Building $folder" { pio run -d (Join-Path $root $folder) -e nodemcuv2 } }
  $out = Join-Path $work $unit
  $arguments = @((Join-Path $root 'tools\make_release.py'), $unit, '--key', $keys[$unit], '--out', $out)
  foreach ($t in $New) { $arguments += @('--new', $t) }
  foreach ($t in $Fix) { $arguments += @('--fix', $t) }
  Run "Signing $unit $version" { python @arguments }
}

# ---- Publish: images first, manifests last ----------------------------------
# The app reads the manifest; until it is pushed, nobody is offered a half-published release.
foreach ($unit in $Units) {
  $bin = Join-Path $work "$unit\$($folders[$unit]).bin"
  $notes = (@($New | ForEach-Object { "New: $_" }) + @($Fix | ForEach-Object { "Fix: $_" })) -join "`n"
  if (-not $notes) { $notes = "Echo Smart Guard $unit firmware $version" }
  Run "Uploading $unit-v$version" { gh release create "$unit-v$version" $bin --repo $Repo --title "$((Get-Culture).TextInfo.ToTitleCase($unit)) $version" --notes $notes }
}

$clone = Join-Path $work 'repo'
Run "Fetching $Repo" { gh repo clone $Repo $clone -- --depth 1 }
foreach ($unit in $Units) {
  $target = Join-Path $clone $folders[$unit]
  New-Item -ItemType Directory -Force -Path $target | Out-Null
  Copy-Item (Join-Path $work "$unit\manifest.json") (Join-Path $target 'manifest.json') -Force
}
Push-Location $clone
try {
  Run 'Publishing manifests' {
    git add -A
    git commit -m "Firmware $version for $($Units -join ' and ')"
    git push
  }
} finally { Pop-Location }

Write-Host "`nDone. The app offers $version within a minute after it is opened (GitHub may cache the manifest for up to 5 minutes)." -ForegroundColor Green
Write-Host "Signed files kept in $work"
