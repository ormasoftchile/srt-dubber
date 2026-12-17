<#
.SYNOPSIS
    Downloads the Vosk speech runtime and an English model for srt-dubber's Speak features
    (`--extract-takes`) into %LOCALAPPDATA%\srt-dubber.

.DESCRIPTION
    Vosk (https://alphacephei.com/vosk, Apache-2.0) is not bundled with srt-dubber. This script installs:
      %LOCALAPPDATA%\srt-dubber\vosk\      libvosk.dll and its runtime DLLs (Vosk 0.3.45, checksum verified)
      %LOCALAPPDATA%\srt-dubber\models\     the speech model

    The runtime archive contains GPL-3.0-with-runtime-exception MinGW DLLs; their licences and the matching
    source locations are listed in the archive and at
    https://github.com/alphacep/vosk-api/tree/v0.3.45 .

.PARAMETER Model
    Model name from https://alphacephei.com/vosk/models. The small English model (~40 MB) is the default.
#>
param(
    [string]$Model = "vosk-model-small-en-us-0.15",
    [string]$InstallRoot = (Join-Path $env:LOCALAPPDATA "srt-dubber")
)

$ErrorActionPreference = "Stop"
$runtimeUrl = "https://github.com/alphacep/vosk-api/releases/download/v0.3.45/vosk-win64-0.3.45.zip"
$runtimeSha256 = "f1dcc9cca460630f81ea8f71794f69c80bed6556d2a4e6237b5785e1d2dff34b"

$voskDir = Join-Path $InstallRoot "vosk"
$modelsDir = Join-Path $InstallRoot "models"
$tmp = Join-Path ([IO.Path]::GetTempPath()) ("srt-dubber-vosk-" + [guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Force $voskDir, $modelsDir, $tmp | Out-Null

try {
    if (Test-Path (Join-Path $voskDir "libvosk.dll")) {
        Write-Host "Vosk runtime already installed: $voskDir" -ForegroundColor Green
    } else {
        $zip = Join-Path $tmp "vosk.zip"
        Write-Host "Downloading the Vosk runtime..."
        Invoke-WebRequest -Uri $runtimeUrl -OutFile $zip -UseBasicParsing
        $actual = (Get-FileHash $zip -Algorithm SHA256).Hash.ToLowerInvariant()
        if ($actual -ne $runtimeSha256) { throw "Vosk runtime checksum mismatch (got $actual)." }
        Expand-Archive $zip -DestinationPath (Join-Path $tmp "runtime") -Force
        $src = Get-ChildItem (Join-Path $tmp "runtime") -Recurse -Filter libvosk.dll | Select-Object -First 1
        if (-not $src) { throw "libvosk.dll was not found in the runtime archive." }
        Copy-Item (Join-Path $src.Directory.FullName "*") $voskDir -Force
        Write-Host "Installed the Vosk runtime to $voskDir" -ForegroundColor Green
    }

    $modelDest = Join-Path $modelsDir $Model
    if (Test-Path $modelDest) {
        Write-Host "Model already installed: $modelDest" -ForegroundColor Green
    } else {
        $zip = Join-Path $tmp "model.zip"
        Write-Host "Downloading $Model..."
        Invoke-WebRequest -Uri "https://alphacephei.com/vosk/models/$Model.zip" -OutFile $zip -UseBasicParsing
        Expand-Archive $zip -DestinationPath $modelsDir -Force
        if (-not (Test-Path $modelDest)) { throw "The model archive did not contain a '$Model' folder." }
        Write-Host "Installed the model to $modelDest" -ForegroundColor Green
    }
} finally {
    Remove-Item $tmp -Recurse -Force -ErrorAction SilentlyContinue
}
