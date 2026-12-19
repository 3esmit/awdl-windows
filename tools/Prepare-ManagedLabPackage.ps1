# Test-sign the managed MT7925 package in a fresh local folder.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string] $UnsignedBuild,
    [Parameter(Mandatory)][ValidatePattern('\A[0-9a-fA-F]{64}\z')][string] $UnsignedDriverHash,
    [Parameter(Mandatory)][ValidatePattern('\A[A-Za-z]:\\')][string] $Output,
    [Parameter(Mandatory)][string] $SignTool
)

$ErrorActionPreference = 'Stop'

function Get-SigningTool([string] $Path, [string] $Name) {
    $tool = Get-Item -LiteralPath $Path
    $signature = Get-AuthenticodeSignature -LiteralPath $tool.FullName
    if ($tool.Name -ne $Name -or $signature.Status -ne 'Valid' -or
        $signature.SignerCertificate.Subject -notmatch '(?:^|, )O=Microsoft Corporation(?:,|$)') {
        throw "Expected a Microsoft-signed $Name."
    }
    $tool.FullName
}

function Invoke-SigningTool([string] $Tool, [string[]] $Arguments) {
    & $Tool @Arguments | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "$(Split-Path -Leaf $Tool) returned $LASTEXITCODE." }
}

function Assert-UnsignedBuild([string] $Sys, [string] $Inf, [string] $Report) {
    $metadata = Get-Content -LiteralPath $Report -Raw | ConvertFrom-Json
    if ($metadata.stage -ne 'linked_unsigned_not_installed' -or $metadata.architecture -ne 'AMD64' -or
        !$metadata.station.experimental_inf -or $metadata.sha256 -ne $UnsignedDriverHash -or
        (Get-FileHash -LiteralPath $Sys -Algorithm SHA256).Hash -ne $UnsignedDriverHash -or
        (Get-AuthenticodeSignature -LiteralPath $Sys).Status -ne 'NotSigned') {
        throw 'The unsigned SYS does not match the managed driver build and expected SHA-256.'
    }
    $expectedInf = '1D72ED8B8B18198B8FFA49624E721675CAF58A6A3272264C6B0ECF79CA0CEC34'
    if ((Get-FileHash -LiteralPath $Inf -Algorithm SHA256).Hash -ne $expectedInf) {
        throw 'The INF does not match the managed package accepted by Driver.ps1.'
    }
    if ($metadata.sdk -notmatch '\A[0-9]+(?:\.[0-9]+){3}\z') { throw 'Invalid WDK version in the build report.' }
    return $metadata.sdk
}

function Assert-Signer([string] $Path, [string] $Thumbprint) {
    $signature = Get-AuthenticodeSignature -LiteralPath $Path
    if ($signature.Status -in 'HashMismatch','NotSigned' -or $signature.SignerCertificate.Thumbprint -ne $Thumbprint) {
        throw "Expected the new test signature on $(Split-Path -Leaf $Path)."
    }
}

$build = (Get-Item -LiteralPath $UnsignedBuild).FullName
$base = 'mt7925_wificx'
$sys = Join-Path $build "$base.sys"
$inf = Join-Path $build "$base.inf"
$report = Join-Path $build 'build-report.json'
$sdkVersion = Assert-UnsignedBuild $sys $inf $report
$sign = Get-SigningTool $SignTool 'signtool.exe'
# Use the catalog generator in the installed WDK. This SDK tool can have
# an internal Microsoft signing chain outside Windows' public roots.
$kits = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Windows Kits\10'
$catalogTool = (Get-Item -LiteralPath "$kits\bin\$sdkVersion\x86\Inf2Cat.exe").FullName
$destination = [IO.Path]::GetFullPath($Output)
$parent = Get-Item -LiteralPath ([IO.Path]::GetDirectoryName($destination))
if (!(Test-Path -LiteralPath $parent.FullName -PathType Container) -or
    $parent.Attributes.HasFlag([IO.FileAttributes]::ReparsePoint) -or (Test-Path -LiteralPath $destination)) {
    throw 'Choose a new output directory under an existing local directory.'
}
if ($destination -notmatch '\A[A-Za-z]:\\' -or
    [IO.DriveInfo]::new([IO.Path]::GetPathRoot($destination)).DriveType -ne 'Fixed') {
    throw 'Choose an output directory on a local fixed drive.'
}

$token = [guid]::NewGuid().ToString('N')
$staging = Join-Path $parent.FullName ".mt7925-$token"
$package = Join-Path $staging 'package'
$cer = Join-Path $staging 'lab-signer.cer'
$manifest = Join-Path $staging 'signing-report.json'
$buildCopy = Join-Path $staging 'build-report.json'
$signer = $null
try {
    $null = New-Item -ItemType Directory -Path $staging
    $null = New-Item -ItemType Directory -Path $package
    $stagedSys = Join-Path $package "$base.sys"
    $stagedInf = Join-Path $package "$base.inf"
    $cat = Join-Path $package "$base.cat"
    [IO.File]::Copy($sys, $stagedSys)
    [IO.File]::Copy($inf, $stagedInf)
    [IO.File]::Copy($report, $buildCopy)
    if ((Assert-UnsignedBuild $stagedSys $stagedInf $buildCopy) -ne $sdkVersion) {
        throw 'The WDK version changed while staging the package.'
    }
    foreach ($license in 'LICENSE','LICENCE.mediatek') {
        [IO.File]::Copy((Join-Path $build $license),(Join-Path $staging $license))
    }

    $cert = New-SelfSignedCertificate -Type CodeSigningCert -Subject "CN=MT7925 Windows Lab $token" `
        -CertStoreLocation 'Cert:\CurrentUser\My' -KeyAlgorithm RSA -KeyLength 2048 -HashAlgorithm SHA256 `
        -KeyExportPolicy NonExportable -NotAfter (Get-Date).AddDays(7)
    $signer = $cert.Thumbprint
    try {
        $null = Export-Certificate -Cert $cert -FilePath $cer
        Invoke-SigningTool $sign @('sign','/s','My','/sha1',$signer,'/fd','SHA256',$stagedSys)
        Invoke-SigningTool $catalogTool @("/driver:$package",'/os:10_GE_X64')
        Invoke-SigningTool $sign @('sign','/s','My','/sha1',$signer,'/fd','SHA256',$cat)
        Assert-Signer $stagedSys $signer
        Assert-Signer $cat $signer
        Add-Type -AssemblyName System.Security
        $cms = [Security.Cryptography.Pkcs.SignedCms]::new()
        $cms.Decode([IO.File]::ReadAllBytes($cat))
        $cms.CheckSignature($true)
        if ($cms.SignerInfos.Count -ne 1 -or $cms.SignerInfos[0].Certificate.Thumbprint -ne $signer) {
            throw 'The catalog signature does not match the exported lab certificate.'
        }
    } finally {
        $certPath = "Cert:\CurrentUser\My\$signer"
        Remove-Item -Path $certPath -DeleteKey
        if (Test-Path -LiteralPath $certPath) { throw 'The temporary personal signer was not removed.' }
    }

    $hashes = [ordered]@{}
    foreach ($ext in 'inf','sys','cat') {
        $hashes["$base.$ext"] = (Get-FileHash -LiteralPath (Join-Path $package "$base.$ext") -Algorithm SHA256).Hash
    }
    [pscustomobject]@{
        Stage='test_signed_not_trusted_or_installed'
        SignerThumbprint=$signer; SignerExpiresUtc=$cert.NotAfter.ToUniversalTime().ToString('o')
        UnsignedDriverHash=$UnsignedDriverHash; Package='package'; Files=$hashes
    } | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $manifest -Encoding UTF8
    [IO.Directory]::Move($staging, $destination)
    [pscustomobject]@{
        Directory=$destination; SignerThumbprint=$signer; DriverHash=$hashes["$base.sys"]
    }
} finally {
    if ([IO.Directory]::Exists($staging)) {
        foreach ($file in $cer,$manifest,$buildCopy,(Join-Path $staging 'LICENSE'),(Join-Path $staging 'LICENCE.mediatek')) {
            [IO.File]::Delete($file)
        }
        if ([IO.Directory]::Exists($package)) {
            foreach ($ext in 'inf','sys','cat') { [IO.File]::Delete((Join-Path $package "$base.$ext")) }
            [IO.Directory]::Delete($package)
        }
        [IO.Directory]::Delete($staging)
    }
}
