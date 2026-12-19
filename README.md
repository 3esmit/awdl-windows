# AWDL for Windows

An experimental Apple Wireless Direct Link (AWDL) interface for Windows 11 x64. We built this project for [RustyFiles](https://github.com/gelenmedya/rustyfiles/pull/3970) so a Windows file manager could exchange a file with the built-in AirDrop picker on an iPhone. Other applications can use the same link.

The radio helper talks to a dedicated MediaTek MT7925. The OWL daemon exposes an IPv6 interface called `awdl0` through Wintun. An application binds sockets to that interface and implements its own discovery, consent and transfer protocol. RustyFiles handles those parts for AirDrop.

> [!NOTE]
> **Experimental branch.** An MT7925 accepted a [second station](docs/hardware.md#station-context-experiment). On [channel 149](docs/hardware.md#channel-149-hardware-test) the helper received router beacons alongside AWDL traffic. This station cannot join a router yet. The phone transfers below used the original dedicated driver. See [the tested baseline](https://github.com/3esmit/awdl-windows/tree/78f4fe1ba2ac6b8f87b5b7f71ae2ce7230865435) for that setup.

> [!WARNING]
> **We do not have production driver-signing keys.** The build produces an unsigned experimental kernel driver. We provide no production-signed package, signing credentials or test certificates. The phone tests used a locally test-signed build in a Windows driver development environment. Start with the offline checks. Read the [driver and recovery guide](docs/driver.md) before making any hardware changes.

> [!IMPORTANT]
> **The driver takes exclusive control of the card.** Ordinary Wi-Fi on the MT7925 stops when you install it and stays unavailable until you restore the stock driver, even after AWDL stops or Windows restarts. Use Ethernet or a separate Wi-Fi adapter for internet access. Concurrent router Wi-Fi and AWDL on this card are [not implemented](docs/hardware.md).

## What you can try

| Goal | Start here |
| --- | --- |
| Review without hardware or elevation | [Build the helpers and run the offline tests](docs/build.md) |
| Build an unsigned driver with an installed WDK | [Build the MT7925 driver](docs/build-driver.md) |
| Prepare Wintun and firmware locally | [Assemble a verified bundle](docs/bundle.md) |
| Install a trusted lab package or return to regular Wi-Fi | [Installation and recovery](docs/driver.md) |
| Use AWDL from your own app | [Run and stop a standalone session](docs/session.md) |
| Reproduce the iPhone tests | [Test with RustyFiles](docs/rustyfiles.md) |

The standalone controller runs on demand for up to ten minutes. It leaves application firewall policies to the caller. The repository contains source code and test tools. It has no dependency on RustyFiles, NekoDrop or a web service.

## Tested hardware

The supported hardware ID is `PCI\VEN_14C3&DEV_7925&SUBSYS_60001A3B&REV_00`. The INF targets Windows builds 26100 and later. Other MT7925 subsystems, ARM64, Windows 10 and other chipsets are unverified.

| Phone | Windows to phone | Phone to Windows | Daemon tested |
| --- | --- | --- | --- |
| iPhone 16 Pro Max, iOS 26.6 | Passed | Passed | Original daemon |
| iPhone 17 Pro, iOS 26.1 | Passed | Passed | With the QoS change in this repository |

These were manual RustyFiles tests on Windows 11 Pro x64 build 26300. The 17 Pro test included a text file sent to the phone and a HEIC photo received on Windows. Those transfers used an earlier machine-specific setup. The standalone session controller was subsequently tested with an unassociated second interface. The generalized installer has only been tested offline. See [test scope](docs/rustyfiles.md#what-was-verified).

## Source and credits

We adapted the radio, driver and OWL port from [Dy1an-Zou/Airdrop-for-Windows](https://github.com/Dy1an-Zou/Airdrop-for-Windows/tree/b0c3de0b8a95de101ea5e24e63deea35d281b7a9). The [first commit](https://github.com/3esmit/awdl-windows/commit/d8cf25059c2c1beaebe79cd99ec2cf87649ab39e) preserves the selected upstream files byte for byte. Our changes include best-effort QoS for both unicast and multicast data, regression checks, local build tools and a standalone controller.

Thanks to the [Open Wireless Link project](https://github.com/seemoo-lab/owl), [winawdl](https://github.com/raph559/winawdl), the [mt76 contributors](driver/mt7925/SOURCES.md) and the authors of the Windows port. [Licenses and notices](LICENSE.md) apply per component.
