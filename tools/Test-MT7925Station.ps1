# Read-only MT7925 station and same-card AirDrop checks.
[CmdletBinding(DefaultParameterSetName='Station')]
param(
    [Parameter(ParameterSetName='Station')]
    [Parameter(Mandatory,ParameterSetName='Transfer')]
    [System.Net.IPAddress] $TargetIPv4,
    [ValidateRange(1,65535)][int] $TargetPort = 443,
    [ValidateRange(250,10000)][int] $TimeoutMilliseconds = 3000,
    [Parameter(ParameterSetName='Station')]
    [Parameter(Mandatory,ParameterSetName='Transfer')]
    [ValidatePattern('\A[0-9a-fA-F]{64}\z')][string] $DriverHash,
    [Parameter(Mandatory,ParameterSetName='Transfer')][string] $ReceivedFile,
    [Parameter(Mandatory,ParameterSetName='Transfer')]
    [ValidatePattern('\A[0-9a-fA-F]{64}\z')][string] $FileHash,
    [Parameter(ParameterSetName='Transfer')][ValidateRange(10,180)][int] $Seconds = 90
)

$ErrorActionPreference = 'Stop'

function Get-ManagedStation([string] $ExpectedDriverHash) {
    $cards = @(Get-PnpDevice -PresentOnly | Where-Object {
        $_.InstanceId -like 'PCI\VEN_14C3&DEV_7925&SUBSYS_60001A3B&REV_00\*'
    })
    if ($cards.Count -ne 1 -or $cards[0].Status -ne 'OK' -or $cards[0].Class -ne 'Net') {
        return [pscustomobject]@{ ManagedStation=$false; StationIPv4=$false; Detail='Expected one healthy network-class MT7925.' }
    }
    $id = $cards[0].InstanceId
    $binding = Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_Service
    $driver = Get-CimInstance -ClassName Win32_SystemDriver -Filter "Name='mt7925_wificx'"
    if ($binding.Data -ne 'mt7925_wificx' -or !$driver.Started -or
        ($ExpectedDriverHash -and (Get-FileHash -LiteralPath $driver.PathName -Algorithm SHA256).Hash -ne $ExpectedDriverHash)) {
        return [pscustomobject]@{ ManagedStation=$false; StationIPv4=$false; Detail='The matching managed MT7925 driver is not running.' }
    }
    $adapters = @(Get-CimInstance -Namespace root/StandardCimv2 -ClassName MSFT_NetAdapter |
        Where-Object { $_.PnPDeviceID -eq $id -and $_.HardwareInterface -and $_.NdisPhysicalMedium -eq 9 })
    if ($adapters.Count -ne 1 -or $adapters[0].InterfaceIndex -le 0) {
        return [pscustomobject]@{ ManagedStation=$false; StationIPv4=$false; Detail='The managed driver did not expose one Windows Wi-Fi interface.' }
    }
    $index = [int]$adapters[0].InterfaceIndex
    $station = Get-NetAdapter -InterfaceIndex $index
    $local = @(Get-NetIPAddress -InterfaceIndex $index -AddressFamily IPv4 -AddressState Preferred -ErrorAction SilentlyContinue |
        Where-Object { !$_.SkipAsSource -and $_.IPAddress -notmatch '^(169\.254\.|127\.|0\.)' } |
        Sort-Object @{Expression = { $_.PrefixOrigin -ne 'Dhcp' }}, IPAddress)
    $route = @(Get-NetRoute -InterfaceIndex $index -AddressFamily IPv4 -DestinationPrefix '0.0.0.0/0' -ErrorAction SilentlyContinue)
    $ready = $station.Status -eq 'Up' -and $local.Count -gt 0 -and $route.Count -gt 0
    $source = if ($ready) { [ipaddress]$local[0].IPAddress }
    [pscustomobject]@{
        ManagedStation=$true; StationIPv4=$ready; InterfaceIndex=$index; Source=$source
        Detail=if ($ready) { 'Windows has a managed MT7925 IPv4 route.' } else { 'The MT7925 has no active managed IPv4 route.' }
    }
}

function Test-BoundTcp([int] $Index, [ipaddress] $Source, [ipaddress] $Target, [int] $Port, [int] $Timeout) {
    if ($Index -le 0 -or $Index -gt 0xffffff) { return $false }
    $socket = [System.Net.Sockets.Socket]::new(
        [System.Net.Sockets.AddressFamily]::InterNetwork, [System.Net.Sockets.SocketType]::Stream,
        [System.Net.Sockets.ProtocolType]::Tcp)
    $completion = $null
    try {
        # IP_UNICAST_IF takes a nonzero interface index in network byte order.
        $socket.SetSocketOption([System.Net.Sockets.SocketOptionLevel]::IP,
            [System.Net.Sockets.SocketOptionName]31, [ipaddress]::HostToNetworkOrder($Index))
        $socket.Bind([System.Net.IPEndPoint]::new($Source, 0))
        # This overload also exists in Windows PowerShell's .NET Framework.
        $pending = $socket.BeginConnect([Net.IPEndPoint]::new($Target,$Port),$null,$null)
        $completion = $pending.AsyncWaitHandle
        if (!$completion.WaitOne($Timeout)) { return $false }
        $socket.EndConnect($pending)
        return $socket.Connected -and $socket.LocalEndPoint.Address.Equals($Source)
    } catch [System.Net.Sockets.SocketException] {
        return $false
    } finally {
        $socket.Dispose()
        if ($completion) { $completion.Dispose() }
    }
}

function Get-ManagedAirDropLink($Root = (Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'AWDL-Windows')) {
    $adapterGuid = [guid]'2be941ea-a750-450a-ba41-fdd8df0870b6'
    $links = @(Get-NetAdapter -IncludeHidden | Where-Object {
        $_.Name -eq 'awdl0' -or ([string]$_.InterfaceGuid).Trim('{}') -eq $adapterGuid.ToString()
    })
    if ($links.Count -ne 1 -or $links[0].Name -ne 'awdl0' -or [guid]$links[0].InterfaceGuid -ne $adapterGuid -or
        $links[0].Status -ne 'Up') { throw 'Expected the independent awdl0 link to be ready.' }
    $index = $links[0].ifIndex
    $ip = @(Get-NetIPAddress -InterfaceIndex $index -AddressFamily IPv6 -AddressState Preferred |
        Where-Object { !$_.SkipAsSource -and $_.PrefixLength -eq 64 })
    if ($ip.Count -ne 1) {
        throw 'The independent awdl0 link has no unique IPv6 link-local source.'
    }
    $address = [ipaddress]$ip[0].IPAddress
    $bytes = $address.GetAddressBytes()
    if (!$address.IsIPv6LinkLocal -or $bytes[11] -ne 255 -or $bytes[12] -ne 254) {
        throw 'The awdl0 address does not match the bridge format.'
    }

    # A different provider can use the same alias. Require the two live
    # helpers staged by Session.ps1 and its managed attach confirmation.
    $token = [IO.File]::ReadAllText((Join-Path $Root 'current'))
    if ($token -notmatch '\A[0-9a-f]{32}\z') { throw 'Invalid managed bridge session.' }
    $folder = Join-Path $Root $token
    $processes = @(Get-CimInstance -ClassName Win32_Process -Filter "Name='winawdl_mt7925.exe' OR Name='awdld.exe'")
    $radio = @($processes | Where-Object { $_.ExecutablePath -eq "$folder\winawdl_mt7925.exe" })
    $daemon = @($processes | Where-Object { $_.ExecutablePath -eq "$folder\awdld.exe" })
    if ($radio.Count -ne 1 -or $daemon.Count -ne 1 -or
        !(Select-String -LiteralPath "$folder\radio.err" -Pattern '^MT7925 AWDL monitor attached to Windows Wi-Fi$' -Quiet)) {
        throw 'The active AWDL session is not the MT7925 managed bridge.'
    }
    $stats = Get-NetAdapterStatistics -Name 'awdl0'
    if ($null -eq $stats.ReceivedUnicastBytes) { throw 'AWDL receive counters are unavailable.' }
    [pscustomobject]@{
        Key="$token/$($radio[0].ProcessId)/$($daemon[0].ProcessId)/$index"
        InterfaceIndex=$index; ReceivedBytes=[uint64]$stats.ReceivedUnicastBytes
    }
}

function Get-CoexistenceSample {
    $before = Get-ManagedAirDropLink
    $station = Get-ManagedStation $DriverHash
    if (!$station.ManagedStation -or !$station.StationIPv4 -or $station.InterfaceIndex -eq $before.InterfaceIndex) {
        throw 'The managed MT7925 Wi-Fi route is unavailable.'
    }
    if (!(Test-BoundTcp $station.InterfaceIndex $station.Source $TargetIPv4 $TargetPort $TimeoutMilliseconds)) {
        throw 'The TCP probe bound to the MT7925 failed.'
    }
    $after = Get-ManagedAirDropLink
    if ($after.Key -ne $before.Key -or $after.ReceivedBytes -lt $before.ReceivedBytes) {
        throw 'The AirDrop link changed during the Wi-Fi probe.'
    }
    [pscustomobject]@{ LinkKey=$after.Key; ReceivedBytes=$after.ReceivedBytes; InterfaceIndex=$station.InterfaceIndex }
}

function Test-ReceivedAirDropFile([string] $Path, [string] $ExpectedHash) {
    $file = Get-Item -LiteralPath $Path -Force -ErrorAction SilentlyContinue
    if (!$file) { return $false }
    if ($file.PSIsContainer -or $file.Attributes.HasFlag([IO.FileAttributes]::ReparsePoint) -or
        (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash -ne $ExpectedHash) {
        throw 'The received file does not match the test payload.'
    }
    $zone = Get-Content -LiteralPath $Path -Stream Zone.Identifier -TotalCount 8
    if ($zone -notcontains 'ZoneId=3' -or $zone -notcontains 'ReferrerUrl=airdrop://nearby') {
        throw 'The file lacks the AirDrop add-on download mark.'
    }
    return $true
}

function Invoke-CoexistenceTrial([string] $Path, [int] $Duration) {
    $probe = Get-CoexistenceSample
    if (Test-Path -LiteralPath $Path) { throw 'Use an empty destination and send the test file after the trial starts.' }
    Write-Host 'Both interfaces are ready. Send the test file now.'
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $samples = 1
    $lastBytes = $probe.ReceivedBytes
    do {
        $arrived = Test-ReceivedAirDropFile $Path $FileHash
        $current = Get-CoexistenceSample
        $samples++
        if ($current.InterfaceIndex -ne $probe.InterfaceIndex -or $current.LinkKey -ne $probe.LinkKey -or
            $current.ReceivedBytes -lt $lastBytes) { throw 'One of the interfaces changed during the transfer trial.' }
        if ($arrived -and $current.ReceivedBytes -gt $probe.ReceivedBytes) {
            return [pscustomobject]@{ SameCardTransfer=$true; BoundWifiProbes=$samples
                AirDropReceivedBytes=$current.ReceivedBytes-$probe.ReceivedBytes; FileHash=$FileHash }
        }
        $lastBytes = $current.ReceivedBytes
        Start-Sleep -Milliseconds 750
    } while ($clock.Elapsed.TotalSeconds -lt $Duration)
    throw 'The trial expired without a matching AirDrop receipt and Wi-Fi probe.'
}

if ($TargetIPv4 -and ($TargetIPv4.AddressFamily -ne [System.Net.Sockets.AddressFamily]::InterNetwork -or
    [ipaddress]::IsLoopback($TargetIPv4) -or $TargetIPv4.GetAddressBytes()[0] -eq 0 -or $TargetIPv4.GetAddressBytes()[0] -ge 224)) {
    throw 'Provide one reachable unicast IPv4 address on a test service you control.'
}

if ($PSCmdlet.ParameterSetName -eq 'Transfer') {
    if ($ReceivedFile -notmatch '\A[A-Za-z]:\\' -or (Test-Path -LiteralPath $ReceivedFile)) {
        throw 'Supply an absent test file in a local destination.'
    }
    $path = [IO.Path]::GetFullPath($ReceivedFile)
    $parent = Get-Item -LiteralPath ([IO.Path]::GetDirectoryName($path))
    if (!$parent.PSIsContainer -or $parent.Attributes.HasFlag([IO.FileAttributes]::ReparsePoint) -or
        [IO.DriveInfo]::new([IO.Path]::GetPathRoot($path)).DriveType -ne 'Fixed' -or
        [IO.Path]::GetFileName($path).Contains(':')) { throw 'Use a regular local test destination.' }
    Invoke-CoexistenceTrial $path $Seconds
    return
}

$station = Get-ManagedStation $DriverHash
$connected = if ($TargetIPv4 -and $station.StationIPv4) {
    Test-BoundTcp $station.InterfaceIndex $station.Source $TargetIPv4 $TargetPort $TimeoutMilliseconds
}
[pscustomobject]@{
    ManagedStation=$station.ManagedStation; StationIPv4=$station.StationIPv4
    BoundProbe=$connected; InterfaceIndex=$station.InterfaceIndex; Detail=$station.Detail
}
