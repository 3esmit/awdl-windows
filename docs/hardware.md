# Hardware scope and Wi-Fi coexistence

The tested setup is an x64 PC with a MediaTek MT7925, hardware ID `PCI\VEN_14C3&DEV_7925&SUBSYS_60001A3B&REV_00`. Check the hardware ID in Device Manager. A matching product name alone is insufficient. The same chip can ship with several subsystem IDs.

| Configuration | Router Wi-Fi on that MT7925 | AWDL on that MT7925 |
| --- | --- | --- |
| Stock Windows MediaTek driver, as tested | Available | No AWDL interface |
| This dedicated driver, idle | Unavailable | Ready for an explicit session |
| This driver with the radio helper and OWL running | Unavailable | IPv6 link through Wintun |

## Why the Wi-Fi tile can disappear

The [INF](../driver/mt7925/mt7925_bringup.inf) binds the physical adapter as a System device. Windows no longer has a wireless LAN interface on that card. The [radio driver](../driver/mt7925/radio_device.h) offers one session for channel management and frame exchange. The [transmit path](../driver/mt7925/tx_init.h) provisions a single monitor context. The standalone controller runs the tested fixed-channel configuration on channel 6.

The virtual `awdl0` interface is for peer traffic. It supplies no router association, DHCP service or default internet route. Stopping a session releases the AWDL interface. Only [restoring the original driver](driver.md#restore-wi-fi) returns this card to Windows Wi-Fi.

## What simultaneous operation would require

Supporting both on one MT7925 would require a managed station context alongside AWDL, an authenticated station data path and scheduling that keeps the router association alive during AWDL traffic. To use Windows' existing network chooser, a driver would also have to expose a managed interface to Windows. See Microsoft's [WiFiCx overview](https://learn.microsoft.com/en-us/windows-hardware/drivers/netcx/wifi-wdf-class-extension-wificx).

A valid test would keep an active router connection on this same physical card while sending and receiving files over AWDL. It would verify the route, sustained connectivity, both transfers and recovery after the session ends. An Ethernet connection or a second radio cannot establish that result. We have not achieved it with this driver.
