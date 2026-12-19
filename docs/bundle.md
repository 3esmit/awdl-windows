# Prepare a local x64 runtime bundle

After building the [AWDL daemon](../awdl/) and [radio helper](../radio/), run the [bundle tool](../tools/prepare_bundle.py) from the checkout root using Python 3.11. It needs no administrator privileges and never loads the driver, starts the helpers or opens the adapter.

The tool expects `artifacts/awdl/awdld.exe` and `artifacts/radio/winawdl_mt7925.exe`. Each build folder must contain a successful `verification.json` reporting `hardware_access: false` and a SHA-256 digest matching the executable. Build these files yourself from reviewed source. The report checks local consistency and cannot establish who built the executable.

## Choose one source for the runtime files

**Download from the publishers**

```powershell
py -3.11 .\tools\prepare_bundle.py --download
```

This fetches [Wintun 0.14.1](https://www.wintun.net/builds/wintun-0.14.1.zip) from WireGuard and [MediaTek firmware](https://kernel.googlesource.com/pub/scm/linux/kernel/git/firmware/linux-firmware/+/3c11e660d3a8f8b35e12809b4b721a722b597148/mediatek/mt7925/) and its [license](https://kernel.googlesource.com/pub/scm/linux/kernel/git/firmware/linux-firmware/+/3c11e660d3a8f8b35e12809b4b721a722b597148/LICENSES/LICENCE.mediatek) from linux-firmware. The versions follow the [upstream dependency list](https://github.com/Dy1an-Zou/Airdrop-for-Windows/blob/b0c3de0b8a95de101ea5e24e63deea35d281b7a9/docs/DEPENDENCIES.json). The tool checks the Wintun ZIP digest before reading its amd64 DLL and license. It verifies all five files against pinned hashes in both modes.

**Use existing files offline**

```powershell
py -3.11 .\tools\prepare_bundle.py --offline .\prerequisites
```

Provide the original bytes, including the original line endings of the license files.

```text
prerequisites/
  runtime/
    wintun.dll
    LICENSE.txt
  firmware/
    WIFI_MT7925_PATCH_MCU_1_1_hdr.bin
    WIFI_RAM_CODE_MT7925_1_1.bin
    LICENCE.mediatek
```

## Use the result

The seven files land in a fresh `artifacts/bundle` directory. Use `--artifacts` to select a different build root and `--out` to choose a different output directory. Existing output is preserved. Keep the license files with the runtime and review their distribution terms. Keep firmware, DLLs and local builds out of source control.

Follow [session setup](session.md) separately. The session controller also checks the Wintun signature. The [driver](driver.md) is a separate prerequisite.

To test the bundle tool with synthetic inputs and no network requests, run the following command.

```powershell
py -3.11 -m unittest discover -s tests -p test_prepare_bundle.py
```
