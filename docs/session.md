# Run a standalone AWDL session

Use this controller when an application needs an AWDL link. It does not start applications, replace the desktop, manipulate firewall rules or install a driver. It creates a temporary Wintun interface called `awdl0`. Applications handle their own discovery, authorization, transfers and inbound firewall policy. Run only one controller at a time. The RustyFiles bridge and this standalone controller compete for the same radio.

## Before starting

- Use Windows x64 with 64-bit Windows PowerShell 5.1 and the [dedicated driver](driver.md) already installed on the one supported MT7925 subsystem. The card cannot provide ordinary Wi-Fi while that driver is installed. Keep a separate network connection available.
- Use a reviewed copy of the script and native binaries. Record the SHA-256 hashes of the two helpers at build time and of the **signed** driver before installation. The driver hash must match the installed `mt7925_bringup.sys`. Only use a driver package you trust. There is no production-signed driver release here.
- Prepare a local bundle on a fixed disk containing `winawdl_mt7925.exe`, `awdld.exe`, `wintun.dll`, `WIFI_MT7925_PATCH_MCU_1_1_hdr.bin` and `WIFI_RAM_CODE_MT7925_1_1.bin`. Keep the matching licenses. The script checks all five hashes and the Wintun signature, then stages and verifies the files again in a fresh folder under Program Files.
- Confirm that the selected channel, 20 MHz bandwidth and the requested power of 10 dBm are permitted at the test location. Use the actual two-letter country code for the device. The controller limits each session to 600 seconds.

## Start

From the repository root in PowerShell, substitute the trusted digests, country and bundle path below. Check is read-only. Start requires an administrator console and stays in the foreground. Keep that console open until the session ends.

```powershell
$session = @{
    Bundle     = 'C:\AWDL\bundle'
    Country    = '<local ISO country code>'
    RadioHash  = '<SHA256 of winawdl_mt7925.exe>'
    DaemonHash = '<SHA256 of awdld.exe>'
    DriverHash = '<SHA256 of the signed mt7925_bringup.sys>'
    Seconds    = 300
}
.\tools\Session.ps1 -Action Check @session
.\tools\Session.ps1 -Action Start @session
```

Wait for **Ready on awdl0**. The interface index shown is the IPv6 scope for link-local addresses. Read it again after each session. For example, inspect the interface from another console with `Get-NetIPAddress -InterfaceAlias awdl0 -AddressFamily IPv6`. The link appearing does not guarantee a peer is present or that a particular application protocol is supported.

## Choose one channel

The default is channel 6 on 2.4 GHz, the configuration used for the iPhone tests. The standalone controller can also select channel 44 or 149 on 5 GHz. Both helpers must come from this branch. They stay on the same fixed channel once AWDL starts. The driver can reject a channel under the device's local regulatory rules.

For example, to test the [unassociated station](hardware.md#station-context-experiment) on a permitted channel 44, replace the Start command above with the following command.

```powershell
.\tools\Session.ps1 -Action Start @session -Channel 44 -StationContext
```

The daemon advertises the selected channel in every availability slot. Discovery still requires overlap with the peer's schedule. This setup cannot join the router even if it uses the same channel. [Channel 149](hardware.md#channel-149-hardware-test) has been tested on hardware. Channel 44 has only been tested offline.

## Attach to the managed station

The experimental [WiFiCx package](build-driver.md#experimental-wificx-image) has an independent attachment mode for a lab machine that already has the signed experimental driver installed. Use the signed `mt7925_wificx.sys` digest in `DriverHash`. Use the same three user-mode files and their hashes from the bundle above. The driver already contains the firmware and country configuration.

```powershell
$session.Remove('Country')
$session.DriverHash = '<SHA256 of the signed mt7925_wificx.sys>'
.\tools\Session.ps1 -Action Check @session -ManagedStation -Channel 149
.\tools\Session.ps1 -Action Start @session -ManagedStation -Channel 149
```

Use channel 44 or 149 to match the driver build. The controller will only attach on that channel and verifies the installed network-class driver and its signed file digest. `-Action Stop` releases the AWDL monitor and virtual interface while the Windows station keeps its current state. You can attach again without restarting the card. The managed driver and iPhone still need a live interoperability test.

### Observe Windows Wi-Fi authorization

With the signed lab package already installed, run the matching, verified radio helper in a separate administrator console. Start it before connecting to a saved WPA2-Personal/CCMP profile on the driver's channel from Windows' Wi-Fi panel. The helper checks the existing connection and leaves profile selection and credentials to Windows.

```powershell
.\winawdl_mt7925.exe --watch-windows-station --seconds 600
```

Windows controls access to current connection details through its precise location permission. If the query is denied, the helper exits and ordinary Wi-Fi traffic stays closed. The helper keeps network names and access point addresses out of its logs. Leave it running across AWDL attach and detach. Ending the helper releases Wi-Fi authorization and leaves the AWDL session available. [Windows Wi-Fi location permission](https://learn.microsoft.com/en-us/windows/win32/nativewifi/wi-fi-access-location-changes)

### Verify a transfer on the same card

Use a disposable file with a known SHA-256, an empty local receive folder and one reachable IPv4 TCP endpoint you control. Start the managed AWDL bridge and open the AirDrop receiver in the folder. Run the [station probe](../tools/Test-MT7925Station.ps1) with the digest of the signed driver. Send and accept the file when the probe reports that both interfaces are ready.

```powershell
.\tools\Test-MT7925Station.ps1 -DriverHash $session.DriverHash -TargetIPv4 $testHost -TargetPort $testPort `
    -ReceivedFile $expectedDestination -FileHash $originalHash
```

The trial checks the active managed driver and bridge, brackets the file receipt with TCP connections bound to the physical MT7925, and verifies the file hash, AirDrop download mark and additional AWDL traffic. Leave Ethernet connected throughout. After stopping AirDrop, rerun the probe with the driver hash, host and port to check that the Wi-Fi route still works. The probe reports skipped hardware prerequisites as incomplete. [Windows interface binding](https://learn.microsoft.com/en-us/windows/win32/winsock/ipproto-ip-socket-options)

### Open the dock controls

On the RustyFiles replacement shell, enable **Show AirDrop in dock network controls (experimental)** and install the AirDrop add-on. With the signed managed lab package in place, use the verified bundle from the managed setup and start a dock session in an administrator console for the same Windows account.

```powershell
.\tools\Session.ps1 -Action Dock @session -ManagedStation -Channel 149
```

The Wi-Fi watcher starts first. The network panel offers **Start AirDrop link** when the controller is listening. **Stop AirDrop link** releases the monitor and the virtual adapter while the Wi-Fi watcher keeps running. The usual Wi-Fi controls continue to use Windows' saved profiles. The main Wi-Fi power switch turns off the whole card, including AirDrop. After switching Wi-Fi back on, use **Start AirDrop link** to start a new session. This lab controller expires after the configured session length, at most 10 minutes. It uses local synchronization events for the two dock requests. The dock passes no paths, Wi-Fi credentials, or command lines to the elevated controller.

## Check one router

The station experiment accepts one visible network name of 1 to 32 UTF-8 bytes. Enter the exact SSID including spaces. It never asks for a password. Use the same verified bundle and station-capable driver as above. Choose one of the following commands per session.

```powershell
$network = Read-Host 'Wi-Fi network name'
# Check the router on a known AWDL channel.
.\tools\Session.ps1 -Action Start @session -StationContext -RouterSsid $network -Channel 44
# Or listen for its 5 GHz channel before starting AWDL.
.\tools\Session.ps1 -Action Start @session -StationContext -RouterSsid $network -Match5GHz
```

`-Match5GHz` starts with the channel 6 fallback. Before creating either the station or the AWDL link, the helper listens for up to half a second each on channels 149, 44, 36, 40, 48, 153, 157, 161 and 165, subject to driver policy. It skips DFS channels, sends no probes and stops at the first matching beacon. A match on 149 or 44 selects that channel for both interfaces. Otherwise the session uses channel 6 and reports whether it found the router elsewhere. This choice is fixed until shutdown.

Only matching beacons read from the driver **after** the station acknowledgement count toward the final result. The receive queue has no arrival timestamp and can contain earlier frames. The [parser](../radio/mt7925_station.h) checks the network name, beacon addresses, receive frequency, advertised primary channel and security fields. A change of access point, security fields or beacon timing makes the result ambiguous. A fallback to channel 6 skips the 5 GHz profile check, even if a network with the same name is present there.

For a consistent match the report lists the group cipher separately from pairwise CCMP, standard PSK, SAE and protected management frames. PSK and SAE refer to the [standard suite selectors](https://github.com/torvalds/linux/blob/master/include/linux/ieee80211.h) 2 and 8. The report also shows beacon interval, DTIM period and mean signal when available. The driver takes the strongest valid receive chain on each measured beacon. Missing signal or timing fields stay unknown. These are observations of advertised settings. No password or authentication result is involved.

The controller passes the name to the radio helper through the process environment at launch. It restores the previous value before starting the daemon. The check keeps network names and router addresses out of its output and keeps beacons out of the AWDL pipe. A beacon cannot establish identity, association or internet connectivity.

The driver checks the selected channel's transmit policy separately during station setup. If the device can listen on 44 or 149 but cannot transmit there, setup stops. The controller does not try a second channel after the station request.

## Stop and repeat

Let the session expire, or request an early stop from a second administrator console in the repository root.

```powershell
.\tools\Session.ps1 -Action Stop
```

The first console waits for both helpers, checks the radio STOP reply and the disappearance of the adapter, then removes the staged tools and firmware. Wait for **Shutdown confirmed** before unplugging, restarting or restoring the adapter. The per-session logs and `stopped.ok` stay under `%ProgramFiles%\AWDL-Windows\<session ID>`. Treat these as local diagnostics. The marker contains the device instance ID and driver digest.

The experimental r36 driver allows one start per device generation. For a repeat session with this same controller, use the following only after a clean shutdown. This restarts the dedicated device before starting the helpers. The script checks that the latest session ended cleanly with the same card and driver. It refuses a restart if the evidence is incomplete.

```powershell
.\tools\Session.ps1 -Action Check @session -RestartAfterCleanStop
.\tools\Session.ps1 -Action Start @session -RestartAfterCleanStop
```

If another controller used the card since the last standalone run, or shutdown failed, do not rely on an old marker. Keep the diagnostic logs and review [driver recovery](driver.md) before further hardware tests. Stopping the session alone leaves the dedicated driver installed.

## Offline checks

`powershell.exe -NoProfile -File .\tests\Session.Tests.ps1` exercises mocked device selection, digest checks, channel selection, interface identity, shutdown and restart conditions. It never opens a device or starts a helper. The [standalone hardware test](hardware.md#channel-6-hardware-test) used channel 6. The physical phone transfers used a separate application-specific controller.
