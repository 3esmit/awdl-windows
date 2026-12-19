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

The managed-station target adds WiFiCx and NetAdapterCx to the existing MT7925 KMDF driver. It starts the station from the Windows Plug and Play device and uses its firmware-reported MAC address. The link starts disconnected. The default build produces a link-test image without an INF or catalog. The station installs WPA2 keys and can attach the AWDL bridge. The experimental data path requires a separate observer for Windows authorization.

The WiFiCx scan handler reports measured infrastructure beacons from the configured 5 GHz channel. It accepts a single passive or automatic scan, including a request for all supported 5 GHz channels. It caps the listen time at 500 ms or the shorter Windows budget and restores the station receive filter when the scan finishes or is cancelled. Already-queued frames are excluded from new scan results. When the monitor owns the receive queue, the scan observes its output without consuming the queue separately. [WiFiCx scan contract](https://learn.microsoft.com/en-us/windows-hardware/drivers/netcx/oid-wdi-task-scan) · [Dwell time parameters](https://learn.microsoft.com/en-us/windows-hardware/drivers/netcx/wdi-tlv-scan-dwell-time)

The Windows Wi-Fi radio switch controls both the station and AirDrop. Turning it off waits for the MT7925 firmware's radio-disable reply and stops DMA. Turning it back on rebuilds the station from the fenced buffers. Windows can reconnect the saved profile and the dock can start a new AirDrop link. The station watcher can stay open across the switch. The firmware command and Windows message encoding are tested offline. Radio switching and recovery need a hardware test. [Windows radio-state contract](https://learn.microsoft.com/en-us/windows-hardware/drivers/netcx/oid-wdi-task-set-radio-state) · [MT7925 firmware command](https://raw.githubusercontent.com/openwrt/mt76/467ae2e3f190baf737e15e318906da0dc7d0ab91/mt7925/mcu.c)

The WiFiCx Connect command uses Windows' ordered access-point candidates on the configured channel for a visible WPA2-Personal network with CCMP. The association path verifies that replies match the selected BSSID and request stage. It uses a distinct station MAC context and peer record while sharing the radio DMA queues. The result includes the association frames and reports the data port as closed. A Windows port reset can clear the pending or completed association. Driver tests simulate access-point replies and firmware acknowledgements, and the managed build round-trips Connect, association results and reset through the WDK codec. Windows Network panel scanning and association still need a hardware test. [Windows connection contract](https://learn.microsoft.com/en-us/windows-hardware/drivers/netcx/oid-wdi-task-connect)

The WiFiCx Disconnect command releases the station's current access point, closes its data port and removes its keys. It reports the disassociation to Windows while leaving the AWDL monitor and shared queues running. The codec and radio simulation cover the disconnect. To try it on the card, use **Disconnect** in the dock's Wi-Fi panel during an AirDrop session, check that the AirDrop link stays ready, then reconnect to the saved Wi-Fi profile. [Windows disconnect contract](https://learn.microsoft.com/en-us/windows-hardware/drivers/netcx/oid-wdi-task-disconnect)

The radio session translates directed EAPOL-Key frames for the selected station between Ethernet and raw 802.11. While the port is closed, the NetAdapterCx queues accept only those handshake frames. The DMA simulator checks radio transport and completion, and the managed build checks NetAdapterCx fragment offsets, wrapped rings, frame selection and receive metadata offline. The full handshake with Windows and a physical access point remains unverified. [WiFiCx packet transport](https://learn.microsoft.com/en-us/windows-hardware/drivers/netcx/writing-a-wificx-client-driver)

The driver accepts Windows' CCMP-128 key requests for the selected WPA2-Personal association and submits them to the firmware's separate peer and group entries. It preserves each key's receive counter across duplicate installations and clears key material through the DMA completion and device teardown paths. The tests cover Windows key request encoding, firmware command construction, and partway failure. [Windows cipher-key contract](https://learn.microsoft.com/en-us/windows-hardware/drivers/netcx/oid-wdi-set-add-cipher-keys) · [MT7925 firmware key record](https://github.com/openwrt/mt76/blob/467ae2e3f190baf737e15e318906da0dc7d0ab91/mt7925/mcu.c)

The station uses the installed peer key for protected EAPOL when Windows requires it. The receive path checks the hardware's CCMP result, BSS and peer, key ID, and packet number before passing a frame to Windows. Driver tests cover clear and protected EAPOL, repeated packet numbers, hardware integrity status and isolation from the monitor. [MT7925 frame descriptors](https://github.com/openwrt/mt76/blob/467ae2e3f190baf737e15e318906da0dc7d0ab91/mt76_connac3_mac.h)

The data path carries IPv4, IPv6, and ARP through the NetAdapterCx queues after the current connection has been authorized and the firmware has acknowledged the port state. Station traffic uses hardware CCMP. Group receive traffic uses the group key and its own replay counters. Replacing or removing an active key invalidates authorization, and queued traffic from a revoked generation is discarded. The simulation drives the authorization transition to test both directions. [Windows connection contract](https://learn.microsoft.com/en-us/windows-hardware/drivers/netcx/oid-wdi-task-connect)

For a lab trial, the [WLAN observer](session.md#observe-windows-wi-fi-authorization) reads the current connection from WLAN AutoConfig using the exact interface ID supplied by the managed driver. The kernel compares the observed network, access point and key generation with its live association. A verified observation opens a two-second authorization window. The observer must keep renewing it. A missing observer, revoked location access or changed connection closes ordinary traffic. The offline tests cover the observation checks. A real connection and concurrent file transfer still require hardware verification. [Windows current connection query](https://learn.microsoft.com/en-us/windows/win32/api/wlanapi/nf-wlanapi-wlanqueryinterface)

The managed driver lets one elevated AWDL helper at a time attach to the existing station. It confines radio-link reads and writes to AWDL frames and uses the station's configured channel. Explicit detach and handle cleanup disable the monitor without removing the Wi-Fi association or its keys. The [session controller](session.md#attach-to-the-managed-station) checks both the lease and the virtual interface before reporting readiness. The driver, helper, and controller tests exercise that path offline. See [hardware compatibility](hardware.md) for what has been validated on the card.

On a normal power transition, the driver cancels Windows operations and stops DMA. It rebuilds the station from the retained coherent buffers only if the chip confirmed that DMA stopped. The next Windows connection starts with fresh queues, keys and authorization. AirDrop needs a new session after resume. An incomplete stop keeps the old allocation fenced until Windows releases the device. The offline test covers the refusal and successful rebind. Sleep and resume still require a live test.

Use the verified firmware images and license from a [local bundle](bundle.md) and choose a 5 GHz channel allowed in the machine's actual region. The build checks both firmware hashes and the license, embeds the unchanged firmware bytes, and verifies the bundle is present in the image.

```powershell
py -3.11 .\tools\build_driver_local.py --out .\artifacts\wificx `
    --station-firmware $bundle --station-country BR --station-channel 149
```

This uses the [Microsoft WiFiCx initialization sequence](https://learn.microsoft.com/en-us/windows-hardware/drivers/netcx/writing-a-wificx-client-driver). The dedicated driver build above remains the hardware test path for the AirDrop preview.

Add `--station-package` to build the experimental network-class INF for the same exact PCI ID. The build runs all three InfVerif modes and the Inf2Cat signability check for Windows 11 24H2 x64 without producing a catalog. This package is for lab testing of the Windows interface during development. The driver reports a connected data link once WLAN AutoConfig and the firmware have authorized it. [NetAdapterCx INF requirements](https://learn.microsoft.com/en-us/windows-hardware/drivers/netcx/inf-files-for-netadaptercx-client-drivers)

## Signing and installation

**We have no production driver-signing keys.** This build produces the unsigned inputs for the separate [managed lab packaging step](driver.md#try-the-managed-wi-fi-package). Passing INF validation does not certify the driver. Use the signed SYS hash from the lab package when starting a radio session. See [driver installation and recovery](driver.md) for the lab requirements.
