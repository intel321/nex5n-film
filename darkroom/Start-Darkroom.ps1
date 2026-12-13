<#
.SYNOPSIS
  Develop NEX-5N RAW files with M-Film's 68 film stocks: starts the darkroom (Linux, in Docker)
  and opens it in the browser.

.DESCRIPTION
  Builds the Docker image the first time (a few minutes), mounts the SD card read-only and the
  prints folder, and opens http://127.0.0.1:8765/. The page reads the card by itself: each
  folder on the card (100MSDCF, 101MSDCF ...) is one roll, split by day. Pick a roll and a film,
  then Develop.

  If Docker can't see the card (a card put in after Docker started can be invisible to it), the
  card's ARW files are copied to a cache folder first and the darkroom reads that.

.PARAMETER Card
  The SD card (E:\) or a folder that holds DCIM. Default: the first drive with a DCIM folder,
  removable drives first.
.PARAMETER Out
  Where the prints go. Default: Documents\M-Film Darkroom (a local folder, not OneDrive).
.PARAMETER Port
  The page's port on this computer. Default 8765.
.PARAMETER Rebuild
  Build the Docker image again (after changing the Dockerfile or docker_main.py).
.PARAMETER Stop
  Stop the darkroom.

.EXAMPLE
  .\Start-Darkroom.ps1
.EXAMPLE
  .\Start-Darkroom.ps1 -Card 'D:\NEX-5N archive\2026-12'
#>
[CmdletBinding()]
param(
    [string]$Card = '',
    [string]$Out = (Join-Path $env:USERPROFILE 'Documents\M-Film Darkroom'),
    [int]$Port = 8765,
    [switch]$Rebuild,
    [switch]$Stop
)

# Native commands are checked through $LASTEXITCODE: with 'Stop', Windows PowerShell 5.1 turns
# anything docker writes to stderr into a terminating error.
$ErrorActionPreference = 'Continue'
$Image = 'nex5n-darkroom:1'
$Name = 'nex5n-darkroom'
$Here = Split-Path -Parent $MyInvocation.MyCommand.Path
$Cache = Join-Path $env:LOCALAPPDATA 'nex5n-darkroom\card'

function Fail([string]$msg) {
    Write-Host ''
    Write-Host $msg -ForegroundColor Red
    exit 1
}

function Test-Docker {
    $v = & docker version --format '{{.Server.Version}}' 2>$null
    return ($LASTEXITCODE -eq 0 -and $v)
}

function Start-DockerDesktop {
    if (Test-Docker) { return }
    $exe = Join-Path $env:LOCALAPPDATA 'Programs\DockerDesktop\Docker Desktop.exe'
    if (-not (Test-Path $exe)) { $exe = Join-Path $env:ProgramFiles 'Docker\Docker\Docker Desktop.exe' }
    if (-not (Test-Path $exe)) { Fail 'Docker Desktop is not installed.' }
    Write-Host 'Starting Docker Desktop...'
    Start-Process $exe
    $deadline = (Get-Date).AddMinutes(3)
    while (-not (Test-Docker)) {
        if ((Get-Date) -gt $deadline) {
            Fail ("Docker's engine did not start in 3 minutes. If Docker Desktop says virtualization is missing, " +
                  "Windows needs the Virtual Machine Platform: in an admin terminal run 'wsl --install --no-distribution', then restart.")
        }
        Start-Sleep -Seconds 3
    }
}

function Find-Card {
    $found = foreach ($v in (Get-Volume | Where-Object { $_.DriveLetter })) {
        $root = '{0}:\' -f $v.DriveLetter
        if (Test-Path (Join-Path $root 'DCIM')) {
            [pscustomobject]@{ Root = $root; Removable = ($v.DriveType -eq 'Removable') }
        }
    }
    $pick = $found | Sort-Object { -not $_.Removable } | Select-Object -First 1
    if ($pick) { return $pick.Root }
    return ''
}

function ConvertTo-DockerPath([string]$path) {
    # E:\ -> E:/   C:\Users\x -> C:/Users/x
    $p = (Resolve-Path -LiteralPath $path).ProviderPath -replace '\\', '/'
    if ($p -match '^[A-Za-z]:$') { $p += '/' }
    return $p
}

function Start-Container([string]$cardDir, [switch]$Quiet) {
    & docker rm -f $Name 2>$null | Out-Null
    $dockerArgs = @('run', '--rm', '-d', '--name', $Name,
                    '-p', "127.0.0.1:${Port}:8765",
                    '--mount', ('type=bind,source={0},target=/out' -f (ConvertTo-DockerPath $Out)))
    if ($cardDir) {
        $dockerArgs += @('--mount', ('type=bind,source={0},target=/card,readonly' -f (ConvertTo-DockerPath $cardDir)))
    }
    $dockerArgs += $Image
    # -Quiet: a first try that may fail on the card; the caller then falls back to a copy
    if ($Quiet) { & docker @dockerArgs 2>$null | Out-Null } else { & docker @dockerArgs | Out-Null }
    return ($LASTEXITCODE -eq 0)
}

function Test-CardInContainer {
    $r = & docker exec $Name sh -c 'ls -A /card 2>/dev/null | head -1'
    return [bool]$r
}

function Copy-CardToCache([string]$cardDir) {
    $src = Join-Path $cardDir 'DCIM'
    if (-not (Test-Path $src)) { $src = $cardDir }
    Write-Host "Copying the card's RAW files to $Cache ..."
    New-Item -ItemType Directory -Force -Path (Join-Path $Cache 'DCIM') | Out-Null
    # /MIR keeps the cache the same as the card (the cache only: the card is only read)
    & robocopy $src (Join-Path $Cache 'DCIM') '*.ARW' /MIR /R:1 /W:1 /NFL /NDL /NJH /NJS /NP | Out-Null
    if ($LASTEXITCODE -ge 8) { Fail "Copying from $src failed (robocopy code $LASTEXITCODE)." }
    return $Cache
}

# ---------------------------------------------------------------- stop

if ($Stop) {
    if (Test-Docker) { & docker rm -f $Name 2>$null | Out-Null }
    Write-Host 'Darkroom stopped.'
    exit 0
}

# ---------------------------------------------------------------- start

Start-DockerDesktop

& docker image inspect $Image 2>$null | Out-Null
if ($Rebuild -or $LASTEXITCODE -ne 0) {
    Write-Host 'Building the darkroom image (the first time takes a few minutes)...'
    & docker build -t $Image $Here
    if ($LASTEXITCODE -ne 0) { Fail 'The image did not build: see the messages above.' }
}

New-Item -ItemType Directory -Force -Path $Out | Out-Null
if (-not $Card) { $Card = Find-Card }
if ($Card -and -not (Test-Path -LiteralPath $Card)) { Fail "No such card or folder: $Card" }

# Docker Desktop can't mount a drive that appeared after it started: then 'docker run' fails
# ("bind source path does not exist"), or the container starts with an empty /card. Either way,
# copy the card's RAW files to a cache folder and mount that.
$started = Start-Container $Card -Quiet:([bool]$Card)
if ($Card -and (-not $started -or -not (Test-CardInContainer))) {
    Write-Host 'Docker cannot see the card directly (normal for a card put in after Docker started).'
    $Card = Copy-CardToCache $Card
    $started = Start-Container $Card
}
if (-not $started) { Fail 'The darkroom did not start: see the messages above.' }

# wait for the page, then open it
$url = "http://127.0.0.1:$Port/"
$deadline = (Get-Date).AddSeconds(30)
do {
    Start-Sleep -Milliseconds 500
    try { $ok = (Invoke-WebRequest -UseBasicParsing -Uri ($url + 'api/state') -TimeoutSec 2).StatusCode -eq 200 } catch { $ok = $false }
} until ($ok -or (Get-Date) -gt $deadline)
if (-not $ok) {
    & docker logs $Name
    Fail 'The darkroom started but its page did not answer: see the log above.'
}

Write-Host ''
Write-Host "M-Film darkroom: $url" -ForegroundColor Green
if ($Card) { Write-Host "  card:   $Card  (in the page: /card)" } else { Write-Host '  card:   none found; put the card in and run this again, or use -Card <folder>' }
Write-Host "  prints: $Out  (in the page: /out)"
Write-Host "  stop:   $($MyInvocation.MyCommand.Path) -Stop"
Start-Process $url
