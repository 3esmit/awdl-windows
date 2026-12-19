# Explicit operations for one dedicated card. See docs/driver.md first.
[CmdletBinding()]
param(
    [ValidateSet('Check','Install','Restore')][string]$Action = 'Check',
    [string]$Package,
    [string]$SignerThumbprint,
    [string]$SignTool,
    [string]$DevCon
)
$ErrorActionPreference = 'Stop'
$subsystem = 'PCI\VEN_14C3&DEV_7925&SUBSYS_60001A3B'
$hardware = "$subsystem&REV_00"
$infDigest = '88C4519F5BBB3AF683AE0E198A0E013DB7831755473581CEFFD85D125103564C'
$backup = Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'AWDL-MT7925-Recovery'
$native = Join-Path ([Environment]::SystemDirectory) 'pnputil.exe'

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

function Get-StagedInf {
    # Published INF names vary by machine. Never remove a package by name alone.
    $matchesFound = @(Get-ChildItem -Path "$env:SystemRoot\INF\oem*.inf" -File | Where-Object {
        $_.Name -match '^oem[0-9]+\.inf$' -and $_.Length -eq 1160 -and
        (Get-FileHash -LiteralPath $_.FullName).Hash -eq $infDigest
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

function Assert-Package($Folder, $Base, $Thumbprint) {
    $catalog = Join-Path $Folder "$Base.cat"
    $files = @(Get-ChildItem -LiteralPath $Folder -Force)
    if ($Thumbprint -and $files.Count -ne 3) { throw 'Expected only the signed SYS, INF and CAT.' }
    foreach ($file in $files) {
        if ($file.PSIsContainer -or $file.Attributes.HasFlag([IO.FileAttributes]::ReparsePoint)) {
            throw 'Only regular package files are supported.'
        }
    }
    $signature = Get-AuthenticodeSignature -LiteralPath $catalog
    if ($signature.Status -ne 'Valid') { throw 'Untrusted catalog.' }
    if ($Thumbprint) {
        $binary = Get-AuthenticodeSignature -LiteralPath "$Folder\$Base.sys"
        if ($binary.Status -ne 'Valid' -or $binary.SignerCertificate.Thumbprint -ne $Thumbprint -or
            $signature.SignerCertificate.Thumbprint -ne $Thumbprint) { throw 'Unexpected test package signer.' }
        if ((Get-FileHash -LiteralPath "$Folder\$Base.inf").Hash -ne $infDigest) { throw 'Unexpected diagnostic INF.' }
    }
    foreach ($ext in 'inf','sys') {
        Invoke-DriverTool $SignTool @('verify','/pa','/c',$catalog,"$Folder\$Base.$ext")
    }
}

function Assert-Stock($Info) {
    if ($Info.Inf -notmatch '^oem[0-9]+\.inf$' -or
        (Get-FileHash -LiteralPath "$env:SystemRoot\INF\$($Info.Inf)").Hash -ne
        (Get-FileHash -LiteralPath "$backup\stock\mtkwecx.inf").Hash) {
        throw 'The exported driver does not match the original driver in the Windows driver store.'
    }
    Assert-Package "$backup\stock" 'mtkwecx' $null
}

function Restore-Stock($Info) {
    Assert-Idle $Info.Id
    Assert-Stock $Info
    $diagnostic = Get-StagedInf
    if ($diagnostic) {
        $card = Get-Card
        if ($card.Id -ne $Info.Id -or $card.Inf -notin $diagnostic,$Info.Inf) {
            throw 'Unexpected active driver. Inspect Device Manager before continuing.'
        }
        Invoke-DriverTool $native @('/delete-driver',$diagnostic,'/uninstall')
    }
    if (!(Wait-Ready $Info.Id 'mtkwecx' 'Net' $Info.Inf)) {
        Assert-Idle $Info.Id
        Invoke-DriverTool $DevCon @('update',"$backup\stock\mtkwecx.inf",$subsystem)
        if (!(Wait-Ready $Info.Id 'mtkwecx' 'Net' $Info.Inf)) { throw 'Stock driver did not start.' }
    }
    if (Get-StagedInf) { throw 'Diagnostic package is still staged.' }
    Write-Output "Stock Wi-Fi driver active. Keep or archive the recovery folder $backup."
}

function Install-Radio($Info) {
    if ($Info.Inf -notmatch '^oem[0-9]+\.inf$' -or !(Test-Ready $Info $Info.Id 'mtkwecx' 'Net' $Info.Inf)) {
        throw 'Expected the active stock MediaTek Wi-Fi driver.'
    }
    if ($SignerThumbprint -notmatch '^[0-9a-f]{40}$' -or !$Package) {
        throw 'Supply -Package and -SignerThumbprint from the trusted signing environment.'
    }
    if ((Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control').SystemStartOptions -notmatch '\bTESTSIGNING\b') {
        throw 'Requires an existing driver test environment.'
    }
    if (Get-StagedInf) { throw 'Diagnostic package already staged.' }
    Assert-Package $Package 'mt7925_bringup' $SignerThumbprint
    # Never overwrite a backup, even after an interrupted install. Stage in an admin-owned directory.
    $null = New-Item -ItemType Directory -Path $backup
    $null = New-Item -ItemType Directory -Path "$backup\stock","$backup\candidate"
    foreach ($ext in 'inf','sys','cat') {
        Copy-Item -LiteralPath "$Package\mt7925_bringup.$ext" -Destination "$backup\candidate"
    }
    Assert-Package "$backup\candidate" 'mt7925_bringup' $SignerThumbprint
    Invoke-DriverTool $native @('/export-driver',$Info.Inf,"$backup\stock")
    Assert-Stock $Info
    $Info | Select-Object Id,Inf | ConvertTo-Json | Set-Content -LiteralPath "$backup\device.json" -Encoding UTF8
    Assert-Idle $Info.Id
    if ((Get-Card).Inf -ne $Info.Inf -or (Get-StagedInf)) { throw 'Driver selection changed.' }
    $candidate = "$backup\candidate\mt7925_bringup.inf"
    try {
        Invoke-DriverTool $native @('/add-driver',$candidate,'/install')
        $published = Get-StagedInf
        if (!$published) { throw 'Diagnostic driver was not staged.' }
        # Windows can keep a higher-ranked Wi-Fi driver after staging the test package.
        if (!(Wait-Ready $Info.Id 'mt7925_bringup' 'System' $published)) {
            Assert-Idle $Info.Id
            if ((Get-Card).Inf -ne $Info.Inf) { throw 'Unexpected driver selection.' }
            Invoke-DriverTool $DevCon @('update',$candidate,$hardware)
            if (!(Wait-Ready $Info.Id 'mt7925_bringup' 'System' $published)) { throw 'Diagnostic driver failed to start.' }
        }
    } catch {
        $reason = $_.Exception.Message
        try { Restore-Stock $Info } catch { throw "$reason Recovery requires attention. $_" }
        throw "$reason Stock driver restored."
    }
    Write-Output "Dedicated driver active. Stock Wi-Fi is offline on this adapter. Recovery files in $backup."
}

if (![Environment]::Is64BitProcess -or $env:PROCESSOR_ARCHITECTURE -ne 'AMD64') {
    throw 'Run in x64 PowerShell on Windows x64.'
}
$card = Get-Card
if ($Action -eq 'Check') { $card | Select-Object Driver,Class,Inf,Problem; return }
$principal = [Security.Principal.WindowsPrincipal]::new([Security.Principal.WindowsIdentity]::GetCurrent())
if (!$principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw 'Run driver changes from an elevated PowerShell session.'
}
$SignTool = Get-VerifiedTool $SignTool 'signtool.exe'
$DevCon = Get-VerifiedTool $DevCon 'devcon.exe'
Assert-Idle $card.Id
if ($Action -eq 'Install') {
    Install-Radio $card
} else {
    if ((Get-Item -LiteralPath $backup).Attributes.HasFlag([IO.FileAttributes]::ReparsePoint)) {
        throw 'Unexpected recovery folder.'
    }
    Restore-Stock (Get-Content -LiteralPath "$backup\device.json" -Raw | ConvertFrom-Json)
}
