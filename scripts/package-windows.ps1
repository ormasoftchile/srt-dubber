[CmdletBinding()]
param(
    [ValidateSet("Release", "Debug")]
    [string]$Configuration = "Release",

    [switch]$SkipBuild,

    [switch]$SkipSign,

    [string]$CertificateThumbprint,

    [string]$TimestampUrl = "http://timestamp.digicert.com"
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest

$repoRoot = Split-Path -Parent $PSScriptRoot
$buildDir = Join-Path $repoRoot "build"
$installerSource = Join-Path $repoRoot "installer\Product.wxs"

function Find-SignTool {
    $command = Get-Command signtool -ErrorAction SilentlyContinue
    if ($command) {
        return $command.Source
    }

    $sdkRoot = Join-Path ${env:ProgramFiles(x86)} "Windows Kits\10\bin"
    if (Test-Path $sdkRoot) {
        $found = Get-ChildItem "$sdkRoot\*\x64\signtool.exe" -ErrorAction SilentlyContinue |
            Sort-Object { [version]$_.Directory.Parent.Name } -Descending |
            Select-Object -First 1
        if ($found) {
            return $found.FullName
        }
    }

    throw "signtool.exe was not found. Install the Windows SDK or pass -SkipSign."
}

function Get-ProjectVersion {
    $cmakeLists = Get-Content (Join-Path $repoRoot "CMakeLists.txt") -Raw
    if ($cmakeLists -notmatch 'project\s*\(\s*srt-dubber\s+VERSION\s+([0-9]+\.[0-9]+\.[0-9]+)') {
        throw "Could not read the srt-dubber version from CMakeLists.txt."
    }

    return $Matches[1]
}

function Test-CodeSigningCert {
    param([Parameter(Mandatory)]$Certificate)

    $eku = $Certificate.Extensions | Where-Object { $_.Oid.Value -eq '2.5.29.37' }
    if (-not $eku) {
        # No EKU extension: usable for code signing (and accepted by signtool).
        return $true
    }
    foreach ($usage in $eku.EnhancedKeyUsages) {
        if ($usage.Value -eq '1.3.6.1.5.5.7.3.3') {
            return $true
        }
    }
    return $false
}

function Test-TrustedChain {
    param([Parameter(Mandatory)]$Certificate)

    $chain = New-Object System.Security.Cryptography.X509Certificates.X509Chain
    $chain.ChainPolicy.RevocationMode = 'NoCheck'
    if (-not $chain.Build($Certificate)) {
        return $false
    }
    return -not ($chain.ChainStatus | Where-Object { $_.Status -ne 'NoError' })
}

function Select-SigningCertificate {
    param([string]$Thumbprint)

    $candidates = @(
        Get-ChildItem Cert:\CurrentUser\My, Cert:\LocalMachine\My -ErrorAction SilentlyContinue |
            Where-Object { $_.HasPrivateKey -and $_.NotAfter -gt (Get-Date) -and (Test-CodeSigningCert $_) }
    )

    if (-not [string]::IsNullOrWhiteSpace($Thumbprint)) {
        $wanted = ($Thumbprint -replace '\s', '').ToUpperInvariant()
        $match = $candidates | Where-Object { $_.Thumbprint -eq $wanted }
        if (-not $match) {
            throw "No code-signing certificate with thumbprint $wanted was found in the personal stores."
        }
        return $match
    }

    if (-not $candidates) {
        throw "No code-signing certificate was found in Cert:\CurrentUser\My or Cert:\LocalMachine\My. Pass -CertificateThumbprint or -SkipSign."
    }

    # Never rely on signtool's /a auto-selection: when several certificates
    # qualify (leftover self-signed test certificates do), it can silently
    # pick the wrong one. Only certificates with a trusted chain qualify.
    $trusted = @($candidates | Where-Object { Test-TrustedChain $_ })

    if ($trusted.Count -eq 1) {
        return $trusted[0]
    }

    $pool = if ($trusted.Count -gt 1) { $trusted } else { $candidates }
    $list = ($pool | ForEach-Object { "  $($_.Thumbprint)  $($_.Subject)" }) -join "`n"
    if ($trusted.Count -gt 1) {
        throw "Several code-signing certificates with trusted chains are available. Pass -CertificateThumbprint to choose one:`n$list"
    }
    throw "No code-signing certificate with a trusted chain was found (self-signed certificates cannot verify). Candidates:`n$list"
}

function Invoke-SignAndVerify {
    param(
        [Parameter(Mandatory)]
        [string]$FilePath,

        [Parameter(Mandatory)]
        [string]$SignTool,

        [Parameter(Mandatory)]
        [string]$CertificateThumbprint
    )

    $normalizedThumbprint = ($CertificateThumbprint -replace '\s', '').ToUpperInvariant()
    $selector = @("/sha1", $normalizedThumbprint)

    Write-Host "Signing: $FilePath"
    $signArguments = @(
        "sign"
        "/v"
        "/fd", "SHA256"
        "/tr", $TimestampUrl
        "/td", "SHA256"
    ) + $selector + @($FilePath)
    & $SignTool @signArguments
    if ($LASTEXITCODE -ne 0) {
        throw "Signing failed for $FilePath with exit code $LASTEXITCODE."
    }

    # The file must actually be signed by the intended certificate.
    $signature = Get-AuthenticodeSignature -FilePath $FilePath
    if (-not $signature.SignerCertificate) {
        throw "No signature was found on $FilePath after signing."
    }
    if ($signature.SignerCertificate.Thumbprint.ToUpperInvariant() -ne $normalizedThumbprint) {
        throw ("$FilePath was signed by the wrong certificate: " +
               "$($signature.SignerCertificate.Subject) ($($signature.SignerCertificate.Thumbprint)). " +
               "Expected thumbprint $normalizedThumbprint.")
    }

    Write-Host "Verifying: $FilePath"
    & $SignTool verify /pa /v $FilePath
    if ($LASTEXITCODE -ne 0) {
        throw "Signature verification failed for $FilePath with exit code $LASTEXITCODE."
    }
}

Push-Location $repoRoot
try {
    if (-not $SkipBuild) {
        & (Join-Path $PSScriptRoot "build-windows.ps1") -Configuration $Configuration
        if ($LASTEXITCODE -ne 0) {
            throw "Windows build failed with exit code $LASTEXITCODE."
        }
    }

    $configurationDir = Join-Path $buildDir $Configuration
    $exePath = Join-Path $configurationDir "srt-dubber.exe"
    if (-not (Test-Path $exePath)) {
        throw "srt-dubber.exe was not found at $exePath. Build it first or omit -SkipBuild."
    }

    $productVersion = Get-ProjectVersion
    $msiPath = Join-Path $buildDir "srt-dubber-$productVersion-windows-x64.msi"

    $signTool = $null
    if (-not $SkipSign) {
        $signTool = Find-SignTool
        if ([string]::IsNullOrWhiteSpace($CertificateThumbprint)) {
            $certificate = Get-ChildItem -Path Cert:\CurrentUser\My -CodeSigningCert |
                Where-Object { $_.HasPrivateKey -and $_.Verify() } |
                Sort-Object NotAfter -Descending |
                Select-Object -First 1
            if (-not $certificate) {
                throw "No trusted code-signing certificate with a private key was found in Cert:\CurrentUser\My. Install one, specify -CertificateThumbprint, or pass -SkipSign for an unsigned MSI."
            }

            $CertificateThumbprint = $certificate.Thumbprint
        }

        Invoke-SignAndVerify -FilePath $exePath -SignTool $signTool -CertificateThumbprint $CertificateThumbprint
    }

    $wix = Get-Command wix -ErrorAction SilentlyContinue
    if (-not $wix) {
        throw "WiX CLI was not found. Install WiX 5 with: dotnet tool install --global wix --version 5.0.1"
    }

    # The installer ships the Vosk runtime staged next to the executable by
    # the build; check early so -SkipBuild mistakes produce a clear message.
    $staged = @(
        "srt-dubber.exe",
        "libvosk.dll",
        "libgcc_s_seh-1.dll",
        "libstdc++-6.dll",
        "libwinpthread-1.dll"
    )
    $missing = $staged | Where-Object { -not (Test-Path (Join-Path $configurationDir $_)) }
    if ($missing) {
        throw ("Files missing from ${configurationDir}: " + ($missing -join ", ") +
               ". Run the packaging script without -SkipBuild so the build stages them.")
    }

    Write-Host "Building MSI: $msiPath"
    $wixArguments = @(
        "build"
        $installerSource
        "-arch", "x64"
        "-d", "BuildDir=$configurationDir"
        "-d", "RepoRoot=$repoRoot"
        "-d", "ProductVersion=$productVersion"
        "-ext", "WixToolset.UI.wixext"
        "-pdbtype", "none"
        "-o", $msiPath
    )
    & $wix.Source @wixArguments
    if ($LASTEXITCODE -ne 0) {
        throw "WiX build failed with exit code $LASTEXITCODE."
    }

    if (-not $SkipSign) {
        Invoke-SignAndVerify -FilePath $msiPath -SignTool $signTool -CertificateThumbprint $CertificateThumbprint
    }

    Write-Host "Packaged: $msiPath"
    if ($SkipSign) {
        Write-Host "Signing was skipped."
    }
}
finally {
    Pop-Location
}