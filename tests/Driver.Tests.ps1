# Load function definitions only. No hardware, administrator privileges or real driver commands.
$ErrorActionPreference = 'Stop'
$errors = $null
$ast = [Management.Automation.Language.Parser]::ParseFile(
    "$PSScriptRoot\..\tools\Driver.ps1", [ref]$null, [ref]$errors)
if ($errors) { throw ($errors -join [Environment]::NewLine) }
foreach ($def in $ast.EndBlock.Statements) {
    if ($def -is [Management.Automation.Language.FunctionDefinitionAst]) {
        . ([scriptblock]::Create($def.Extent.Text))
    }
}

function Expect-Failure([scriptblock]$Operation, $Pattern) {
    try { & $Operation } catch { if ($_.Exception.Message -match $Pattern) { return }; throw }
    throw "Expected failure for $Pattern"
}

$subsystem = 'PCI\VEN_14C3&DEV_7925&SUBSYS_60001A3B'
$hardware = "$subsystem&REV_00"
$id = "$hardware\test"
$dedicatedPackage = Get-PackageProfile 'Dedicated'
$managedPackage = Get-PackageProfile 'Managed'
foreach ($spec in $dedicatedPackage,$managedPackage) {
    $inf = if ($spec.Driver -eq 'mt7925_wificx') { 'managed\mt7925_wificx.inf' } else { 'mt7925_bringup.inf' }
    $path = "$PSScriptRoot\..\driver\mt7925\$inf"
    if ((Get-Item -LiteralPath $path).Length -ne $spec.InfSize -or
        (Get-FileHash -LiteralPath $path).Hash -ne $spec.Digest) { throw 'The INF bytes must match the pinned test package.' }
}
$native = 'mock-pnp'
$SignTool = 'mock-sign'
$DevCon = 'mock-devcon'
$Package = 'package'
$SignerThumbprint = 'A' * 40
$backup = 'backup'
$events = [Collections.Generic.List[string]]::new()
$testPackage = $dedicatedPackage
$liveDriver = 'mtkwecx'
$liveClass = 'Net'
$liveInf = 'oem42.inf'
$originalInf = $liveInf
$originalDriver = $liveDriver

function Get-PnpDevice([switch]$PresentOnly) {
    if (!$PresentOnly) { throw 'Only present devices should be used' }
    foreach ($target in $targets) { [pscustomobject]@{ InstanceId=$target; Class=$liveClass } }
}
function Get-PnpDeviceProperty($InstanceId,$KeyName) {
    foreach ($key in $KeyName) {
        $data = switch ($key) {
            'DEVPKEY_Device_ProblemCode' { 0 }
            'DEVPKEY_Device_DriverInfPath' { $liveInf }
            'DEVPKEY_Device_Service' { $liveDriver }
            default { throw 'Unexpected property' }
        }
        [pscustomobject]@{ KeyName=$key; Data=$data }
    }
}
function Get-Process($Name,$ErrorAction) { if ($active) { 'awdld' } }
function Get-NetAdapter([switch]$IncludeHidden) {}
function Get-CimInstance($ClassName,$Filter) { [pscustomobject]@{ Started=$true } }
function Get-InstalledInf($PublishedInf) {
    if ($PublishedInf -ne $originalInf) { throw 'Unexpected Driver Store lookup' }
    "repository\$originalDriver.inf"
}
function Test-Path($LiteralPath) {
    if ($LiteralPath -ne $backup) { throw 'Unexpected existence check' }
    return [bool]$hasBackup
}
function Get-ChildItem($LiteralPath,$Path,[switch]$Force,[switch]$File) {
    if ($Path) {
        foreach ($inf in $staged) { [pscustomobject]@{ Name=$inf; FullName=$inf; Length=$testPackage.InfSize } }
    } else {
        foreach ($n in 'sys','cat','inf') { [pscustomobject]@{ Attributes=[IO.FileAttributes]::Normal } }
    }
}
function Get-FileHash($LiteralPath) {
    [pscustomobject]@{ Hash = if ($LiteralPath -eq $mismatch) { 'wrong' }
        elseif ($LiteralPath -like '*mt7925_wificx.inf' -or $LiteralPath -in $staged) { $testPackage.Digest }
        else { $dedicatedPackage.Digest } }
}
function Get-AuthenticodeSignature($LiteralPath) {
    [pscustomobject]@{
        Status = if (($LiteralPath -like 'repository\*' -and $untrustedOriginal) -or
            ($LiteralPath -like 'package\*' -and $unsigned)) { 'UnknownError' } else { 'Valid' }
        StatusMessage = 'Simulated test catalog trust result.'
        SignerCertificate = [pscustomobject]@{ Thumbprint=$SignerThumbprint }
    }
}
function Get-ItemProperty($Path) { [pscustomobject]@{ SystemStartOptions='TESTSIGNING' } }
function New-Item($ItemType,$Path) { $script:createdDirectories++ }
function Copy-Item($LiteralPath,$Destination) {}
function Set-Content($LiteralPath,$Value,$Encoding) { $events.Add('save') }
function Start-Sleep($Milliseconds) { throw 'No device waits are allowed in this test.' }
function Invoke-DriverTool($Tool,$Arguments) {
    if ($Tool -eq $SignTool) {
        if ($Arguments[0] -ne 'verify' -or $Arguments[2] -ne '/c') { throw 'Unexpected catalog test' }
        if ($invalidFile -and $Arguments[4] -eq $invalidFile) { throw 'Catalog mismatch' }
        return
    }
    $events.Add($Arguments[0])
    switch ($Arguments[0]) {
        '/export-driver' { if ($Arguments[1] -ne $originalInf) { throw 'Unexpected original export' } }
        '/add-driver' {
            if ($Arguments[1] -ne "backup\candidate\$($testPackage.Driver).inf") { throw 'Unexpected staged path' }
            $script:staged = @('oem90.inf')
            if ($installFails) { throw 'Simulated install failure' }
            if ($requireUpdate -and $Arguments -contains '/install') {
                throw 'PnPUtil staged the package but returned 259 because no device updated.'
            }
        }
        '/delete-driver' {
            if ($Arguments[1] -ne 'oem90.inf' -or $Arguments[2] -ne '/uninstall' -or $Arguments.Count -ne 3) {
                throw 'Unsafe removal'
            }
            $script:staged = @()
        }
        'update' {
            if (!(($Arguments[2] -eq $hardware -and $Arguments[1] -eq "backup\candidate\$($testPackage.Driver).inf") -or
                ($Arguments[2] -eq $subsystem -and $Arguments[1] -eq "backup\stock\$originalDriver.inf"))) {
                throw 'Unexpected DevCon target'
            }
            if ($Arguments[1] -eq "backup\stock\$originalDriver.inf") { $script:reboundOriginal = $true }
        }
        default { throw 'Unexpected driver operation' }
    }
}
function Wait-Ready($Id,$Driver,$Class,$Inf) {
    if ($Driver -eq $originalDriver) {
        return $Inf -eq $originalInf -and (!$requireOriginalRebind -or $reboundOriginal)
    }
    if ($Driver -ne $testPackage.Driver -or $Class -ne $testPackage.Class -or $Inf -ne 'oem90.inf') {
        throw 'Unexpected candidate identity'
    }
    return !$requireUpdate -or $events.Contains('update')
}

$targets = @()
Expect-Failure { Get-Card } 'Expected one'
$targets = @("$subsystem&REV_01\other")
Expect-Failure { Get-Card } 'Expected one'
$targets = @($id,"$subsystem&REV_01\other")
Expect-Failure { Get-Card } 'Expected one'
$targets = @($id)
$card = Get-Card
$createdDirectories = 0
if (!(Test-Ready $card $id 'mtkwecx' 'Net' 'oem42.inf')) { throw 'Stock lookup failed' }
$active = $true
Expect-Failure { Restore-Original $card $testPackage } 'Stop the radio'
$active = $false
Expect-Failure { Restore-Original ([pscustomobject]@{Id='other'}) $testPackage } 'target changed'
$staged = @('oem90.inf','oem91.inf')
Expect-Failure { Restore-Original $card $testPackage } 'Multiple matching'
$staged = @('oem90.inf')
Expect-Failure { Install-Radio $card $testPackage } 'already staged'
$staged = @()
$hasBackup = $true
Expect-Failure { Assert-InstallReady $card $testPackage } 'recovery folder already exists'
$hasBackup = $false
$untrustedOriginal = $true
$unsigned = $true
Expect-Failure { Assert-InstallReady $card $testPackage } '(?s)Original driver cannot be verified.*Test package cannot be verified'
$unsigned = $false
Expect-Failure { Install-Radio $card $testPackage } 'Original driver cannot be verified for rollback'
$untrustedOriginal = $false
$unsigned = $true
Expect-Failure { Install-Radio $card $testPackage } 'Untrusted catalog'
$unsigned = $false
Expect-Failure { Assert-Package $Package 'mt7925_bringup' ('B' * 40) } 'Unexpected test package signer'
$mismatch = 'package\mt7925_bringup.inf'
Expect-Failure { Install-Radio $card $testPackage } 'Unexpected diagnostic INF'
$mismatch = 'backup\stock\mtkwecx.inf'
Expect-Failure { Restore-Original $card $testPackage } 'recovery INF does not match'
$mismatch = $null
$invalidFile = 'package\mt7925_bringup.sys'
Expect-Failure { Install-Radio $card $testPackage } 'Catalog mismatch'
$invalidFile = $null
if ($events.Count -or $createdDirectories) { throw 'A rejected request changed state' }

$installFails = $true
Expect-Failure { Install-Radio $card $testPackage } 'Original driver restored'
if (($events -join ',') -ne '/export-driver,save,/add-driver,/delete-driver') { throw 'Rollback failed' }
$events.Clear()
$installFails = $false
$requireUpdate = $true
$null = Install-Radio $card $testPackage
$null = Restore-Original ([pscustomobject]@{ Id=$id; Inf=$originalInf }) $testPackage
if (($events -join ',') -ne '/export-driver,save,/add-driver,update,/delete-driver') { throw 'Unexpected lifecycle' }

$events.Clear()
$testPackage = $managedPackage
$liveDriver = $dedicatedPackage.Driver
$liveClass = $dedicatedPackage.Class
$liveInf = 'oem17.inf'
$originalInf = $liveInf
$originalDriver = $liveDriver
$card = Get-Card
$mismatch = "$env:SystemRoot\INF\$liveInf"
Expect-Failure { Install-Radio $card $testPackage } 'approved working'
$mismatch = $null
if ($events.Count) { throw 'Unexpected mutation for an unrecognized dedicated package' }
$previousDirectories = $createdDirectories
$untrustedOriginal = $true
Expect-Failure { Install-Radio $card $testPackage } 'Original driver cannot be verified for rollback'
$untrustedOriginal = $false
if ($events.Count -or $createdDirectories -ne $previousDirectories) { throw 'An untrusted dedicated driver created recovery state' }
$installFails = $true
Expect-Failure { Install-Radio $card $testPackage } 'Original driver restored'
if (($events -join ',') -ne '/export-driver,save,/add-driver,/delete-driver') { throw 'Managed trial did not restore the dedicated package' }
$installFails = $false
$events.Clear()
$null = Install-Radio $card $testPackage
$liveInf = 'oem91.inf'
Expect-Failure { Restore-Original $card $testPackage } 'Unexpected active driver'
if ($events.Contains('/delete-driver')) { throw 'Restore removed a package with an unexpected driver active' }
$liveInf = 'oem90.inf'
$liveDriver = $managedPackage.Driver
$liveClass = $managedPackage.Class
$requireOriginalRebind = $true
$null = Restore-Original $card $testPackage
if (($events -join ',') -ne '/export-driver,save,/add-driver,update,/delete-driver,update' -or !$reboundOriginal) {
    throw 'Managed trial did not rebind the original dedicated package'
}
Write-Output 'Mock driver preflight and lifecycle tests passed.'
