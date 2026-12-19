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
$infDigest = (Get-FileHash -LiteralPath "$PSScriptRoot\..\driver\mt7925\mt7925_bringup.inf").Hash
if ($infDigest -ne '88C4519F5BBB3AF683AE0E198A0E013DB7831755473581CEFFD85D125103564C') {
    throw 'The INF bytes must match the pinned diagnostic package.'
}
$native = 'mock-pnp'
$SignTool = 'mock-sign'
$DevCon = 'mock-devcon'
$Package = 'package'
$SignerThumbprint = 'A' * 40
$backup = 'backup'
$events = [Collections.Generic.List[string]]::new()

function Get-PnpDevice([switch]$PresentOnly) {
    if (!$PresentOnly) { throw 'Only present devices should be used' }
    foreach ($target in $targets) { [pscustomobject]@{ InstanceId=$target; Class='Net' } }
}
function Get-PnpDeviceProperty($InstanceId,$KeyName) {
    foreach ($key in $KeyName) {
        $data = switch ($key) {
            'DEVPKEY_Device_ProblemCode' { 0 }
            'DEVPKEY_Device_DriverInfPath' { 'oem42.inf' }
            'DEVPKEY_Device_Service' { 'mtkwecx' }
            default { throw 'Unexpected property' }
        }
        [pscustomobject]@{ KeyName=$key; Data=$data }
    }
}
function Get-Process($Name,$ErrorAction) { if ($active) { 'awdld' } }
function Get-NetAdapter([switch]$IncludeHidden) {}
function Get-CimInstance($ClassName,$Filter) { [pscustomobject]@{ Started=$true } }
function Get-ChildItem($LiteralPath,$Path,[switch]$Force,[switch]$File) {
    if ($Path) {
        foreach ($inf in $staged) { [pscustomobject]@{ Name=$inf; FullName=$inf; Length=1160 } }
    } else {
        foreach ($n in 'sys','cat','inf') { [pscustomobject]@{ Attributes=[IO.FileAttributes]::Normal } }
    }
}
function Get-FileHash($LiteralPath) {
    [pscustomobject]@{ Hash = if ($LiteralPath -eq $mismatch) { 'wrong' } else { $infDigest } }
}
function Get-AuthenticodeSignature($LiteralPath) {
    [pscustomobject]@{
        Status = if ($unsigned) { 'NotSigned' } else { 'Valid' }
        SignerCertificate = [pscustomobject]@{ Thumbprint=$SignerThumbprint }
    }
}
function Get-ItemProperty($Path) { [pscustomobject]@{ SystemStartOptions='TESTSIGNING' } }
function New-Item($ItemType,$Path) {}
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
        '/export-driver' { if ($Arguments[1] -ne 'oem42.inf') { throw 'Unexpected stock export' } }
        '/add-driver' {
            $script:staged = @('oem90.inf')
            if ($installFails) { throw 'Simulated install failure' }
        }
        '/delete-driver' {
            if ($Arguments[1] -ne 'oem90.inf' -or $Arguments[2] -ne '/uninstall' -or $Arguments.Count -ne 3) {
                throw 'Unsafe removal'
            }
            $script:staged = @()
        }
        'update' { if ($Arguments[2] -ne $hardware) { throw 'Unexpected DevCon target' } }
        default { throw 'Unexpected driver operation' }
    }
}
function Wait-Ready($Id,$Driver,$Class,$Inf) {
    return ($Driver -eq 'mtkwecx' -or !$requireUpdate -or $events.Contains('update'))
}

$targets = @()
Expect-Failure { Get-Card } 'Expected one'
$targets = @("$subsystem&REV_01\other")
Expect-Failure { Get-Card } 'Expected one'
$targets = @($id,"$subsystem&REV_01\other")
Expect-Failure { Get-Card } 'Expected one'
$targets = @($id)
$card = Get-Card
if (!(Test-Ready $card $id 'mtkwecx' 'Net' 'oem42.inf')) { throw 'Stock lookup failed' }
$active = $true
Expect-Failure { Restore-Stock $card } 'Stop the radio'
$active = $false
Expect-Failure { Restore-Stock ([pscustomobject]@{Id='other'}) } 'target changed'
$staged = @('oem90.inf','oem91.inf')
Expect-Failure { Restore-Stock $card } 'Multiple matching'
$staged = @('oem90.inf')
Expect-Failure { Install-Radio $card } 'already staged'
$staged = @()
$unsigned = $true
Expect-Failure { Install-Radio $card } 'Untrusted catalog'
$unsigned = $false
Expect-Failure { Assert-Package $Package 'mt7925_bringup' ('B' * 40) } 'Unexpected test package signer'
$mismatch = 'package\mt7925_bringup.inf'
Expect-Failure { Install-Radio $card } 'Unexpected diagnostic INF'
$mismatch = 'backup\stock\mtkwecx.inf'
Expect-Failure { Restore-Stock $card } 'exported driver'
$mismatch = $null
$invalidFile = 'package\mt7925_bringup.sys'
Expect-Failure { Install-Radio $card } 'Catalog mismatch'
$invalidFile = $null
if ($events.Count) { throw 'A rejected request changed state' }

$installFails = $true
Expect-Failure { Install-Radio $card } 'Stock driver restored'
if (($events -join ',') -ne '/export-driver,save,/add-driver,/delete-driver') { throw 'Rollback failed' }
$events.Clear()
$installFails = $false
$requireUpdate = $true
$null = Install-Radio $card
$null = Restore-Stock $card
if (($events -join ',') -ne '/export-driver,save,/add-driver,update,/delete-driver') { throw 'Unexpected lifecycle' }
Write-Output 'Mock driver lifecycle tests passed.'
