# License map

The components retain their original licenses and notices. Start with the license and file headers of the component you are using.

| Component | License and source |
| --- | --- |
| Windows AWDL daemon and OWL, including the QoS changes | [GPL-3.0-or-later](awdl/LICENSE) and [OWL license](upstream/owl/COPYING). Copyright The Open Wireless Link Project, Milan Stute and contributors. Individual exceptions are marked in the files. |
| MT7925 radio helper | [GPL-2.0-only](radio/LICENSE) with separate notices in individual headers |
| Driver | [BSD-3-Clause-Clear](driver/mt7925/LICENSE). See [driver source references](driver/mt7925/SOURCES.md). |
| winawdl components | [MIT](licenses/winawdl-MIT.txt), Raphaël Richaud |
| radiotap | [ISC](upstream/owl/radiotap/COPYING) |
| OWL logging and SipHash dependencies | [rxi/log MIT](licenses/rxi-log-MIT.txt) and [libsodium ISC](licenses/libsodium-1.0.16-ISC.txt) |
| New standalone scripts in `tools/`, tests in `tests/` and documentation in this repository | [MIT](licenses/tools-MIT.txt) |

The source import comes from [Dy1an-Zou/Airdrop-for-Windows at b0c3de0](https://github.com/Dy1an-Zou/Airdrop-for-Windows/tree/b0c3de0b8a95de101ea5e24e63deea35d281b7a9). The original component map is [here](https://github.com/Dy1an-Zou/Airdrop-for-Windows/blob/b0c3de0b8a95de101ea5e24e63deea35d281b7a9/LICENSE). The application, artwork and AirDrop transfer engine are outside this import.

The [Wintun](https://www.wintun.net/) prebuilt DLL and [MediaTek firmware](https://kernel.googlesource.com/pub/scm/linux/kernel/git/firmware/linux-firmware/+/3c11e660d3a8f8b35e12809b4b721a722b597148/LICENSES/LICENCE.mediatek) are acquired separately. Their terms are staged with them as `LICENSE.txt` and `LICENCE.mediatek`. No device firmware, Wintun binary, signing material or Microsoft development kit is distributed in this source tree.
