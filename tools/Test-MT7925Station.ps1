# Read-only station check. An optional single TCP connection must use the
# matching MT7925 Wi-Fi interface even if Ethernet is online.
[CmdletBinding()]
param(
    [System.Net.IPAddress] $TargetIPv4,
    [ValidateRange(1,65535)][int] $TargetPort = 443,
    [ValidateRange(250,10000)][int] $TimeoutMilliseconds = 3000
)

$ErrorActionPreference = 'Stop'
$subsystem = 'PCI\VEN_14C3&DEV_7925&SUBSYS_60001A3B&REV_00\*'
$cards = @(Get-PnpDevice -PresentOnly | Where-Object { $_.InstanceId -like $subsystem })
if ($cards.Count -ne 1) {
    [pscustomobject]@{ ManagedStation = $false; StationIPv4 = $false; BoundProbe = $null; Detail = 'Expected one supported MT7925.' }
    return
}

$card = $cards[0]
$adapters = @(Get-CimInstance -Namespace root/StandardCimv2 -ClassName MSFT_NetAdapter |
    Where-Object { $_.PnPDeviceID -eq $card.InstanceId -and $_.HardwareInterface -and $_.NdisPhysicalMedium -eq 9 })
if ($card.Status -ne 'OK' -or $cards[0].Class -ne 'Net' -or $adapters.Count -ne 1) {
    [pscustomobject]@{ ManagedStation = $false; StationIPv4 = $false; BoundProbe = $null; Detail = 'The MT7925 has no healthy Windows-managed Wi-Fi interface.' }
    return
}

$index = [int]$adapters[0].InterfaceIndex
$station = Get-NetAdapter -InterfaceIndex $index
$local = @(Get-NetIPAddress -InterfaceIndex $index -AddressFamily IPv4 -AddressState Preferred -ErrorAction SilentlyContinue |
    Where-Object { !$_.SkipAsSource -and $_.IPAddress -notmatch '^(169\.254\.|127\.|0\.)' } |
    Sort-Object @{Expression = { $_.PrefixOrigin -ne 'Dhcp' }}, IPAddress)
$route = @(Get-NetRoute -InterfaceIndex $index -AddressFamily IPv4 -DestinationPrefix '0.0.0.0/0' -ErrorAction SilentlyContinue)
$ready = $station.Status -eq 'Up' -and $local.Count -gt 0 -and $route.Count -gt 0
$connected = $null
if ($TargetIPv4 -and $ready) {
    if ($TargetIPv4.AddressFamily -ne [System.Net.Sockets.AddressFamily]::InterNetwork -or
        [System.Net.IPAddress]::IsLoopback($TargetIPv4) -or $TargetIPv4.Equals([System.Net.IPAddress]::Any)) {
        throw 'Provide one reachable non-loopback IPv4 address on a test service you control.'
    }
    $source = [System.Net.IPAddress]::Parse($local[0].IPAddress)
    $socket = [System.Net.Sockets.Socket]::new(
        [System.Net.Sockets.AddressFamily]::InterNetwork,
        [System.Net.Sockets.SocketType]::Stream,
        [System.Net.Sockets.ProtocolType]::Tcp
    )
    try {
        # IP_UNICAST_IF is Winsock IPv4 option 31 and takes an index in network byte order.
        # Set both the interface and source address. Binding an address alone is insufficient.
        $socket.SetSocketOption([System.Net.Sockets.SocketOptionLevel]::IP,
            [System.Net.Sockets.SocketOptionName]31, [System.Net.IPAddress]::HostToNetworkOrder($index))
        $socket.Bind([System.Net.IPEndPoint]::new($source, 0))
        try {
            $task = $socket.ConnectAsync($TargetIPv4, $TargetPort)
            $connected = $task.Wait($TimeoutMilliseconds) -and $socket.Connected -and $socket.LocalEndPoint.Address.Equals($source)
        } catch [System.AggregateException] {
            $connected = $false
        }
    } finally {
        $socket.Dispose()
    }
}

[pscustomobject]@{
    ManagedStation = $true
    StationIPv4 = $ready
    BoundProbe = $connected
    InterfaceIndex = $index
    Detail = if ($ready) { 'Windows has a managed MT7925 IPv4 route.' } else { 'The MT7925 has no active managed IPv4 route.' }
}
