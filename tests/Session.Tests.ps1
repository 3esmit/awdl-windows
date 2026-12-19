# Offline only. Import specific functions without invoking the top-level commands.
$ErrorActionPreference = 'Stop'
$errorsFound = $null
$tree = [Management.Automation.Language.Parser]::ParseFile(
    "$PSScriptRoot\..\tools\Session.ps1", [ref]$null, [ref]$errorsFound)
if ($errorsFound) { throw ($errorsFound -join ' ') }
$stationSwitch = $tree.ParamBlock.Parameters | Where-Object { $_.Name.VariablePath.UserPath -eq 'StationContext' }
if ($stationSwitch.StaticType -ne [switch] -or $stationSwitch.DefaultValue) { throw 'Expected an opt-in -StationContext switch' }
$parseChannel = [scriptblock]::Create($tree.ParamBlock.Extent.Text + "`n" + 'return $Channel')
if ((& $parseChannel) -ne '6') { throw 'Expected default channel 6' }
foreach ($number in 6,44,149) {
    if ((& $parseChannel -Channel $number) -ne $number) { throw "Channel $number was not passed through" }
}
foreach ($invalid in '36','0','149 -v','-1') {
    try { $null = & $parseChannel -Channel $invalid }
    catch [System.Management.Automation.ParameterBindingException] { continue }
    throw "Unexpected AWDL channel accepted: $invalid"
}
foreach ($name in 'Assert-SessionInputs','Get-DedicatedCard','Get-ReadyInterface',
        'Assert-ConfirmedStop','Assert-RestartAllowed','Request-SessionStop','Complete-Session','Start-TimedSession') {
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
$stdoutStop = 'Radio STOP confirmed: stopped=1 quiescent=1 ready=0.'
$stderrStop = 'Radio STOP reply: result=0 error=0 stop_error=0 stopped=1 quiescent=1 ready=0 stage=12 attempted=1 published=1 inflight=0'
foreach ($case in 'complete','interrupted','radio-error','daemon-error','radio-timeout','daemon-timeout',
        'bad-stdout','bad-stderr','adapter-error') {
    $folder = (New-Item -ItemType Directory -Path (Join-Path ([IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString('N')))).FullName
    try {
        $radio = New-FakeProcess 'radio'
        $daemon = New-FakeProcess 'daemon'
        $stdout = $stdoutStop
        $stderr = $stderrStop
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

# Exercise the startup loop with simulated helpers and real redirected log fixtures.
function Assert-BundleFiles {}
function Assert-RadioAvailable {}
function Get-DedicatedCard { $device }
function Get-ReadyInterface { if ($case -ne 'no-interface') { 5 } }
function Start-Process($FilePath, $ArgumentList, $RedirectStandardOutput, $RedirectStandardError,
        $WorkingDirectory, $WindowStyle, [switch]$PassThru) {
    if ($FilePath -eq "$WorkingDirectory\winawdl_mt7925.exe") {
        $run.Folder = $WorkingDirectory
        $run.Args = $ArgumentList
        $run.Radio = New-FakeProcess 'radio'
        [IO.File]::WriteAllLines($RedirectStandardOutput, @('Local radio initialized', $stdoutStop))
        [IO.File]::WriteAllText($RedirectStandardError, "$stderrStop" + [Environment]::NewLine)
        return $run.Radio
    }
    if ($FilePath -ne "$WorkingDirectory\awdld.exe") { throw 'Unexpected executable' }
    $run.DaemonArgs = $ArgumentList -join ' '
    $run.Daemon = New-FakeProcess 'daemon'
    $line = switch ($case) {
        'station' { $marker }
        'station44' { $marker }
        'station149' { $marker }
        'no-interface' { $marker }
        'prefix' { "error: $marker" }
        'suffix' { "$marker failed" }
        'case' { $marker.ToLowerInvariant() }
        'stdout' { [IO.File]::AppendAllText("$WorkingDirectory\radio.log", $marker) }
    }
    if ($line) { [IO.File]::AppendAllText("$WorkingDirectory\radio.err", $line) }
    return $run.Daemon
}
function Start-Sleep {
    $run.Polls++
    if ($run.Polls -eq 2 -and $case -eq 'delayed') { [IO.File]::AppendAllText("$($run.Folder)\radio.err", $marker) }
    if ($run.Polls -ge 3) { Request-SessionStop $run.Folder }
}

$marker = 'MT7925 station context ready (unassociated)'
$RestartAfterCleanStop = $false
$Seconds = 60
foreach ($case in 'default','station','station44','station149','monitor44','delayed','missing','prefix','suffix','case','stdout','no-interface') {
    $Channel = switch ($case) { 'station149' { '149' } 'station44' { '44' } 'monitor44' { '44' } default { '6' } }
    $StationContext = $case -notin 'default','monitor44'
    $expected = $case -in 'default','station','station44','station149','monitor44','delayed'
    $run = @{ Polls=0; Ready=$null; Station=$false }
    $root = (New-Item -ItemType Directory -Path (Join-Path ([IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString('N')))).FullName
    try {
        [IO.File]::WriteAllText("$root\mock.dat",'x')
        try {
            Start-TimedSession $root $device | ForEach-Object {
                if ($_ -like 'Ready on awdl0,*') { $run.Ready = $run.Polls }
                if ($_ -eq 'Firmware accepted the second station. It is not connected to a router.') { $run.Station = $true }
            }
            if (!$expected) { throw "Unexpected successful session in $case" }
        } catch {
            if ($expected -or $_.Exception.Message -ne 'Session ended before awdl0 was ready.') { throw }
        }
        if ($run.Args -cnotcontains '--fixed-channel' -or ($run.Args -ccontains '--station-context') -ne $StationContext) {
            throw "Wrong radio arguments in $case"
        }
        $i = [array]::IndexOf($run.Args, '--channel')
        $expectedDaemon = "-c $Channel -r -t 54"
        if ($Channel -ne '6') { $expectedDaemon += ' -F' }
        if ($i -lt 0 -or $run.Args[$i + 1] -ne $Channel -or $run.DaemonArgs -cne $expectedDaemon) {
            throw "Radio and daemon must both use channel $Channel in $case"
        }
        if (($null -ne $run.Ready) -ne $expected -or ($case -eq 'delayed' -and $run.Ready -lt 2)) {
            throw "Incorrect link readiness in $case"
        }
        if ($run.Station -ne ($StationContext -and $expected)) { throw "Incorrect station status in $case" }
        if (!$run.Radio.Waited -or !$run.Daemon.Waited -or [IO.File]::Exists("$($run.Folder)\stopped.ok") -ne $expected) {
            throw "Unexpected shutdown in $case"
        }
    } finally {
        foreach ($folder in [IO.Directory]::GetDirectories($root)) {
            foreach ($file in 'stop','radio.log','radio.err','mock.dat','stopped.tmp','stopped.ok') {
                [IO.File]::Delete((Join-Path $folder $file))
            }
            [IO.Directory]::Delete($folder)
        }
        [IO.File]::Delete("$root\current")
        [IO.File]::Delete("$root\mock.dat")
        [IO.Directory]::Delete($root)
    }
}
Write-Output 'Session preflight, station context, interface, shutdown and restart guard tests passed.'
