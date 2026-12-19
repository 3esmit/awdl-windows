# Tests use Windows loopback and synthetic driver, interface and file evidence.
$ErrorActionPreference = 'Stop'
$errorsFound = $null
$tree = [Management.Automation.Language.Parser]::ParseFile(
    "$PSScriptRoot\..\tools\Test-MT7925Station.ps1", [ref]$null, [ref]$errorsFound)
if ($errorsFound) { throw ($errorsFound -join ' ') }
foreach ($node in $tree.EndBlock.Statements) {
    if ($node -is [Management.Automation.Language.FunctionDefinitionAst]) {
        . ([scriptblock]::Create($node.Extent.Text))
    }
}

function Assert-Rejected([scriptblock] $Operation, [string] $Reason) {
    try { & $Operation | Out-Null } catch {
        if ($_.Exception.Message -like "*$Reason*") { return }
        throw
    }
    throw "Expected error containing $Reason"
}

$loopback = [ipaddress]::Loopback
$index = [Net.NetworkInformation.NetworkInterface]::LoopbackInterfaceIndex
$server = [Net.Sockets.TcpListener]::new($loopback, 0)
try {
    $server.Start()
    $port = $server.LocalEndpoint.Port
    if (!(Test-BoundTcp $index $loopback $loopback $port 700)) { throw 'Interface-bound TCP failed.' }
    if (Test-BoundTcp 0 $loopback $loopback $port 700) { throw 'The probe used an unspecified interface.' }
    if (Test-BoundTcp 0xffffff $loopback $loopback $port 700) { throw 'The probe fell back to loopback.' }
    $server.AcceptTcpClient().Dispose()
    if ($server.Pending()) { throw 'An unsuccessful bind still attempted a connection.' }
} finally { $server.Stop() }

$card = 'PCI\VEN_14C3&DEV_7925&SUBSYS_60001A3B&REV_00\test'
function Get-PnpDevice { [pscustomobject]@{ InstanceId=$card; Status='OK'; Class='Net' } }
function Get-PnpDeviceProperty { [pscustomobject]@{ Data=$binding } }
function Get-CimInstance($Namespace, $ClassName, $Filter) {
    switch ($ClassName) {
        'Win32_SystemDriver' { [pscustomobject]@{ Started=$started; PathName=$testDriver } }
        'MSFT_NetAdapter' { [pscustomobject]@{ PnPDeviceID=$card; HardwareInterface=$true; NdisPhysicalMedium=9; InterfaceIndex=19 } }
        'Win32_Process' { $helpers }
    }
}
function Get-NetAdapter($InterfaceIndex, [switch]$IncludeHidden) {
    if ($IncludeHidden) { return $links }
    [pscustomobject]@{ Status='Up' }
}
function Get-NetIPAddress($InterfaceIndex, $AddressFamily, $AddressState, $ErrorAction) {
    if ($AddressFamily -eq 'IPv6') { return [pscustomobject]@{ SkipAsSource=$false; PrefixLength=64; IPAddress=$v6 } }
    [pscustomobject]@{ SkipAsSource=$false; PrefixOrigin='Dhcp'; IPAddress='192.0.2.9' }
}
function Get-NetRoute($InterfaceIndex, $AddressFamily, $DestinationPrefix, $ErrorAction) {
    [pscustomobject]@{ DestinationPrefix='0.0.0.0/0' }
}
function Get-NetAdapterStatistics($Name) {
    [pscustomobject]@{ ReceivedUnicastBytes=8000 }
}

$folder = (New-Item -ItemType Directory -Path (Join-Path ([IO.Path]::GetTempPath()) "mt7925-check-$([guid]::NewGuid().ToString('N'))")).FullName
$token = 'c'*32
$session = Join-Path $folder $token
$testDriver = Join-Path $folder 'driver-fixture'
$payload = Join-Path $folder 'transfer-test.txt'
try {
    [IO.File]::WriteAllText($testDriver, 'synthetic driver bytes')
    $driverHash = (Get-FileHash -LiteralPath $testDriver).Hash
    $started = $true
    $binding = 'mtkwecx'
    if ((Get-ManagedStation).ManagedStation) { throw 'Stock Windows Wi-Fi was accepted as the managed driver.' }
    $binding = 'mt7925_wificx'
    if ((Get-ManagedStation ('b'*64)).ManagedStation) { throw 'The wrong signed driver digest passed.' }
    $started = $false
    if ((Get-ManagedStation $driverHash).ManagedStation) { throw 'A stopped driver passed.' }
    $started = $true
    $station = Get-ManagedStation $driverHash
    if (!$station.ManagedStation -or !$station.StationIPv4 -or $station.InterfaceIndex -ne 19) {
        throw 'The expected managed station did not pass.'
    }

    $null = New-Item -ItemType Directory -Path $session
    [IO.File]::WriteAllText((Join-Path $folder 'current'), $token)
    [IO.File]::WriteAllText((Join-Path $session 'radio.err'), "MT7925 AWDL monitor attached to Windows Wi-Fi`r`n")
    $links = @([pscustomobject]@{ Name='awdl0'; InterfaceGuid='2be941ea-a750-450a-ba41-fdd8df0870b6'; Status='Up'; ifIndex=5 })
    $v6 = 'fe80::1234:56ff:fe78:9abc'
    $helpers = @([pscustomobject]@{ ExecutablePath="$session\winawdl_mt7925.exe"; ProcessId=21 })
    Assert-Rejected { Get-ManagedAirDropLink $folder } 'not the MT7925 managed bridge'
    $helpers += [pscustomobject]@{ ExecutablePath="$session\awdld.exe"; ProcessId=22 }
    if ((Get-ManagedAirDropLink $folder).Key -ne "$token/21/22/5") { throw 'The managed bridge was misidentified.' }
    [IO.File]::WriteAllText((Join-Path $session 'radio.err'), 'Dedicated mode')
    Assert-Rejected { Get-ManagedAirDropLink $folder } 'not the MT7925 managed bridge'

    function Get-CoexistenceSample {
        $script:sample++
        if ($sample -eq 2) {
            [IO.File]::Copy($testDriver, $payload)
            Set-Content -LiteralPath $payload -Stream Zone.Identifier -Value '[ZoneTransfer]','ZoneId=3','ReferrerUrl=airdrop://nearby'
        }
        $key = if ($sample -gt 1 -and $changed) { 'restarted' } else { 'original' }
        [pscustomobject]@{ LinkKey=$key; ReceivedBytes=(1000*$sample); InterfaceIndex=19 }
    }
    $FileHash = $driverHash
    $sample = 0
    $changed = $false
    $result = Invoke-CoexistenceTrial $payload 5
    if (!$result.SameCardTransfer -or $result.BoundWifiProbes -ne 3) { throw 'The fixture did not prove both probes around receipt.' }
    Assert-Rejected { Invoke-CoexistenceTrial $payload 5 } 'empty destination'
    Assert-Rejected { Test-ReceivedAirDropFile $payload ('a'*64) } 'does not match'
    Set-Content -LiteralPath $payload -Stream Zone.Identifier -Value 'ZoneId=3'
    Assert-Rejected { Test-ReceivedAirDropFile $payload $FileHash } 'lacks the AirDrop'
    [IO.File]::Delete($payload)
    $sample = 0
    $changed = $true
    Assert-Rejected { Invoke-CoexistenceTrial $payload 5 } 'interfaces changed'
} finally {
    foreach ($path in $payload,$testDriver,(Join-Path $folder 'current'),(Join-Path $session 'radio.err')) {
        [IO.File]::Delete($path)
    }
    if ([IO.Directory]::Exists($session)) { [IO.Directory]::Delete($session) }
    [IO.Directory]::Delete($folder)
}
'Managed driver identity, interface-bound TCP, live bridge and receipt evidence tests passed.'
