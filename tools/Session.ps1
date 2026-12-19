# Standalone, bounded AWDL session. See docs/session.md for the prerequisites.
[CmdletBinding()]
param(
    [ValidateSet('Check','Start','Stop','Dock')][string] $Action = 'Check',
    [string] $Bundle,
    [string] $Country,
    [string] $RadioHash,
    [string] $DaemonHash,
    [string] $DriverHash,
    [ValidateRange(60,600)][int] $Seconds = 300,
    [switch] $RestartAfterCleanStop,
    [switch] $ManagedStation,
    [switch] $StationContext,
    [switch] $StationFirst,
    [switch] $CheckAwdlPause,
    [ValidateNotNullOrEmpty()][string] $RouterSsid,
    [switch] $Match5GHz,
    [ValidateSet('6','44','149')][string] $Channel = '6'
)

$ErrorActionPreference = 'Stop'
$root = Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'AWDL-Windows'
$adapterGuid = [guid]'2be941ea-a750-450a-ba41-fdd8df0870b6'
$digests = @{
    'winawdl_mt7925.exe' = $RadioHash
    'awdld.exe' = $DaemonHash
    'wintun.dll' = 'e5da8447dc2c320edc0fc52fa01885c103de8c118481f683643cacc3220dafce'
    'WIFI_MT7925_PATCH_MCU_1_1_hdr.bin' = '8eb46014d2a6b4124472eee7476d995008a6f40b1daffef87eb42f30d98699e1'
    'WIFI_RAM_CODE_MT7925_1_1.bin' = '23ff53b4bb639b30481e2e06bb1688569ad1ba971b897936db539882abfbd120'
}
if ($ManagedStation) {
    $digests.Remove('WIFI_MT7925_PATCH_MCU_1_1_hdr.bin')
    $digests.Remove('WIFI_RAM_CODE_MT7925_1_1.bin')
}

function Assert-SessionInputs {
    if ($Action -eq 'Dock' -and !$ManagedStation) { throw '-Action Dock requires -ManagedStation.' }
    if ($ManagedStation) {
        if ($Channel -eq '6' -or $Country -or $RestartAfterCleanStop -or $StationContext -or
            $StationFirst -or $CheckAwdlPause -or $RouterSsid -or $Match5GHz) {
            throw '-ManagedStation requires channel 44 or 149 and uses the installed station configuration.'
        }
    }
    if ($StationFirst -and (!$StationContext -or $Match5GHz)) {
        throw '-StationFirst requires -StationContext with a fixed channel.'
    }
    if ($CheckAwdlPause -and !$StationContext) { throw '-CheckAwdlPause requires -StationContext.' }
    if ($Match5GHz -and (!$RouterSsid -or $Channel -ne '6')) {
        throw '-Match5GHz requires -RouterSsid and the default channel 6 fallback.'
    }
    if ($RouterSsid) {
        if (!$StationContext) { throw '-RouterSsid requires -StationContext.' }
        if ($RouterSsid.Contains([char]0) -or [Text.UTF8Encoding]::new($false,$true).GetByteCount($RouterSsid) -gt 32) {
            throw 'Supply a network name with 1 to 32 UTF-8 bytes and no NUL.'
        }
    }
    if (!$Bundle -or (!$ManagedStation -and $Country -cnotmatch '\A[A-Za-z]{2}\z')) {
        throw 'Supply -Bundle and the two-letter -Country code where the card is operating.'
    }
    if (!$ManagedStation) {
        $region = [Globalization.RegionInfo]::new($Country.ToUpperInvariant())
        if ($region.TwoLetterISORegionName -ne $Country) { throw 'Invalid country code.' }
    }
    foreach ($hash in $DriverHash,$RadioHash,$DaemonHash) {
        if ($hash -notmatch '\A[0-9a-f]{64}\z') { throw 'Supply SHA-256 values for the driver, radio and daemon.' }
    }
}

function Get-LocalDirectory($Path) {
    $folder = Get-Item -LiteralPath $Path -Force
    if (!$folder.PSIsContainer -or $folder.FullName -notmatch '^[a-z]:\\' -or
        $folder.Attributes.HasFlag([IO.FileAttributes]::ReparsePoint) -or
        [IO.DriveInfo]::new($folder.FullName.Substring(0,3)).DriveType -ne 'Fixed') {
        throw "Expected a local directory on a fixed drive: $Path"
    }
    return $folder.FullName
}

function Assert-BundleFiles($Folder) {
    foreach ($file in $digests.Keys) {
        $item = Get-Item -LiteralPath (Join-Path $Folder $file) -Force
        if ($item.PSIsContainer -or $item.Attributes.HasFlag([IO.FileAttributes]::ReparsePoint) -or
            (Get-FileHash -LiteralPath $item.FullName -Algorithm SHA256).Hash -ne $digests[$file]) {
            throw "Unexpected runtime file: $file"
        }
    }
    if ((Get-AuthenticodeSignature -LiteralPath "$Folder\wintun.dll").Status -ne 'Valid') {
        throw 'Windows could not verify the Wintun signature.'
    }
}

function Get-SessionCard {
    $expectedClass = if ($ManagedStation) { 'Net' } else { 'System' }
    $service = if ($ManagedStation) { 'mt7925_wificx' } else { 'mt7925_bringup' }
    $devices = @(Get-PnpDevice -PresentOnly | Where-Object {
        $_.InstanceId -like 'PCI\VEN_14C3&DEV_7925&SUBSYS_60001A3B&REV_00\*'
    })
    if ($devices.Count -ne 1 -or $devices[0].Class -ne $expectedClass -or $devices[0].Status -ne 'OK') {
        $role = if ($ManagedStation) { 'Windows-managed' } else { 'dedicated' }
        throw "Expected one $role, healthy MT7925 with the supported subsystem and revision."
    }
    $id = $devices[0].InstanceId
    $binding = Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_Service
    $driver = Get-CimInstance -ClassName Win32_SystemDriver -Filter "Name='$service'"
    if ($binding.Data -ne $service -or !$driver.Started -or
        (Get-FileHash -LiteralPath $driver.PathName -Algorithm SHA256).Hash -ne $DriverHash) {
        throw 'The installed driver must be running and match the trusted driver digest.'
    }
    return $id
}

function Get-SessionAdapters {
    # Enumerate with errors enabled so a failed query cannot look like a clean shutdown.
    Get-NetAdapter -IncludeHidden -ErrorAction Stop | Where-Object {
        $_.Name -eq 'awdl0' -or
        ([string]$_.InterfaceGuid).Trim('{}') -eq $adapterGuid.ToString()
    }
}

function Test-StationWatcher($Process, $OwnedWatcher) {
    if (!$ManagedStation -or $Process.ProcessName -ne 'winawdl_mt7925') { return $false }
    if ($OwnedWatcher) { return !$OwnedWatcher.HasExited -and $OwnedWatcher.Id -eq $Process.Id }
    if ($Action -eq 'Dock') { return $false }
    $details = Get-CimInstance -ClassName Win32_Process -Filter "ProcessId=$($Process.Id)"
    # Permit the documented standalone observer after verifying its executable.
    # The dock's own observer has a retained handle and uses a private stop file.
    $watchCommand = '\A(?:"[^"]+"|\S+)\s+--watch-windows-station\s+--seconds\s+(600|[1-5]\d\d|[1-9]\d?)\s*\z'
    return $details.CommandLine -cmatch $watchCommand -and $details.ExecutablePath -and
        (Get-FileHash -LiteralPath $details.ExecutablePath -Algorithm SHA256).Hash -eq $RadioHash
}

function Assert-RadioAvailable($OwnedWatcher = $null) {
    $helpers = @(Get-Process -Name 'awdld','winawdl_mt7925' -ErrorAction SilentlyContinue |
        Where-Object { !(Test-StationWatcher $_ $OwnedWatcher) })
    if ($helpers.Count -or (Get-SessionAdapters)) {
        throw 'An AWDL helper or virtual adapter already exists. Stop its owner first.'
    }
}

function Get-ReadyInterface {
    $links = @(Get-SessionAdapters)
    if ($links.Count -ne 1 -or $links[0].Status -ne 'Up' -or $links[0].Name -ne 'awdl0' -or
        [guid]$links[0].InterfaceGuid -ne $adapterGuid) { return }
    $addresses = @(Get-NetIPAddress -InterfaceIndex $links[0].ifIndex -AddressFamily IPv6 -AddressState Preferred -ErrorAction SilentlyContinue |
        Where-Object { !$_.SkipAsSource -and $_.PrefixLength -eq 64 })
    if ($addresses.Count -ne 1) { return }
    $ip = [ipaddress]$addresses[0].IPAddress
    $bytes = $ip.GetAddressBytes()
    if ($ip.IsIPv6LinkLocal -and $bytes[11] -eq 255 -and $bytes[12] -eq 254) {
        return $links[0].ifIndex
    }
}

function Get-LastSession {
    $null = Get-LocalDirectory $root
    $entry = [IO.File]::ReadAllText("$root\current")
    if ($entry -notmatch '\A[0-9a-f]{32}\z') { throw 'Invalid session identifier.' }
    return Get-LocalDirectory (Join-Path $root $entry)
}

function Assert-ConfirmedStop($Folder, [bool] $MonitorOnly = $false) {
    if ($MonitorOnly) {
        $response = '^Radio DETACH reply: result=0 error=0 stop_error=0 stopped=0 quiescent=0 ready=0 stage=12 attempted=1 published=1 inflight=\d+$'
        if (!(Select-String -LiteralPath "$Folder\radio.log" -Pattern '^Radio DETACH confirmed: monitor=off station=running\.$' -Quiet) -or
            !(Select-String -LiteralPath "$Folder\radio.err" -Pattern $response -Quiet)) {
            throw 'The driver did not confirm the AWDL monitor detached from Windows Wi-Fi.'
        }
        return
    }
    $response = 'Radio STOP reply: result=0 error=0 stop_error=0 stopped=1 quiescent=1 ready=0 stage=12 attempted=1 published=1 inflight=0'
    if (!(Select-String -LiteralPath "$Folder\radio.log" -Pattern '^Radio STOP confirmed: stopped=1 quiescent=1 ready=0\.$' -Quiet) -or
        !(Select-String -LiteralPath "$Folder\radio.err" -Pattern $response -SimpleMatch -Quiet)) {
        throw 'The radio did not confirm a complete STOP. Do not restart automatically.'
    }
}

function Assert-RestartAllowed($Folder, $Device) {
    $proof = [IO.File]::ReadAllLines("$Folder\stopped.ok")
    if ($proof.Length -ne 2 -or $proof[0] -ne $Device -or $proof[1] -ne $DriverHash) {
        throw 'The clean stop must belong to the same device and driver.'
    }
    Assert-ConfirmedStop $Folder
}

function Request-SessionStop($Folder) {
    if (![IO.File]::Exists("$Folder\stop")) {
        [IO.File]::Open("$Folder\stop", 'CreateNew', 'Write', 'Read').Dispose()
    }
}

function Complete-Session($Folder, $Radio, $Daemon, $Device, $Finished) {
    $errors = @()
    if ($Radio) {
        try { Request-SessionStop $Folder } catch { $errors += "Stop signal failed: $_" }
    }
    foreach ($child in $Radio,$Daemon) {
        if (!$child) { continue }
        try {
            if (!$child.WaitForExit(25000) -or $child.ExitCode -ne 0) { $errors += "Process $($child.Id) failed to exit cleanly." }
        } catch { $errors += "Process status unavailable: $_" }
    }
    if ($Radio) {
        try { Assert-ConfirmedStop $Folder ([bool]$ManagedStation) } catch { $errors += $_.Exception.Message }
    }
    if ($Daemon) {
        try {
            $limit = [Diagnostics.Stopwatch]::StartNew()
            while (Get-SessionAdapters) {
                if ($limit.Elapsed.TotalSeconds -ge 5) { throw 'AWDL adapter still present.' }
                Start-Sleep -Milliseconds 250
            }
        } catch { $errors += "Adapter cleanup failed: $_" }
    }
    foreach ($file in $digests.Keys) {
        try { [IO.File]::Delete((Join-Path $Folder $file)) } catch { $errors += "Cannot remove staged $file. $_" }
    }
    if ($errors.Count) { throw ($errors -join ' ') }
    if ($Finished -and $Daemon -and $Radio) {
        [IO.File]::WriteAllLines("$Folder\stopped.tmp", [string[]]@($Device,$DriverHash))
        [IO.File]::Move("$Folder\stopped.tmp", "$Folder\stopped.ok")
        Write-Output "Shutdown confirmed. Logs in $Folder"
    }
}

function Get-RouterReport($Folder, $FixedChannel) {
    $path = Join-Path $Folder 'radio.err'
    $result = @(Select-String -LiteralPath $path -CaseSensitive -Pattern '^MT7925 router check (unseen|ambiguous|off-channel|matched) beacons=(\d+)$')
    if ($result.Count -ne 1) { throw 'Missing or conflicting router check result.' }
    $fields = $result[0].Matches[0].Groups
    $finding = switch ($fields[1].Value) {
        'unseen' { 'No matching beacon on this channel.' }
        'off-channel' { 'No shared 5 GHz channel. The fallback network was not evaluated.' }
        'ambiguous' { 'Multiple access points or conflicting beacon settings.' }
        'matched' {
            $format = '^MT7925 router profile interval=(\d+) dtim=(unknown|\d+) dbm=(unknown|-?\d+) privacy=([01]) rsn=(absent|other-version|1 group=(ccmp|tkip|other) pairwise-ccmp=([01]) psk=([01]) sae=([01]) pmf-capable=([01]) pmf-required=([01]))$'
            $profiles = @(Select-String -LiteralPath $path -CaseSensitive -Pattern $format)
            if ($profiles.Count -ne 1 -or $fields[2].Value -eq '0') { throw 'Expected one measured router profile.' }
            $v = $profiles[0].Matches[0].Groups
            $signal = if ($v[3].Value -eq 'unknown') { 'Signal unavailable.' } else { "Mean signal $($v[3].Value) dBm." }
            $security = if (!$v[6].Success) {
                if ($v[5].Value -eq 'absent') { 'No RSN declaration.' } else { 'Unrecognized RSN version.' }
            } else {
                $yes = 'no','yes'
                $pmf = if ($v[11].Value -eq '1') { 'required' } elseif ($v[10].Value -eq '1') { 'optional' } else { 'unavailable' }
                "Group cipher $($v[6].Value.ToUpperInvariant()). Pairwise CCMP $($yes[[int]$v[7].Value]). PSK $($yes[[int]$v[8].Value]). SAE $($yes[[int]$v[9].Value]). Protected management frames $pmf."
            }
            if ($v[4].Value -eq '0') { $security += ' Privacy bit is clear.' }
            "$security $signal Beacon interval $($v[1].Value) TU. DTIM period $($v[2].Value)."
        }
    }
    "Router check on channel $FixedChannel ($($fields[2].Value) beacons). $finding No connection attempted."
}

function Start-TimedSession($Source, $Device, $OwnedWatcher = $null, [int] $Duration = $Seconds,
    [scriptblock] $StopRequested = $null) {
    # Invalidate the previous clean stop before issuing any command to the card.
    $token = [guid]::NewGuid().ToString('N')
    $folder = (New-Item -Path "$root\$token" -ItemType Directory).FullName
    $radio = $daemon = $null
    $readyIndex = $null
    $finished = $false
    try {
        foreach ($file in $digests.Keys) { [IO.File]::Copy("$Source\$file", "$folder\$file") }
        Assert-BundleFiles $folder
        Assert-RadioAvailable $OwnedWatcher
        if ((Get-SessionCard) -ne $Device) { throw 'The radio device changed.' }
        if ($RestartAfterCleanStop) { Assert-RestartAllowed (Get-LastSession) $Device }
        [IO.File]::WriteAllText("$root\current", $token)
        if ($RestartAfterCleanStop) {
            & "$env:SystemRoot\System32\pnputil.exe" /restart-device $Device
            if ($LASTEXITCODE -ne 0) { throw "Device restart returned $LASTEXITCODE." }
            Start-Sleep -Seconds 2
            Assert-RadioAvailable
            if ((Get-SessionCard) -ne $Device) { throw 'The device changed after restart.' }
        }
        $process = @{ WorkingDirectory=$folder; WindowStyle='Hidden'; PassThru=$true }
        $argsRadio = @('--run','--channel',$Channel,'--seconds',$Duration,'--stop-file',('"' + $folder + '\stop"'))
        if ($ManagedStation) { $argsRadio += '--managed-station' }
        else {
            $argsRadio += @('--firmware',('"' + $folder + '"'),'--country',$Country.ToUpperInvariant(),
                '--fixed-channel','--power-half-dbm','20')
        }
        if ($StationContext) { $argsRadio += '--station-context' }
        if ($StationFirst) { $argsRadio += '--station-first' }
        if ($CheckAwdlPause) { $argsRadio += '--check-awdl-pause' }
        if ($RouterSsid) { $argsRadio += '--check-router' }
        if ($Match5GHz) { $argsRadio += '--match-5ghz' }
        $fixed = $Channel
        $timer = [Diagnostics.Stopwatch]::StartNew()
        # Windows PowerShell 5.1 lacks Start-Process -Environment. Restore the
        # caller's environment before starting OWL, including on launch failure.
        $previousSsid = $env:AWDL_ROUTER_SSID
        try {
            if ($RouterSsid) { $env:AWDL_ROUTER_SSID = $RouterSsid }
            $radio = Start-Process @process -FilePath "$folder\winawdl_mt7925.exe" -ArgumentList $argsRadio -RedirectStandardOutput "$folder\radio.log" -RedirectStandardError "$folder\radio.err"
        } finally {
            if ($RouterSsid) { $env:AWDL_ROUTER_SSID = $previousSsid }
        }
        # PowerShell 5.1 needs a retained handle to report a redirected process's exit code.
        $null = $radio.Handle
        while ($timer.Elapsed.TotalSeconds -lt $Duration -and ![IO.File]::Exists("$folder\stop") -and
            (!$StopRequested -or !(& $StopRequested))) {
            if ($radio.HasExited -or ($daemon -and $daemon.HasExited)) { throw 'AWDL helper exited unexpectedly.' }
            if (!$daemon) {
                if ($timer.Elapsed.TotalSeconds -gt 65) { throw 'Radio startup timed out.' }
                if (Select-String -LiteralPath "$folder\radio.log" -SimpleMatch 'Local radio initialized' -Quiet) {
                    if ($Match5GHz) {
                        $selection = @(Select-String -LiteralPath "$folder\radio.log" -CaseSensitive -Pattern '^MT7925 fixed channel (6|44|149)$')
                        if ($selection.Count -ne 1) { throw 'Missing or conflicting AWDL channel selection.' }
                        $fixed = $selection[0].Matches[0].Groups[1].Value
                        $primary = @(Select-String -LiteralPath "$folder\radio.log" -CaseSensitive -Pattern '^MT7925 router primary (0|36|40|44|48|149|153|157|161|165)$')
                        if ($primary.Count -ne 1) { throw 'Missing or conflicting router channel result.' }
                        $detected = $primary[0].Matches[0].Groups[1].Value
                        $expected = if ($detected -in '44','149') { $detected } else { '6' }
                        if ($fixed -ne $expected) { throw 'The router and radio channel results disagree.' }
                        if ($detected -eq '0') { Write-Output 'Selected router not detected on the tested 5 GHz channels.' }
                        else { Write-Output "Selected router seen on channel $detected before station setup." }
                        Write-Output "Fixed AWDL channel $fixed."
                    }
                    $argsDaemon = "-c $fixed -r -t 54"
                    # The daemon already advertises a fixed schedule on channel 6.
                    if ($fixed -ne '6') { $argsDaemon += ' -F' }
                    $daemon = Start-Process @process -FilePath "$folder\awdld.exe" -ArgumentList $argsDaemon -RedirectStandardOutput "$folder\daemon.log" -RedirectStandardError "$folder\daemon.err"
                    $null = $daemon.Handle
                    $linkDeadline = $timer.Elapsed.TotalSeconds + 35
                }
            } elseif (!$readyIndex) {
                if ($timer.Elapsed.TotalSeconds -gt $linkDeadline) { throw 'AWDL adapter startup timed out.' }
                # The radio confirms the unassociated context only after the daemon sends SET_ADDRESS.
                $stationReady = !$StationContext -or
                    (Select-String -LiteralPath "$folder\radio.err" -Pattern '^MT7925 station context ready \(unassociated\)$' -CaseSensitive -Quiet)
                $stationBooted = !$StationFirst -or
                    (Select-String -LiteralPath "$folder\radio.err" -Pattern '^MT7925 station booted with the AWDL monitor off$' -CaseSensitive -Quiet)
                $attached = !$ManagedStation -or
                    (Select-String -LiteralPath "$folder\radio.err" -Pattern '^MT7925 AWDL monitor attached to Windows Wi-Fi$' -CaseSensitive -Quiet)
                $pauseChecked = !$CheckAwdlPause -or
                    (Select-String -LiteralPath "$folder\radio.err" -Pattern '^MT7925 AWDL monitor paused and resumed on the same station channel$' -CaseSensitive -Quiet)
                if ($stationReady -and $stationBooted -and $attached -and $pauseChecked) {
                    $readyIndex = Get-ReadyInterface
                }
                if ($readyIndex) {
                    if ($StationContext) { Write-Output 'Firmware accepted the second station. It is not connected to a router.' }
                    Write-Output "Ready on awdl0, index $readyIndex. Keep this console open through shutdown."
                }
            }
            Start-Sleep -Milliseconds 350
        }
        if (!$readyIndex) { throw 'Session ended before awdl0 was ready.' }
        $finished = $true
    } finally {
        Complete-Session $folder $radio $daemon $Device $finished
    }
    if ($RouterSsid) { Get-RouterReport $folder $fixed }
}

function New-DockEvent($Role, $Mode, [bool] $AllowSignal, [string] $Prefix = 'Local\RustyFiles.MT7925.v1') {
    $sid = [Security.Principal.WindowsIdentity]::GetCurrent().User.Value
    $rights = if ($AllowSignal) { '0x100002' } else { '0x100000' }
    $security = [Security.AccessControl.EventWaitHandleSecurity]::new()
    # Only the current account can request a radio transition. The public
    # events carry no file paths, network parameters or arbitrary commands.
    $security.SetSecurityDescriptorSddlForm("D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;$rights;;;$sid)")
    $created = $false
    $event = if ($PSVersionTable.PSEdition -eq 'Desktop') {
        [Threading.EventWaitHandle]::new($false, $Mode, "$Prefix.$Role", [ref]$created, $security)
    } else {
        [Threading.EventWaitHandleAcl]::Create($false, $Mode, "$Prefix.$Role", [ref]$created, $security)
    }
    if (!$created) {
        $event.Dispose()
        throw 'The dock radio endpoint already exists.'
    }
    return $event
}

function Start-DockSession($Source, $Device) {
    $folder = (New-Item -Path "$root\wlan-$([guid]::NewGuid().ToString('N'))" -ItemType Directory).FullName
    $watcher = $attach = $detach = $active = $null
    try {
        $helper = "$folder\winawdl_mt7925.exe"
        [IO.File]::Copy("$Source\winawdl_mt7925.exe", $helper)
        if ((Get-FileHash -LiteralPath $helper -Algorithm SHA256).Hash -ne $RadioHash) { throw 'The staged watcher digest changed.' }
        if ((Get-SessionCard) -ne $Device) { throw 'The radio device changed before the watcher started.' }
        $attach = New-DockEvent 'Attach' 'AutoReset' $true
        $detach = New-DockEvent 'Detach' 'AutoReset' $true
        $active = New-DockEvent 'Active' 'ManualReset' $false
        $clock = [Diagnostics.Stopwatch]::StartNew()
        $start = @{ FilePath=$helper; WorkingDirectory=$folder; WindowStyle='Hidden'; PassThru=$true
            ArgumentList=@('--watch-windows-station','--seconds',$Seconds,'--stop-file',('"' + $folder + '\stop"'))
            RedirectStandardOutput="$folder\watcher.log"; RedirectStandardError="$folder\watcher.err" }
        $watcher = Start-Process @start
        $null = $watcher.Handle
        Write-Output "Dock radio controls enabled for up to $Seconds seconds."
        while (!$watcher.HasExited -and $clock.Elapsed.TotalSeconds -lt $Seconds) {
            if (!$attach.WaitOne(250)) { continue }
            # A stop delivered before any radio command cancels this attempt.
            if ($detach.WaitOne(0)) { continue }
            $remaining = [int][Math]::Floor($Seconds - $clock.Elapsed.TotalSeconds)
            if ($remaining -lt 1 -or $watcher.HasExited) { break }
            $null = $active.Set()
            try {
                Start-TimedSession $Source $Device $watcher $remaining {
                    $detach.WaitOne(0) -or $watcher.HasExited
                }
            } catch {
                Write-Warning $_.Exception.Message
            } finally {
                $null = $attach.Reset()
                $null = $detach.Reset()
                $null = $active.Reset()
            }
        }
        if ($watcher.HasExited -and $watcher.ExitCode -ne 0) {
            throw "The WLAN watcher exited. Check the diagnostic log in $folder."
        }
    } finally {
        foreach ($event in $active,$detach,$attach) { if ($event) { $event.Dispose() } }
        if ($watcher) {
            try {
                Request-SessionStop $folder
                if (!$watcher.WaitForExit(5000)) { throw 'The WLAN watcher did not confirm exit.' }
            } finally { $watcher.Dispose() }
        }
        [IO.File]::Delete("$folder\winawdl_mt7925.exe")
    }
}

if (![Environment]::Is64BitProcess -or $env:OS -ne 'Windows_NT') { throw 'Use 64-bit PowerShell on Windows.' }
if ($Action -ne 'Check') {
    $principal = [Security.Principal.WindowsPrincipal]::new([Security.Principal.WindowsIdentity]::GetCurrent())
    if (!$principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { throw 'Use an administrator console for radio control.' }
}
if ($Action -eq 'Stop') {
    $last = Get-LastSession
    if ([IO.File]::Exists("$last\stopped.ok")) { Write-Output 'Session already stopped.'; return }
    Request-SessionStop $last
    Write-Output 'Stop requested. Wait for shutdown confirmation in the original console.'
    return
}

Assert-SessionInputs
$source = Get-LocalDirectory $Bundle
Assert-BundleFiles $source
$card = Get-SessionCard
Assert-RadioAvailable
if ($Action -eq 'Check') {
    if ($RestartAfterCleanStop) { Assert-RestartAllowed (Get-LastSession) $card }
    Write-Output 'Preflight passed. No radio commands sent.'
    return
}
if (!(Test-Path -LiteralPath $root)) { $null = New-Item -Path $root -ItemType Directory }
$null = Get-LocalDirectory $root
# Serialize device resets as well as startup. Windows releases this handle on process exit.
$lock = [IO.File]::Open("$root\controller.lock", 'OpenOrCreate', 'Write', 'None')
try {
    if ($Action -eq 'Dock') { Start-DockSession $source $card }
    else { Start-TimedSession $source $card }
} finally { $lock.Dispose() }
