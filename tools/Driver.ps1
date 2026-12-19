# Explicit operations for one MT7925 card. See docs/driver.md first.
[CmdletBinding()]
param(
    [ValidateSet('Check','Preflight','Install','Restore')][string]$Action = 'Check',
    [ValidateSet('Dedicated','Managed')][string]$PackageKind = 'Dedicated',
    [string]$Package,
    [string]$SignerThumbprint,
    [string]$SignTool,
    [string]$DevCon
)
$ErrorActionPreference = 'Stop'
$subsystem = 'PCI\VEN_14C3&DEV_7925&SUBSYS_60001A3B'
$hardware = "$subsystem&REV_00"
$native = Join-Path ([Environment]::SystemDirectory) 'pnputil.exe'

function Get-PackageProfile($Kind) {
    if ($Kind -eq 'Managed') {
        return [pscustomobject]@{ Driver='mt7925_wificx'; Class='Net'; InfSize=1596
            Digest='1D72ED8B8B18198B8FFA49624E721675CAF58A6A3272264C6B0ECF79CA0CEC34'
            Recovery='AWDL-MT7925-Managed-Recovery' }
    }
    [pscustomobject]@{ Driver='mt7925_bringup'; Class='System'; InfSize=1160
        Digest='88C4519F5BBB3AF683AE0E198A0E013DB7831755473581CEFFD85D125103564C'
        Recovery='AWDL-MT7925-Recovery' }
}

function Get-Card {
    # DevCon can update every matching device. Restoration matches the subsystem without REV_00.
    $cards = @(Get-PnpDevice -PresentOnly | Where-Object { $_.InstanceId -like "$subsystem&*" })
    if ($cards.Count -ne 1 -or $cards[0].InstanceId -notlike "$hardware\*") {
        throw "Expected one $hardware adapter and no other cards with this subsystem."
    }
    $id = $cards[0].InstanceId
    $info = @{}
    $keys = 'DEVPKEY_Device_DriverInfPath','DEVPKEY_Device_Service','DEVPKEY_Device_ProblemCode'
    Get-PnpDeviceProperty -InstanceId $id -KeyName $keys | ForEach-Object { $info[$_.KeyName] = $_.Data }
    [pscustomobject]@{ Id = $id; Class = $cards[0].Class; Driver = $info.DEVPKEY_Device_Service
        Inf = $info.DEVPKEY_Device_DriverInfPath; Problem = $info.DEVPKEY_Device_ProblemCode }
}

function Assert-Idle($Id) {
    if ((Get-Card).Id -ne $Id) { throw 'The target changed.' }
    if ((Get-Process -Name winawdl_mt7925,awdld -ErrorAction SilentlyContinue) -or
        (Get-NetAdapter -IncludeHidden | Where-Object Name -eq 'awdl0')) {
        throw 'Stop the radio and wait for AWDL cleanup first.'
    }
}

function Test-Ready($Card, $Id, $Driver, $Class, $Inf) {
    return $Card.Id -eq $Id -and $Card.Driver -eq $Driver -and $Card.Class -eq $Class -and
        $Card.Problem -eq 0 -and $Card.Inf -eq $Inf -and
        (Get-CimInstance Win32_SystemDriver -Filter "Name='$Driver'").Started
}

function Wait-Ready($Id, $Driver, $Class, $Inf) {
    for ($i = 0; $i -lt 16; $i++) {
        # The card briefly disappears during a successful driver change.
        try { if (Test-Ready (Get-Card) $Id $Driver $Class $Inf) { return $true } } catch { }
        Start-Sleep -Milliseconds 750
    }
    return $false
}

function Get-InstalledInf([string]$PublishedInf) {
    if ($PublishedInf -notmatch '\Aoem[0-9]+\.inf\z') { throw 'Expected a published driver INF name.' }
    if (!('AwdlWindows.DriverStore' -as [type])) {
        Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Text;

namespace AwdlWindows
{
    public static class DriverStore
    {
        [DllImport("setupapi.dll", CharSet = CharSet.Unicode, ExactSpelling = true, SetLastError = true)]
        [return: MarshalAs(UnmanagedType.Bool)]
        public static extern bool SetupGetInfDriverStoreLocationW(
            string inf, IntPtr platform, IntPtr locale, StringBuilder path, uint capacity, IntPtr requiredSize);
    }
}
'@
    }
    # Use Windows' published INF mapping so two versions with the same
    # original file name cannot be confused.
    $buffer = [Text.StringBuilder]::new(260)
    if (![AwdlWindows.DriverStore]::SetupGetInfDriverStoreLocationW($PublishedInf,[IntPtr]::Zero,
        [IntPtr]::Zero,$buffer,[uint32]$buffer.Capacity,[IntPtr]::Zero)) {
        throw "Windows could not locate the active package (error $([Runtime.InteropServices.Marshal]::GetLastWin32Error())."
    }
    $buffer.ToString()
}

function Get-StagedInf($TestPackage) {
    # Published INF names vary by machine. Never remove a package by name alone.
    $matchesFound = @(Get-ChildItem -Path "$env:SystemRoot\INF\oem*.inf" -File | Where-Object {
        $_.Name -match '^oem[0-9]+\.inf$' -and $_.Length -eq $TestPackage.InfSize -and
        (Get-FileHash -LiteralPath $_.FullName).Hash -eq $TestPackage.Digest
    })
    if ($matchesFound.Count -gt 1) { throw 'Multiple matching driver packages. Inspect the driver store manually.' }
    if ($matchesFound.Count) { return $matchesFound[0].Name }
}

function Get-VerifiedTool($Path, $Name) {
    if (!$Path) { throw "Supply the full path of the Microsoft $Name tool." }
    $file = Get-Item -LiteralPath $Path
    $signature = Get-AuthenticodeSignature -LiteralPath $file.FullName
    if ($file.Name -ne $Name -or $signature.Status -ne 'Valid' -or
        $signature.SignerCertificate.Subject -notmatch '(?:^|, )O=Microsoft Corporation(?:,|$)') {
        throw "Expected a Microsoft-signed $Name."
    }
    return $file.FullName
}

function Invoke-DriverTool($Tool, [string[]]$Arguments) {
    & $Tool @Arguments | Out-Host
    if ($LASTEXITCODE -ne 0) {
        throw "$(Split-Path -Leaf $Tool) returned $LASTEXITCODE. Check device status and the recovery instructions."
    }
}

function Assert-Package($Folder, $Base, $Thumbprint, $ExpectedInf) {
    $catalog = Join-Path $Folder "$Base.cat"
    $files = @(Get-ChildItem -LiteralPath $Folder -Force)
    if ($Thumbprint -and $files.Count -ne 3) { throw 'Expected only the signed SYS, INF and CAT.' }
    foreach ($file in $files) {
        if ($file.PSIsContainer -or $file.Attributes.HasFlag([IO.FileAttributes]::ReparsePoint)) {
            throw 'Only regular package files are supported.'
        }
    }
    $signature = Get-AuthenticodeSignature -LiteralPath $catalog
    if ($signature.Status -ne 'Valid') { throw "Untrusted catalog. $($signature.StatusMessage)" }
    if ($Thumbprint) {
        $binary = Get-AuthenticodeSignature -LiteralPath "$Folder\$Base.sys"
        if ($binary.Status -ne 'Valid' -or $binary.SignerCertificate.Thumbprint -ne $Thumbprint -or
            $signature.SignerCertificate.Thumbprint -ne $Thumbprint) { throw 'Unexpected test package signer.' }
        if ((Get-FileHash -LiteralPath "$Folder\$Base.inf").Hash -ne $ExpectedInf) { throw 'Unexpected diagnostic INF.' }
    }
    foreach ($ext in 'inf','sys') {
        Invoke-DriverTool $SignTool @('verify','/pa','/c',$catalog,"$Folder\$Base.$ext")
    }
}

function Assert-RecoveryPackage($Info, $TestPackage, $Folder = "$backup\stock") {
    $allowed = ($Info.Driver -eq 'mtkwecx' -and $Info.Class -eq 'Net') -or
        ($TestPackage.Driver -eq 'mt7925_wificx' -and $Info.Driver -eq 'mt7925_bringup' -and $Info.Class -eq 'System')
    if (!$allowed) { throw 'Unexpected original driver in recovery data.' }
    if ($Info.Inf -notmatch '^oem[0-9]+\.inf$' -or
        (Get-FileHash -LiteralPath "$env:SystemRoot\INF\$($Info.Inf)").Hash -ne
        (Get-FileHash -LiteralPath "$Folder\$($Info.Driver).inf").Hash) {
        throw 'The recovery INF does not match the published original driver.'
    }
    Assert-Package $Folder $Info.Driver $null
}

function Restore-Original($Info, $TestPackage) {
    Assert-Idle $Info.Id
    # Existing dedicated snapshots recorded the card and OEM INF only.
    if (!$Info.Driver -and !$Info.Class -and $TestPackage.Driver -eq 'mt7925_bringup') {
        $Info = [pscustomobject]@{ Id=$Info.Id; Inf=$Info.Inf; Driver='mtkwecx'; Class='Net' }
    }
    Assert-RecoveryPackage $Info $TestPackage
    $diagnostic = Get-StagedInf $TestPackage
    $card = Get-Card
    if ($card.Id -ne $Info.Id -or ($card.Inf -ne $Info.Inf -and
        (!$diagnostic -or $card.Inf -ne $diagnostic -or $card.Driver -ne $TestPackage.Driver))) {
        throw 'Unexpected active driver. Inspect Device Manager before continuing.'
    }
    if ($diagnostic) {
        Invoke-DriverTool $native @('/delete-driver',$diagnostic,'/uninstall')
    }
    if (!(Wait-Ready $Info.Id $Info.Driver $Info.Class $Info.Inf)) {
        Assert-Idle $Info.Id
        Invoke-DriverTool $DevCon @('update',"$backup\stock\$($Info.Driver).inf",$subsystem)
        if (!(Wait-Ready $Info.Id $Info.Driver $Info.Class $Info.Inf)) { throw 'The original driver did not start.' }
    }
    if (Get-StagedInf $TestPackage) { throw 'Diagnostic package is still staged.' }
    Write-Output "Original driver $($Info.Driver) active. Keep or archive the recovery folder $backup."
}

function Assert-InstallReady($Info, $TestPackage) {
    $source = Get-PackageProfile 'Dedicated'
    $stock = Test-Ready $Info $Info.Id 'mtkwecx' 'Net' $Info.Inf
    $dedicated = $TestPackage.Driver -eq 'mt7925_wificx' -and $Info.Inf -match '^oem[0-9]+\.inf$' -and
        (Test-Ready $Info $Info.Id $source.Driver $source.Class $Info.Inf) -and
        (Get-FileHash -LiteralPath "$env:SystemRoot\INF\$($Info.Inf)").Hash -eq $source.Digest
    if ($Info.Inf -notmatch '^oem[0-9]+\.inf$' -or (!$stock -and !$dedicated)) {
        throw 'Expected an approved working MT7925 driver for this test.'
    }
    if ($SignerThumbprint -notmatch '^[0-9a-f]{40}$' -or !$Package) {
        throw 'Supply -Package and -SignerThumbprint from the trusted signing environment.'
    }
    if ((Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control').SystemStartOptions -notmatch '\bTESTSIGNING\b') {
        throw 'Requires an existing driver test environment.'
    }
    if (Get-StagedInf $TestPackage) { throw 'Diagnostic package already staged.' }
    if (Test-Path -LiteralPath $backup) { throw 'The recovery folder already exists.' }
    Assert-Idle $Info.Id
    # Check both trust chains before creating a recovery folder or staging
    # the new driver. The export is verified again before the actual swap.
    $reasons = @()
    try {
        $original = Get-InstalledInf $Info.Inf
        if ((Split-Path -Leaf $original) -ne "$($Info.Driver).inf") { throw 'Unexpected original INF name.' }
        Assert-RecoveryPackage $Info $TestPackage (Split-Path -Parent $original)
    } catch { $reasons += "Original driver cannot be verified for rollback. $($_.Exception.Message)" }
    try {
        Assert-Package $Package $TestPackage.Driver $SignerThumbprint $TestPackage.Digest
    } catch { $reasons += "Test package cannot be verified. $($_.Exception.Message)" }
    if ($reasons.Count) { throw ($reasons -join [Environment]::NewLine) }
}

function Install-Radio($Info, $TestPackage) {
    Assert-InstallReady $Info $TestPackage
    # Never overwrite a backup, even after an interrupted install. Stage in an admin-owned directory.
    $null = New-Item -ItemType Directory -Path $backup
    $null = New-Item -ItemType Directory -Path "$backup\stock","$backup\candidate"
    foreach ($ext in 'inf','sys','cat') {
        Copy-Item -LiteralPath "$Package\$($TestPackage.Driver).$ext" -Destination "$backup\candidate"
    }
    Assert-Package "$backup\candidate" $TestPackage.Driver $SignerThumbprint $TestPackage.Digest
    Invoke-DriverTool $native @('/export-driver',$Info.Inf,"$backup\stock")
    Assert-RecoveryPackage $Info $TestPackage
    $Info | Select-Object Id,Inf,Driver,Class | ConvertTo-Json | Set-Content -LiteralPath "$backup\device.json" -Encoding UTF8
    Assert-Idle $Info.Id
    if ((Get-Card).Inf -ne $Info.Inf -or (Get-StagedInf $TestPackage)) { throw 'Driver selection changed.' }
    $candidate = "$backup\candidate\$($TestPackage.Driver).inf"
    try {
        # PnPUtil can stage successfully but report 259 when /install finds
        # no higher-ranked driver. Stage first, then select the verified INF.
        Invoke-DriverTool $native @('/add-driver',$candidate)
        $published = Get-StagedInf $TestPackage
        if (!$published) { throw 'Diagnostic driver was not staged.' }
        if (!(Wait-Ready $Info.Id $TestPackage.Driver $TestPackage.Class $published)) {
            Assert-Idle $Info.Id
            if ((Get-Card).Inf -ne $Info.Inf) { throw 'Unexpected driver selection.' }
            Invoke-DriverTool $DevCon @('update',$candidate,$hardware)
            if (!(Wait-Ready $Info.Id $TestPackage.Driver $TestPackage.Class $published)) { throw 'Diagnostic driver failed to start.' }
        }
    } catch {
        $reason = $_.Exception.Message
        try { Restore-Original $Info $TestPackage } catch { throw "$reason Recovery requires attention. $_" }
        throw "$reason Original driver restored."
    }
    Write-Output "Test driver $($TestPackage.Driver) active. Recovery files in $backup."
}

if (![Environment]::Is64BitProcess -or $env:PROCESSOR_ARCHITECTURE -ne 'AMD64') {
    throw 'Run in x64 PowerShell on Windows x64.'
}
$card = Get-Card
if ($Action -eq 'Check') { $card | Select-Object Driver,Class,Inf,Problem; return }
$testPackage = Get-PackageProfile $PackageKind
$backup = Join-Path ([Environment]::GetFolderPath('ProgramFiles')) $testPackage.Recovery
if ($Action -eq 'Preflight') {
    $SignTool = Get-VerifiedTool $SignTool 'signtool.exe'
    Assert-InstallReady $card $testPackage
    Write-Output 'The original driver and candidate passed the read-only installation checks.'
    return
}
$principal = [Security.Principal.WindowsPrincipal]::new([Security.Principal.WindowsIdentity]::GetCurrent())
if (!$principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw 'Run driver changes from an elevated PowerShell session.'
}
$SignTool = Get-VerifiedTool $SignTool 'signtool.exe'
$DevCon = Get-VerifiedTool $DevCon 'devcon.exe'
Assert-Idle $card.Id
if ($Action -eq 'Install') {
    Install-Radio $card $testPackage
} else {
    if ((Get-Item -LiteralPath $backup).Attributes.HasFlag([IO.FileAttributes]::ReparsePoint)) {
        throw 'Unexpected recovery folder.'
    }
    Restore-Original (Get-Content -LiteralPath "$backup\device.json" -Raw | ConvertFrom-Json) $testPackage
}
