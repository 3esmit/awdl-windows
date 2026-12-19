# Hardware scope and Wi-Fi coexistence

The tested setup is an x64 PC with a MediaTek MT7925, hardware ID `PCI\VEN_14C3&DEV_7925&SUBSYS_60001A3B&REV_00`. Check the hardware ID in Device Manager. A matching product name alone is insufficient. The same chip can ship with several subsystem IDs.

| Configuration | Router Wi-Fi on that MT7925 | AWDL on that MT7925 |
| --- | --- | --- |
| Stock Windows MediaTek driver, as tested | Available | No AWDL interface |
| This dedicated driver, idle | Unavailable | Ready for an explicit session |
| This driver with the radio helper and OWL running | Unavailable | IPv6 link through Wintun |
| Experimental station context | Router beacons only, unassociated | Peers observed on channels 6 and 149 |

## Why the Wi-Fi tile can disappear

The [INF](../driver/mt7925/mt7925_bringup.inf) binds the physical adapter as a System device. Windows no longer has a wireless LAN interface on that card. The [radio driver](../driver/mt7925/radio_device.h) offers one session for channel management and frame exchange. The [transmit path](../driver/mt7925/tx_init.h) provisions a single monitor context. The standalone controller defaults to channel 6.

The virtual `awdl0` interface is for peer traffic. It supplies no router association, DHCP service or default internet route. Stopping a session releases the AWDL interface. Only [restoring the original driver](driver.md#restore-wi-fi) returns this card to Windows Wi-Fi.

## Station context experiment

The default session uses one interface. With the optional `-StationContext` switch the [session controller](../tools/Session.ps1) asks the [radio helper](../radio/mt7925_bridge.h) to reserve a second interface on the same channel. The experiment checks whether the firmware accepts the two configurations together. A separate [router check](session.md#check-one-router) can listen for a selected network. Neither option requests credentials, joins a network or creates a Windows Wi-Fi adapter.

The [driver](../driver/mt7925/radio_session.c) first assigns the random AWDL address to interface 0. It then uses the permanent address reported by the card for station 1. It waits for firmware acknowledgement at each step. The two interfaces use separate hardware table entries, 19 and 18. The layout follows the pinned mt76 [interface allocation](https://github.com/openwrt/mt76/blob/467ae2e3f190baf737e15e318906da0dc7d0ab91/mt7925/main.c#L377-L443) and [firmware commands](https://github.com/openwrt/mt76/blob/467ae2e3f190baf737e15e318906da0dc7d0ab91/mt76_connac_mcu.c#L1194-L1303).

After allocating the second interface, the driver sends a separate [radio link management command](https://github.com/openwrt/mt76/blob/467ae2e3f190baf737e15e318906da0dc7d0ab91/mt7925/mcu.c#L2639-L2654) with the monitor's approved 20 MHz channel, band and the card's stream count. Sending this before router association is experimental. A missing, late or negative firmware reply stops setup. The driver rejects address collisions and channel changes. The helper requires a successful version 2 address request and never retries with version 1. The original dedicated driver rejects that request. The normal version 1 transaction is unchanged.


With the matching experimental driver and helper, add `-CheckAwdlPause` to a bounded `-StationContext` session to test pausing and resuming the AWDL monitor on the same channel. The driver waits for an empty transmit queue before disabling the sniffer and restoring the station receive filter. It keeps the station context and DMA generation alive. The helper requests a resume before publishing AWDL readiness. The result is logged in `radio.err`. A failed firmware transition or a closed device handle still takes the full shutdown path. This transition and router association have yet to be verified on hardware.

With `-StationContext -StationFirst` and a fixed `-Channel`, the experimental driver uses the card’s permanent address for an unassociated station before enabling the AWDL monitor. It applies the normal receive filter and configures the station’s BSS and 20 MHz channel. The first AWDL client programs its local address and then enables the monitor on that same channel. Its receive loop waits for that transition. `-StationFirst` requires a known channel and cannot be combined with `-Match5GHz`. The offline tests cover the fixed-channel and monitor-attachment logic. Firmware startup in this order still needs a hardware test.

### Offline verification

With Python 3.11 and Clang on the path, run these from the repository root.

```powershell
py -3.11 -m unittest discover -s tests -p test_mt7925_station.py
if ($LASTEXITCODE) { throw 'Station protocol test failed' }
powershell.exe -NoProfile -File .\tests\Session.Tests.ps1
if ($LASTEXITCODE) { throw 'Session tests failed' }
```

The C harness runs the driver request handler and channel policy against simulated firmware. It checks the channel command with one and two streams on channels 6, 36, 44 and 149. Channel 36 is outside the AWDL operating set. The harness also checks duplicate setup, conflicting addresses, invalid requests, outstanding traffic, stop, removal, timeouts and rejected commands. Synthetic descriptors cover all 32 combinations of receive metadata groups and check that ordinary AWDL records are unchanged. The [helper build](build.md) also tests the radio side. No hardware is accessed by these checks.

### Channel 6 hardware test

On December 19, 2026, a one-minute Windows 11 session ran on the MT7925 listed above. A local test package used a distinct INF name and version 0.0.3.1 for rollback. The firmware acknowledged the two device addresses, station BSS and channel configuration. Windows brought up the IPv6 link on `awdl0`. The final daemon report showed two peers, 953 received AWDL action frames and zero received data frames. These counts do not identify either peer or establish file transfer.

The radio reported a clean STOP, the virtual adapter disappeared and the original dedicated driver was restored. The signed SYS digest matched the original package. Ethernet remained the internet connection. We did not associate with an access point, test a file transfer in this configuration or operate on 5 GHz. The next hardware milestones are an AirDrop transfer with the second interface present and a verified router connection over that same physical card.

### Channel 149 hardware test

On December 19, 2026, a second 90-second session found the selected 5 GHz network on channel 149, used the same channel for AWDL and got the station acknowledgement. The helper counted 849 matching beacons after setup. Its initial security check grouped multiple conditions under `other-security`. This result cannot identify the specific condition or establish that the router needs reconfiguration.

The AWDL daemon briefly saw one peer and received 146 action frames and 12 data frames. The independent RustyFiles test profile showed both context menu commands while the interface was up. They disappeared on reopening the menus after shutdown. There was no file transfer, peer identification, router association or IP traffic through the router in this test. The temporary driver and trust were removed and the original dedicated driver was verified after a clean stop.

### Beacon measurements

A follow-up 60-second test on channel 149 used a temporary package version 0.0.3.2. The helper read 560 matching beacons and reported separate group and pairwise cipher settings, management frame protection, signal strength and timing. AWDL came up but recorded no peers during this second run. The device stopped cleanly and the original dedicated driver was restored. The network name, access point address, security profile and signal measurements stay local.

The [receive decoder](../driver/mt7925/raw_rx.c) reads group 3 using the pinned [MT7925 receive layout](https://github.com/openwrt/mt76/blob/467ae2e3f190baf737e15e318906da0dc7d0ab91/mt7925/mac.c#L528-L544). It adds the optional dBm signal to a beacon's radiotap header only when a station is active and usable chain measurements exist. The 14-byte header remains valid when measurements are absent. A managed Windows station would also need [BSS signal information](https://learn.microsoft.com/en-us/windows-hardware/drivers/netcx/wdi-tlv-bss-entry-signal-info) and a [connection implementation](https://learn.microsoft.com/en-us/windows-hardware/drivers/netcx/oid-wdi-task-connect).

### Repeating the experiment

Use a lab device with a recovery path and matching driver and helper built from this branch. The INF is unchanged, so identify the installed driver by its signed SYS digest. The [installation tool](driver.md) requires a stock adapter. It cannot upgrade the dedicated driver in place. Use the original installation's recovery procedure first if needed.

For the [standalone session](session.md#start) only, the opt-in start command is `.\tools\Session.ps1 -Action Start @session -StationContext`. A successful preflight alone says nothing about firmware support. The controller waits for both the unassociated station message in `radio.err` and the verified `awdl0` interface. Verify AirDrop in both directions and a clean stop before attempting further driver work. No ordinary Wi-Fi connection is expected at this stage.

## What simultaneous operation would require

Use [the station check](../tools/Test-MT7925Station.ps1) before a shared-radio transfer test. It matches the Windows-managed network interface to the exact MT7925 PnP instance. On the current dedicated driver the expected result is `ManagedStation = False`. A connected Ethernet adapter does not affect that result.

With a managed driver and a consenting test endpoint, run the script with `-TargetIPv4` and `-TargetPort` before and during an AirDrop transfer. The optional TCP check binds both the MT7925's local address and its Windows interface index. A successful connection proves the station can carry this traffic, while the separate AWDL transfer and hardware identity evidence establish coexistence. Run the station check again after stopping AWDL. [Microsoft Winsock interface selection](https://learn.microsoft.com/en-us/windows/win32/winsock/ipproto-ip-socket-options)

The driver still needs router association, authentication and a network data path. Selecting the same channel as the router only removes the need to retune. A router on a different channel requires scheduling to keep its connection alive during AWDL traffic. To use Windows' existing network chooser, a driver would also have to expose a managed interface to Windows. See Microsoft's [WiFiCx overview](https://learn.microsoft.com/en-us/windows-hardware/drivers/netcx/wifi-wdf-class-extension-wificx).

A valid test would keep an active router connection on this same physical card while sending and receiving files over AWDL. It would verify the route, sustained connectivity, both transfers and recovery after the session ends. An Ethernet connection or a second radio cannot establish that result. We have not achieved it with this driver.
