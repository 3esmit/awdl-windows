# Run a standalone AWDL session

Use this controller when an application needs an AWDL link. It does not start applications, replace the desktop, manipulate firewall rules or install a driver. It creates a temporary Wintun interface called `awdl0`. Applications handle their own discovery, authorization, transfers and inbound firewall policy. Run only one controller at a time. The RustyFiles bridge and this standalone controller compete for the same radio.

## Before starting

- Use Windows x64 with 64-bit Windows PowerShell 5.1 and the [dedicated driver](driver.md) already installed on the one supported MT7925 subsystem. The card cannot provide ordinary Wi-Fi while that driver is installed. Keep a separate network connection available.
- Use a reviewed copy of the script and native binaries. Record the SHA-256 hashes of the two helpers at build time and of the **signed** driver before installation. The driver hash must match the installed `mt7925_bringup.sys`. Only use a driver package you trust. There is no production-signed driver release here.
- Prepare a local bundle on a fixed disk containing `winawdl_mt7925.exe`, `awdld.exe`, `wintun.dll`, `WIFI_MT7925_PATCH_MCU_1_1_hdr.bin` and `WIFI_RAM_CODE_MT7925_1_1.bin`. Keep the matching licenses. The script checks all five hashes and the Wintun signature, then stages and verifies the files again in a fresh folder under Program Files.
- Confirm that channel 6, 20 MHz and the requested power of 10 dBm are permitted at the test location. Use the actual two-letter country code for the device. The native radio has a 600-second maximum runtime.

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

`powershell.exe -NoProfile -File .\tests\Session.Tests.ps1` exercises mocked device selection, digest checks, interface identity, shutdown and restart conditions. It never opens a device or starts a helper. The standalone controller was tested with mocks. The physical phone tests used the same radio protocol and daemon options through a separate application-specific controller.
