# Offline MT7925 driver build

This builds the [MT7925 source](../driver/mt7925) for Windows x64. You can run it without administrator rights, a radio or a network connection. The script reads the source order from the upstream build script without executing its download step.

## Prerequisites

Use a Windows x64 development machine with Python 3.11, Visual Studio C++ tools for x64, the Windows SDK and the Windows Driver Kit (WDK) installed together. The tested versions were MSVC 14.44.35207, SDK and WDK 10.0.26100.0, and KMDF 1.33. The driver [INF](../driver/mt7925/mt7925_bringup.inf) targets Windows build 26100 and later on the exact PCI hardware ID `PCI\VEN_14C3&DEV_7925&SUBSYS_60001A3B&REV_00`. A successful build says nothing about other revisions or subsystem IDs.

## Build and inspect

Open a Visual Studio Developer PowerShell at the checkout root. The build creates the output directory. Use the local wrapper below because the original upstream builder expects a separate diagnostic script and downloads development packages.

```powershell
py -3.11 .\tools\build_driver_local.py --out .\artifacts\kernel
if ($LASTEXITCODE) { throw 'Driver build failed' }
Get-FileHash -Algorithm SHA256 .\artifacts\kernel\mt7925_bringup.sys
Get-Content -Raw .\artifacts\kernel\build-report.json
```

The script defaults to `VCToolsInstallDir`, `WindowsSdkDir` and SDK version `10.0.26100.0`. If your environment lacks those variables, pass `--vc-root` with the versioned MSVC directory containing `bin\Hostx64\x64\cl.exe` and `--sdk-root` with the Windows Kits directory containing `Include`, `Lib` and `Tools`. The optional `--sdk-version` selects matching headers, libraries and InfVerif from that installation. Use a different `--out` path for subsequent builds. An existing directory is never overwritten.

The build checks the native AMD64 image and empty embedded certificate table, then runs InfVerif separately with `/w`, `/h` and `/u`. It writes the unsigned SYS, INF, driver license and a JSON report with source and output hashes. Build timestamps can change the SYS digest. Compare the report with the unsigned output of that same run.

## Experimental WiFiCx image

The managed-station target adds WiFiCx and NetAdapterCx to the existing MT7925 KMDF driver. It starts the station from the Windows Plug and Play device and uses its firmware-reported MAC address. The link starts disconnected. Windows still needs to drive association, supply WPA2 keys, exchange packets, and bind the AWDL client to the managed device. A power cycle also needs support for allocating a new DMA generation. The build produces a link-test image without an INF or catalog.

The WiFiCx scan handler reports measured infrastructure beacons from the configured 5 GHz channel. It accepts a single passive or automatic scan, preserves the current channel, and restores the station receive filter when the scan finishes or is cancelled. Already-queued frames are excluded from new scan results. When the monitor owns the receive queue, the scan observes its output without consuming the queue separately. The target still needs the Windows radio-state command and a hardware test of scanning through the Windows network chooser. [WiFiCx scan contract](https://learn.microsoft.com/en-us/windows-hardware/drivers/netcx/oid-wdi-task-scan)

The internal association path uses a distinct station MAC context and peer record for a selected 5 GHz WPA2-Personal access point with CCMP. It verifies that replies match the selected BSSID and request stage. The management exchange leaves the data port closed until Windows can handle WPA2 authentication and key installation. Driver tests exercise this exchange against simulated AP replies and firmware acknowledgements. The WiFiCx connect command still needs to call this path. [Windows connection contract](https://learn.microsoft.com/en-us/windows-hardware/drivers/netcx/oid-wdi-task-connect)

Use the verified firmware images and license from a [local bundle](bundle.md) and choose a 5 GHz channel allowed in the machine's actual region. The build checks both firmware hashes and the license, embeds the unchanged firmware bytes, and verifies the bundle is present in the image.

```powershell
py -3.11 .\tools\build_driver_local.py --out .\artifacts\wificx `
    --station-firmware $bundle --station-country BR --station-channel 149
```

This uses the [Microsoft WiFiCx initialization sequence](https://learn.microsoft.com/en-us/windows-hardware/drivers/netcx/writing-a-wificx-client-driver). The dedicated driver build above remains the hardware test path for the AirDrop preview.

## Signing and installation

**We have no production driver-signing keys.** This build creates no catalog and performs no signing, installation or hardware access. Passing INF validation does not certify the driver. Keep the unsigned build separate from any signed test package. A signed SYS has a different hash. See [driver installation and recovery](driver.md) for the requirements before testing on a dedicated adapter.
