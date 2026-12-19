# Offline only. Import specific functions without invoking the top-level commands.
$ErrorActionPreference = 'Stop'
$errorsFound = $null
$tree = [Management.Automation.Language.Parser]::ParseFile(
    "$PSScriptRoot\..\tools\Session.ps1", [ref]$null, [ref]$errorsFound)
if ($errorsFound) { throw ($errorsFound -join ' ') }
foreach ($name in 'Assert-SessionInputs','Get-DedicatedCard','Get-ReadyInterface',
        'Assert-ConfirmedStop','Assert-RestartAllowed','Request-SessionStop','Complete-Session') {
    $node = $tree.Find({param($part)
        $part -is [Management.Automation.Language.FunctionDefinitionAst] -and $part.Name -eq $name
    }, $false)
    if (!$node) { throw "Missing $name" }
    . ([scriptblock]::Create($node.Extent.Text))
}

function Assert-Rejected([scriptblock]$Operation, $Reason) {
    try { & $Operation | Out-Null } catch {
        if ($_.Exception.Message -like "*$Reason*") { return }
        throw
    }
    throw "Expected error containing $Reason"
}

# None of these stand-ins call the actual Windows providers.
function Get-PnpDevice { $devices }
function Get-PnpDeviceProperty { [pscustomobject]@{ Data=$bindingName } }
function Get-CimInstance { [pscustomobject]@{ Started=$true; PathName='test' } }
function Get-FileHash { [pscustomobject]@{ Hash=$installedDigest } }
function Get-SessionAdapters {
    if ($case -eq 'adapter-error') { throw 'adapter failure' }
    if ($linkPresent) { [pscustomobject]@{Name='awdl0'; Status='Up'; InterfaceGuid=$linkGuid; ifIndex=5} }
}
function Get-NetIPAddress { $ipRows }

$DriverHash = $RadioHash = $DaemonHash = $installedDigest = 'a'*64
$Bundle = 'mock'
$Country = 'br'
Assert-SessionInputs
$Country = 'B R'
Assert-Rejected { Assert-SessionInputs } 'two-letter'
$Country = 'BR'
$RadioHash = 'not-a-digest'
Assert-Rejected { Assert-SessionInputs } 'SHA-256'

$device = 'PCI\VEN_14C3&DEV_7925&SUBSYS_60001A3B&REV_00\test'
$devices = [pscustomobject]@{ InstanceId=$device; Class='System'; Status='OK' }
$bindingName = 'mt7925_bringup'
if ((Get-DedicatedCard) -ne $device) { throw 'Lost the dedicated card' }
$bindingName = 'other'
Assert-Rejected { Get-DedicatedCard } 'trusted driver'
$bindingName = 'mt7925_bringup'
$installedDigest = 'b'*64
Assert-Rejected { Get-DedicatedCard } 'trusted driver'
$devices = @($devices,$devices)
Assert-Rejected { Get-DedicatedCard } 'one dedicated'

$linkPresent = $true
$adapterGuid = $linkGuid = [guid]::NewGuid()
$ipRows = [pscustomobject]@{ IPAddress='fe80::1234:56ff:fe78:9abc'; PrefixLength=64; SkipAsSource=$false }
if ((Get-ReadyInterface) -ne 5) { throw 'Missing link' }
$linkGuid = [guid]::NewGuid()
if (Get-ReadyInterface) { throw 'Wrong GUID accepted' }
$linkGuid = $adapterGuid
$ipRows = @($ipRows,$ipRows)
if (Get-ReadyInterface) { throw 'Ambiguous source accepted' }
$linkPresent = $false

function New-FakeProcess($Name) {
    $child = [pscustomobject]@{ Name=$Name; Id=1; ExitCode=0; Waited=$false }
    if ($case -eq "$Name-error") { $child.ExitCode=1 }
    $child | Add-Member ScriptMethod WaitForExit {
        param($Timeout)
        $this.Waited = $true
        return $case -ne "$($this.Name)-timeout"
    }
    return $child
}

$digests = @{ 'mock.dat' = 'unused' }
foreach ($case in 'complete','interrupted','radio-error','daemon-error','radio-timeout','daemon-timeout',
        'bad-stdout','bad-stderr','adapter-error') {
    $folder = (New-Item -ItemType Directory -Path (Join-Path ([IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString('N')))).FullName
    try {
        $radio = New-FakeProcess 'radio'
        $daemon = New-FakeProcess 'daemon'
        $stdout = 'Radio STOP confirmed: stopped=1 quiescent=1 ready=0.'
        $stderr = 'Radio STOP reply: result=0 error=0 stop_error=0 stopped=1 quiescent=1 ready=0 stage=12 attempted=1 published=1 inflight=0'
        if ($case -eq 'bad-stdout') { $stdout = 'missing confirmation' }
        if ($case -eq 'bad-stderr') { $stderr = $stderr.Replace('inflight=0','inflight=1') }
        [IO.File]::WriteAllText("$folder\radio.log",$stdout)
        [IO.File]::WriteAllText("$folder\radio.err",$stderr)
        [IO.File]::WriteAllText("$folder\mock.dat",'x')
        $failed = $false
        try { Complete-Session $folder $radio $daemon $device ($case -ne 'interrupted') | Out-Null }
        catch { $failed = $true }
        if ($failed -ne ($case -notin 'complete','interrupted')) { throw "Unexpected exit in $case" }
        if (!$radio.Waited -or !$daemon.Waited -or !(Test-Path "$folder\stop") -or (Test-Path "$folder\mock.dat")) {
            throw "Incomplete cleanup in $case"
        }
        if ((Test-Path "$folder\stopped.ok") -ne ($case -eq 'complete')) { throw "Invalid stop marker in $case" }
        if ($case -eq 'complete') {
            Assert-RestartAllowed $folder $device
            Assert-Rejected { Assert-RestartAllowed $folder 'different-card' } 'same device'
            Assert-Rejected { $DriverHash='c'*64; Assert-RestartAllowed $folder $device } 'same device'
            [IO.File]::WriteAllText("$folder\radio.log",'')
            Assert-Rejected { Assert-RestartAllowed $folder $device } 'complete STOP'
        }
    } finally {
        foreach ($file in 'stop','radio.log','radio.err','mock.dat','stopped.tmp','stopped.ok') {
            [IO.File]::Delete((Join-Path $folder $file))
        }
        [IO.Directory]::Delete($folder)
    }
}
Write-Output 'Session preflight, interface, shutdown and restart guard tests passed.'
