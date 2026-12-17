<#
.SYNOPSIS
    Downloads the Vosk runtime library (libvosk) for srt-dubber --align and
    installs it into %LOCALAPPDATA%\srt-dubber\vosk.

    Normally not needed: a regular build fetches the runtime and stages it
    next to the srt-dubber executable. Use this when the build tree was moved
    or when running a packaged binary without the library.

.PARAMETER Version
    Vosk release to fetch. The macOS zip only exists up to 0.3.42.
#>
param(
    [string]$Version = "0.3.45",
    [string]$InstallDir = "$env:LOCALAPPDATA\srt-dubber\vosk"
)

$ErrorActionPreference = "Stop"

New-Item -ItemType Directory -Force -Path $InstallDir | Out-Null

$zipName = "vosk-win64-$Version.zip"
$zip = Join-Path $env:TEMP $zipName
$url = "https://github.com/alphacep/vosk-api/releases/download/v$Version/$zipName"

Write-Host "Downloading $url ..." -ForegroundColor Cyan
Invoke-WebRequest -Uri $url -OutFile $zip

Write-Host "Extracting to $InstallDir ..." -ForegroundColor Cyan
Expand-Archive -Path $zip -DestinationPath $InstallDir -Force
Remove-Item $zip -Force

Write-Host "Installed Vosk runtime: $InstallDir" -ForegroundColor Green
