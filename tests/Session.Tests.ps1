# Offline only. Import specific functions without invoking the top-level commands.
$ErrorActionPreference = 'Stop'
$errorsFound = $null
$tree = [Management.Automation.Language.Parser]::ParseFile(
    "$PSScriptRoot\..\tools\Session.ps1", [ref]$null, [ref]$errorsFound)
if ($errorsFound) { throw ($errorsFound -join ' ') }
$stationSwitch = $tree.ParamBlock.Parameters | Where-Object { $_.Name.VariablePath.UserPath -eq 'StationContext' }
if ($stationSwitch.StaticType -ne [switch] -or $stationSwitch.DefaultValue) { throw 'Expected an opt-in -StationContext switch' }
$managedSwitch = $tree.ParamBlock.Parameters | Where-Object { $_.Name.VariablePath.UserPath -eq 'ManagedStation' }
if ($managedSwitch.StaticType -ne [switch] -or $managedSwitch.DefaultValue) { throw 'Expected an opt-in -ManagedStation switch' }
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
foreach ($name in 'Assert-SessionInputs','Get-SessionCard','Get-ReadyInterface',
        'Assert-ConfirmedStop','Assert-RestartAllowed','Request-SessionStop','Complete-Session','Get-RouterReport',
        'Test-StationWatcher','Assert-RadioAvailable','New-DockEvent','Start-TimedSession','Start-DockSession') {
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
function Get-CimInstance($ClassName,$Filter) {
    if ($ClassName -eq 'Win32_Process') { return $watcherDetails }
    [pscustomobject]@{ Started=$true; PathName='test' }
}
function Get-Process { $helperProcesses }
function Get-FileHash { [pscustomobject]@{ Hash=$installedDigest } }
function Get-SessionAdapters {
    if ($case -eq 'adapter-error') { throw 'adapter failure' }
    if ($linkPresent) { [pscustomobject]@{Name='awdl0'; Status='Up'; InterfaceGuid=$linkGuid; ifIndex=5} }
}
function Get-NetIPAddress { $ipRows }

$DriverHash = $RadioHash = $DaemonHash = $installedDigest = 'a'*64
$ManagedStation = $false
$Bundle = 'mock'
$Country = 'br'
Assert-SessionInputs
$Action = 'Dock'
Assert-Rejected { Assert-SessionInputs } '-Action Dock requires -ManagedStation'
$Action = 'Start'
$watcherDetails = [pscustomobject]@{
    CommandLine='"C:\Trial\winawdl_mt7925.exe" --watch-windows-station --seconds 600'
    ExecutablePath='C:\Trial\winawdl_mt7925.exe'
}
$helperProcesses = @([pscustomobject]@{ ProcessName='winawdl_mt7925'; Id=5; HasExited=$false })
Assert-Rejected { Assert-RadioAvailable } 'An AWDL helper'
$ManagedStation = $true
Assert-RadioAvailable
$installedDigest = 'b'*64
Assert-Rejected { Assert-RadioAvailable } 'An AWDL helper'
$installedDigest = $RadioHash
$watcherDetails.CommandLine += ' --run'
Assert-Rejected { Assert-RadioAvailable } 'An AWDL helper'
$Action = 'Dock'
Assert-Rejected { Assert-RadioAvailable } 'An AWDL helper'
Assert-RadioAvailable $helperProcesses[0]
$helperProcesses = @()
$Action = 'Start'
$ManagedStation = $false

# Use random event names so this exercises Windows synchronization without
# sending requests to an installed controller.
$prefix = 'Local\RustyFiles.MT7925.Test.' + [guid]::NewGuid().ToString('N')
$signal = New-DockEvent 'Attach' 'AutoReset' $true $prefix
try {
    $modify = [Security.AccessControl.EventWaitHandleRights]::Modify
    $peer = if ($PSVersionTable.PSEdition -eq 'Desktop') {
        [Threading.EventWaitHandle]::OpenExisting("$prefix.Attach",$modify)
    } else { [Threading.EventWaitHandleAcl]::OpenExisting("$prefix.Attach",$modify) }
    try {
        $null = $peer.Set()
        if (!$signal.WaitOne(0) -or $signal.WaitOne(0)) { throw 'Invalid auto-reset command event' }
    } finally { $peer.Dispose() }
    try {
        (New-DockEvent 'Attach' 'AutoReset' $true $prefix).Dispose()
        throw 'A second controller adopted the existing event.'
    } catch {
        if ($_.Exception.InnerException -isnot [UnauthorizedAccessException] -and
            $_.Exception.Message -notlike '*already exists*') { throw }
    }
} finally { $signal.Dispose() }

$StationFirst = $true
Assert-Rejected { Assert-SessionInputs } '-StationFirst requires -StationContext'
$StationFirst = $false
$CheckAwdlPause = $true
Assert-Rejected { Assert-SessionInputs } '-CheckAwdlPause requires -StationContext'
$CheckAwdlPause = $false
$Country = 'B R'
Assert-Rejected { Assert-SessionInputs } 'two-letter'
$Country = 'BR'
$RouterSsid = 'Home'
$StationContext = $false
Assert-Rejected { Assert-SessionInputs } 'requires -StationContext'
$StationContext = $true
$Match5GHz = $true
$Channel = '44'
Assert-Rejected { Assert-SessionInputs } 'default channel 6'
$Channel = '6'
Assert-SessionInputs
$Match5GHz = $false
$RouterSsid = ([string][char]0xe9)*16
Assert-SessionInputs
$RouterSsid += 'x'
Assert-Rejected { Assert-SessionInputs } '1 to 32'
$RouterSsid = 'a' + [char]0 + 'b'
Assert-Rejected { Assert-SessionInputs } 'no NUL'
$RouterSsid = $null
$RadioHash = 'not-a-digest'
Assert-Rejected { Assert-SessionInputs } 'SHA-256'
$RadioHash = 'a'*64
$ManagedStation = $true
$StationContext = $false
$Country = $null
Assert-Rejected { Assert-SessionInputs } 'requires channel 44 or 149'
$Channel = '149'
Assert-SessionInputs
$RestartAfterCleanStop = $true
Assert-Rejected { Assert-SessionInputs } 'installed station configuration'
$RestartAfterCleanStop = $false
$ManagedStation = $false

$device = 'PCI\VEN_14C3&DEV_7925&SUBSYS_60001A3B&REV_00\test'
$devices = [pscustomobject]@{ InstanceId=$device; Class='System'; Status='OK' }
$bindingName = 'mt7925_bringup'
if ((Get-SessionCard) -ne $device) { throw 'Lost the dedicated card' }
$bindingName = 'other'
Assert-Rejected { Get-SessionCard } 'trusted driver'
$bindingName = 'mt7925_bringup'
$installedDigest = 'b'*64
Assert-Rejected { Get-SessionCard } 'trusted driver'
$devices = @($devices,$devices)
Assert-Rejected { Get-SessionCard } 'one dedicated'
$ManagedStation = $true
$devices = [pscustomobject]@{ InstanceId=$device; Class='Net'; Status='OK' }
$installedDigest = $DriverHash
Assert-Rejected { Get-SessionCard } 'trusted driver'
$bindingName = 'mt7925_wificx'
if ((Get-SessionCard) -ne $device) { throw 'Lost the managed Wi-Fi station' }
$ManagedStation = $false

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
$stdoutDetach = 'Radio DETACH confirmed: monitor=off station=running.'
$stderrDetach = 'Radio DETACH reply: result=0 error=0 stop_error=0 stopped=0 quiescent=0 ready=0 stage=12 attempted=1 published=1 inflight=2'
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
function Get-SessionCard { $device }
function Get-ReadyInterface { if ($case -ne 'no-interface') { 5 } }
function Start-Process($FilePath, $ArgumentList, $RedirectStandardOutput, $RedirectStandardError,
        $WorkingDirectory, $WindowStyle, [switch]$PassThru) {
    if ($FilePath -eq "$WorkingDirectory\winawdl_mt7925.exe") {
        $run.Folder = $WorkingDirectory
        $run.Args = $ArgumentList
        if (($ArgumentList -ccontains '--check-router') -ne [bool]$RouterSsid) { throw 'Unexpected router flag' }
        if (($ArgumentList -ccontains '--match-5ghz') -ne $Match5GHz) { throw 'Unexpected router channel selection' }
        if (($ArgumentList -ccontains '--managed-station') -ne $ManagedStation) { throw 'Unexpected managed mode' }
        if ($ManagedStation -and ($ArgumentList -ccontains '--firmware' -or $ArgumentList -ccontains '--country')) {
            throw 'Managed AWDL must use the existing firmware and regulatory configuration'
        }
        if ($RouterSsid -and ($env:AWDL_ROUTER_SSID -cne $RouterSsid -or ($ArgumentList -join ' ').Contains($RouterSsid))) {
            throw 'Expected the test SSID in the radio environment only'
        }
        if ($case -eq 'launch-error') { throw 'Mock launch error' }
        $run.Radio = New-FakeProcess 'radio'
        $lines = @()
        if ($Match5GHz) {
            $lines += "MT7925 router primary $beaconChannel"
            $lines += "MT7925 fixed channel $expectedChannel"
        }
        $finish = if ($ManagedStation) { $stdoutDetach } else { $stdoutStop }
        $detail = if ($ManagedStation) { $stderrDetach } else { $stderrStop }
        [IO.File]::WriteAllLines($RedirectStandardOutput, ($lines + @('Local radio initialized', $finish)))
        [IO.File]::WriteAllText($RedirectStandardError, "$detail" + [Environment]::NewLine)
        return $run.Radio
    }
    if ($FilePath -ne "$WorkingDirectory\awdld.exe") { throw 'Unexpected executable' }
    if ($env:AWDL_ROUTER_SSID -cne $initialSsid) { throw 'Router name leaked to daemon' }
    $run.DaemonArgs = $ArgumentList -join ' '
    $run.Daemon = New-FakeProcess 'daemon'
    $line = switch ($case) {
        'managed' { 'MT7925 AWDL monitor attached to Windows Wi-Fi' }
        'station' { $marker }
        'station-first' { "$bootMarker" + [Environment]::NewLine + $marker }
        'station-first-missing' { $marker }
        'pause' { "$pauseMarker" + [Environment]::NewLine + $marker }
        'pause-missing' { $marker }
        'station44' { $marker }
        'station149' { $marker }
        'router' { $profileResult }
        'match44' { $profileResult.Replace('group=ccmp','group=tkip').Replace('dbm=-55','dbm=unknown') }
        'match149' { "$marker" + [Environment]::NewLine + 'MT7925 router check ambiguous beacons=2' }
        'match36' { "$marker" + [Environment]::NewLine + 'MT7925 router check off-channel beacons=0' }
        'unseen' { "$marker" + [Environment]::NewLine + 'MT7925 router check unseen beacons=0' }
        'absent-report' { $marker }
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
$bootMarker = 'MT7925 station booted with the AWDL monitor off'
$pauseMarker = 'MT7925 AWDL monitor paused and resumed on the same station channel'
$profileResult = @($marker,'MT7925 router check matched beacons=25',
    'MT7925 router profile interval=100 dtim=2 dbm=-55 privacy=1 rsn=1 group=ccmp pairwise-ccmp=1 psk=1 sae=0 pmf-capable=1 pmf-required=1') -join [Environment]::NewLine
$RestartAfterCleanStop = $false
$Seconds = 60
$Country = 'BR'
$initialSsid = $env:AWDL_ROUTER_SSID
foreach ($case in 'default','managed','managed-missing','station','station-first','station-first-missing','pause','pause-missing','station44','station149','monitor44','delayed','missing','prefix','suffix','case','stdout','no-interface','router','unseen','absent-report','launch-error','match44','match149','match36','match-error') {
    $ManagedStation = $case -in 'managed','managed-missing'
    $Channel = switch ($case) { 'station149' { '149' } 'managed' { '149' } 'managed-missing' { '149' } 'station44' { '44' } 'monitor44' { '44' } default { '6' } }
    $StationContext = $case -notin 'default','monitor44','managed','managed-missing'
    $StationFirst = $case -in 'station-first','station-first-missing'
    $CheckAwdlPause = $case -in 'pause','pause-missing'
    $Match5GHz = $case -like 'match*'
    $beaconChannel = switch ($case) { 'match44' { '44' } 'match149' { '149' } 'match36' { '36' } 'match-error' { '44' } }
    $expectedChannel = if ($case -in 'match44','match149') { $beaconChannel } else { $Channel }
    $RouterSsid = if ($Match5GHz -or $case -in 'router','unseen','absent-report','launch-error') { 'Home 5G "office" & test' }
    $expected = $case -in 'default','managed','station','station-first','pause','station44','station149','monitor44','delayed','router','unseen','absent-report','match44','match149','match36'
    $run = @{ Polls=0; Ready=$null; Station=$false }
    $root = (New-Item -ItemType Directory -Path (Join-Path ([IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString('N')))).FullName
    try {
        [IO.File]::WriteAllText("$root\mock.dat",'x')
        try {
            Start-TimedSession $root $device | ForEach-Object {
                if ($_ -like 'Ready on awdl0,*') { $run.Ready = $run.Polls }
                if ($_ -like 'Router check*') { $run.Router = $_ }
                if ($_ -eq 'Firmware accepted the second station. It is not connected to a router.') { $run.Station = $true }
            }
            if (!$expected -or $case -eq 'absent-report') { throw "Unexpected successful session in $case" }
        } catch {
            if ($case -eq 'match-error' -and $_.Exception.Message -eq 'The router and radio channel results disagree.') {
                if ($run.Daemon -or !$run.Radio.Waited) { throw 'Bad channel did not stop before daemon startup' }
                continue
            }
            if ($case -eq 'launch-error' -and $_.Exception.Message -eq 'Mock launch error') {
                if ($env:AWDL_ROUTER_SSID -cne $initialSsid) { throw 'Name left behind after failure' }
                continue
            }
            if ($case -eq 'absent-report') {
                if ($_.Exception.Message -ne 'Missing or conflicting router check result.') { throw }
            } elseif ($expected -or $_.Exception.Message -ne 'Session ended before awdl0 was ready.') { throw }
        }
        if ($case -eq 'router' -and $run.Router -notlike '*(25 beacons)*Group cipher CCMP. Pairwise CCMP yes. PSK yes. SAE no. Protected management frames required.*-55 dBm*DTIM period 2.*No connection attempted.') {
            throw 'Missing selected network result'
        }
        if ($case -eq 'match44' -and $run.Router -notlike '*channel 44*Group cipher TKIP. Pairwise CCMP yes.*Signal unavailable.*') {
            throw 'Mixed cipher report missing'
        }
        if ($case -eq 'match36' -and $run.Router -notlike '*No shared 5 GHz channel*') { throw 'Incorrect fallback attribution' }
        if ($case -eq 'unseen' -and $run.Router -notlike '*(0 beacons)*No matching beacon*') {
            throw 'Missing negative result'
        }
        if (!$RouterSsid -and $run.Router) { throw 'Unexpected router output' }
        if (($run.Args -ccontains '--fixed-channel') -eq $ManagedStation -or ($run.Args -ccontains '--station-context') -ne $StationContext -or
            ($run.Args -ccontains '--station-first') -ne $StationFirst -or
            ($run.Args -ccontains '--check-awdl-pause') -ne $CheckAwdlPause) {
            throw "Wrong radio arguments in $case"
        }
        $i = [array]::IndexOf($run.Args, '--channel')
        $expectedDaemon = "-c $expectedChannel -r -t 54"
        if ($expectedChannel -ne '6') { $expectedDaemon += ' -F' }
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
        if ($case -eq 'managed') {
            Assert-ConfirmedStop $run.Folder $true
            Assert-Rejected { Assert-RestartAllowed $run.Folder $device } 'complete STOP'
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

# Simulate two attach and detach requests while the single WLAN observer
# stays alive. A mocked process never opens an adapter.
function New-DockEvent($Role, $Mode, $AllowSignal) {
    $event = [pscustomobject]@{ Role=$Role; Pending=$false; Disposed=$false }
    $event | Add-Member ScriptMethod 'WaitOne' {
        if ($this.Role -eq 'Attach') { return $dock.Attempts -lt 2 }
        $signal = $this.Pending
        $this.Pending = $false
        return $signal
    }
    $event | Add-Member ScriptMethod 'Set' { $this.Pending = $true; return $true }
    $event | Add-Member ScriptMethod 'Reset' { $this.Pending = $false; return $true }
    $event | Add-Member ScriptMethod 'Dispose' { $this.Disposed = $true }
    $dock[$Role] = $event
    return $event
}
function Start-Process($FilePath, $ArgumentList, $WorkingDirectory, $WindowStyle, [switch]$PassThru,
    $RedirectStandardOutput, $RedirectStandardError) {
    if ($FilePath -ne "$WorkingDirectory\winawdl_mt7925.exe" -or $ArgumentList[0] -ne '--watch-windows-station' -or
        $ArgumentList -contains '--managed-station' -or $dock.Watcher) { throw 'Expected one independent WLAN observer' }
    $dock.Folder = $WorkingDirectory
    $proc = New-FakeProcess 'watcher'
    $proc | Add-Member NoteProperty HasExited $false
    $proc | Add-Member NoteProperty Handle 1
    $proc | Add-Member ScriptMethod 'Dispose' { $dock.Disposed = $true }
    $dock.Watcher = $proc
    return $proc
}
function Start-TimedSession($Source, $Device, $OwnedWatcher, $Duration, $StopRequested) {
    if ($OwnedWatcher -ne $dock.Watcher -or $OwnedWatcher.Waited -or !$dock.Active.Pending -or $Duration -lt 1) {
        throw 'Expected a live WLAN observer across AirDrop sessions'
    }
    $dock.Attempts++
    $dock.Detach.Pending = $true
    if (!(& $StopRequested)) { throw 'No stop requested for the active AirDrop session' }
    if ($dock.Attempts -eq 2) { $OwnedWatcher.HasExited = $true }
}

$dock = @{ Attempts=0 }
$Seconds = 10
$root = (New-Item -ItemType Directory -Path (Join-Path ([IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString('N')))).FullName
try {
    [IO.File]::WriteAllText("$root\winawdl_mt7925.exe",'mock')
    $RadioHash = $installedDigest = (Microsoft.PowerShell.Utility\Get-FileHash -LiteralPath "$root\winawdl_mt7925.exe").Hash
    Start-DockSession $root $device | Out-Null
    if ($dock.Attempts -ne 2 -or !$dock.Watcher.Waited -or !$dock.Disposed -or
        !$dock.Active.Disposed -or !$dock.Attach.Disposed -or !$dock.Detach.Disposed -or
        [IO.File]::Exists("$($dock.Folder)\winawdl_mt7925.exe")) {
        throw 'Dock did not independently clean up the AirDrop sessions and WLAN observer'
    }
} finally {
    foreach ($folder in [IO.Directory]::GetDirectories($root)) {
        foreach ($file in 'stop','winawdl_mt7925.exe') { [IO.File]::Delete((Join-Path $folder $file)) }
        [IO.Directory]::Delete($folder)
    }
    [IO.File]::Delete("$root\winawdl_mt7925.exe")
    [IO.Directory]::Delete($root)
}
Write-Output 'Dock attach, detach and independent WLAN observer lifetime tests passed.'
