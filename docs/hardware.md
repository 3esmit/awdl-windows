# Hardware scope and Wi-Fi coexistence

The tested setup is an x64 PC with a MediaTek MT7925, hardware ID `PCI\VEN_14C3&DEV_7925&SUBSYS_60001A3B&REV_00`. Check the hardware ID in Device Manager. A matching product name alone is insufficient. The same chip can ship with several subsystem IDs.

| Configuration | Router Wi-Fi on that MT7925 | AWDL on that MT7925 |
| --- | --- | --- |
| Stock Windows MediaTek driver, as tested | Available | No AWDL interface |
| This dedicated driver, idle | Unavailable | Ready for an explicit session |
| This driver with the radio helper and OWL running | Unavailable | IPv6 link through Wintun |
| Experimental station context | Unassociated, no IP traffic | Untested on hardware |

## Why the Wi-Fi tile can disappear

The [INF](../driver/mt7925/mt7925_bringup.inf) binds the physical adapter as a System device. Windows no longer has a wireless LAN interface on that card. The [radio driver](../driver/mt7925/radio_device.h) offers one session for channel management and frame exchange. The [transmit path](../driver/mt7925/tx_init.h) provisions a single monitor context. The standalone controller runs the tested fixed-channel configuration on channel 6.

The virtual `awdl0` interface is for peer traffic. It supplies no router association, DHCP service or default internet route. Stopping a session releases the AWDL interface. Only [restoring the original driver](driver.md#restore-wi-fi) returns this card to Windows Wi-Fi.

## Station context experiment

The default session uses one interface. With the optional `-StationContext` switch the [session controller](../tools/Session.ps1) asks the [radio helper](../radio/mt7925_bridge.h) to reserve a second interface on the same channel. The experiment checks whether the firmware accepts the two configurations together. It does not scan, request credentials, join a network or create a Windows Wi-Fi adapter.

The [driver](../driver/mt7925/radio_session.c) first assigns the random AWDL address to interface 0. It then uses the permanent address reported by the card for station 1. It waits for firmware acknowledgement at each step. The two interfaces use separate hardware table entries, 19 and 18. The layout follows the pinned mt76 [interface allocation](https://github.com/openwrt/mt76/blob/467ae2e3f190baf737e15e318906da0dc7d0ab91/mt7925/main.c#L377-L443) and [firmware commands](https://github.com/openwrt/mt76/blob/467ae2e3f190baf737e15e318906da0dc7d0ab91/mt76_connac_mcu.c#L1194-L1303).

The driver rejects address collisions and channel changes. Firmware errors stop the session. The helper requires a successful version 2 address request and never retries with version 1. The old driver rejects that request. The normal version 1 transaction is unchanged.

### Offline verification

With Python 3.11 and Clang on the path, run these from the repository root.

```powershell
py -3.11 -m unittest discover -s tests -p test_mt7925_station.py
if ($LASTEXITCODE) { throw 'Station protocol test failed' }
powershell.exe -NoProfile -File .\tests\Session.Tests.ps1
if ($LASTEXITCODE) { throw 'Session tests failed' }
```

The C harness runs the driver request handler and channel policy against simulated firmware. It checks command bytes, duplicate setup, conflicting addresses, invalid requests, outstanding traffic, stop, removal, timeouts and rejected commands. The [helper build](build.md) also tests the radio side. No hardware is accessed by these checks.

### Hardware verification still needed

Use a lab device with a recovery path and matching driver and helper built from this branch. The INF is unchanged, so identify the installed driver by its signed SYS digest. The [installation tool](driver.md) requires a stock adapter. It cannot upgrade the dedicated driver in place. Use the original installation's recovery procedure first if needed.

For the [standalone session](session.md#start) only, the opt-in start command is `.\tools\Session.ps1 -Action Start @session -StationContext`. A successful preflight alone says nothing about firmware support. The controller waits for both the unassociated station message in `radio.err` and the verified `awdl0` interface. Verify AirDrop in both directions and a clean stop before attempting further driver work. No ordinary Wi-Fi connection is expected at this stage.

## What simultaneous operation would require

After validating the second context, the driver still needs router association, authentication, a network data path and scheduling that keeps the router connection alive during AWDL traffic. The fixed 2.4 GHz channel 6 session cannot serve a 5 GHz router on a different channel. To use Windows' existing network chooser, a driver would also have to expose a managed interface to Windows. See Microsoft's [WiFiCx overview](https://learn.microsoft.com/en-us/windows-hardware/drivers/netcx/wifi-wdf-class-extension-wificx).

A valid test would keep an active router connection on this same physical card while sending and receiving files over AWDL. It would verify the route, sustained connectivity, both transfers and recovery after the session ends. An Ethernet connection or a second radio cannot establish that result. We have not achieved it with this driver.
