# MT7925 driver installation and Wi-Fi recovery

The Windows driver is experimental. This project has **no production driver-signing keys**. The build produces an unsigned SYS and an INF. Use the [offline tests](../tests/Driver.Tests.ps1) for a software-only review. They load the script's function definitions and run them against mocks.

```powershell
powershell.exe -NoProfile -File .\tests\Driver.Tests.ps1
```

Installation replaces the selected card's Windows driver. The default dedicated package keeps the card assigned to AirDrop after AWDL stops and after a restart. An incorrect or unstable kernel driver can interrupt networking or crash Windows. Use a disposable lab system with a separate connection and local access. Save a trusted copy of the original MediaTek driver outside the PC before proceeding. Never run this over a connection that uses the target card.

## Requirements

- Windows 11 x64 build 26100 or newer, x64 PowerShell, the Windows SDK and WDK x64 tools.
- Exactly one present device for the supported PCI subsystem, with hardware ID `PCI\VEN_14C3&DEV_7925&SUBSYS_60001A3B&REV_00`. The starting driver must be the working MediaTek `mtkwecx` network driver with a signed `mtkwecx.inf`, `mtkwecx.cat` and `mtkwecx.sys` package.
- An existing Windows driver test environment provisioned by the lab owner. The script checks for test mode. It never modifies boot policy, certificate stores, Secure Boot or Memory Integrity.
- A local, administrator-controlled folder with exactly the original [INF](../driver/mt7925/mt7925_bringup.inf), a signed `mt7925_bringup.sys`, and a signed `mt7925_bringup.cat` covering those final files. Use the same trusted lab signer for the SYS and the catalog. Windows must already trust it. Obtain the signer thumbprint independently from the signing environment. Do not put keys, certificates, signed packages or device backups in Git.

For test-package preparation, see Microsoft's [driver test signing](https://learn.microsoft.com/en-us/windows-hardware/drivers/install/test-signing-driver-packages) and [SignTool](https://learn.microsoft.com/en-us/windows-hardware/drivers/devtest/signtool) documentation. A valid signature alone does not guarantee that the OS will load a driver.

## Check and install

From the repository root, run the read-only hardware check. It lists the current service, class, published INF and problem code. A working stock card should show `mtkwecx`, `Net` and problem code 0.

```powershell
.\tools\Driver.ps1
```

Stop any active AWDL session first. Use an elevated x64 PowerShell for Install and Restore. Adjust the SDK and WDK paths for the installed versions. Run the following tool selection block again when opening a new recovery shell.

```powershell
$kits = Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10'
$tools = @{
    SignTool = "$kits\bin\10.0.26100.0\x64\signtool.exe"
    DevCon   = "$kits\Tools\10.0.26100.0\x64\devcon.exe"
}
```

After verifying the source and signer, run the explicit install step.

```powershell
$package = Read-Host 'Absolute path of your signed lab package directory'
$signer = Read-Host 'Trusted signer certificate thumbprint (40 hex digits)'
.\tools\Driver.ps1 -Action Install -Package $package -SignerThumbprint $signer @tools
.\tools\Driver.ps1
```

The installer stages a verified copy in `%ProgramFiles%\AWDL-MT7925-Recovery\candidate`, exports the original signed driver to its sibling folder `stock`, checks the catalog against the INF and SYS, then records the device instance and published INF in `device.json`. These recovery files belong to this PC. Keep them private and intact. The script refuses to overwrite an existing recovery folder.

[Windows PnPUtil](https://learn.microsoft.com/en-us/windows-hardware/drivers/devtest/pnputil-command-syntax) stages the test driver. If Windows keeps the stock driver after successful staging, the script uses [WDK DevCon Update](https://learn.microsoft.com/en-us/windows-hardware/drivers/devtest/devcon-update) for the supported hardware ID. An install error after staging starts triggers a rollback attempt. Verify `mt7925_bringup`, class `System` and problem code 0 before [starting a session](session.md). For the session's `-DriverHash`, hash the signed SYS, since signing changes the file.

## Try the managed Wi-Fi package

Use a signed copy of the experimental [WiFiCx package](build-driver.md#experimental-wificx-image) in a folder with just `mt7925_wificx.inf`, `mt7925_wificx.sys`, and `mt7925_wificx.cat`. The managed trial accepts the working stock driver or this project's pinned dedicated INF as its starting point. It exports and verifies whichever package was running so the trial can return to that exact driver.

Create a local test-signed package from a reviewed unsigned build with the [lab packaging tool](../tools/Prepare-ManagedLabPackage.ps1). Use the unsigned SYS digest from the build you verified.

```powershell
.\tools\Prepare-ManagedLabPackage.ps1 -UnsignedBuild $build -UnsignedDriverHash $unsignedHash `
    -Output $newLabDirectory -SignTool $tools.SignTool
```

The tool signs the SYS first and generates the catalog from that file and the pinned INF. The output contains the three install files under `package`, a public certificate and a signing report with the signed SYS hash. It deletes the temporary personal signing key after use. The lab machine must explicitly trust the new certificate before installation. Check the trust of the original driver's catalog too, since the rollback procedure verifies it. [Windows driver test signing](https://learn.microsoft.com/en-us/windows-hardware/drivers/install/test-signing-driver-packages)

Run the read-only preflight with the lab package and the signer thumbprint from its report. It checks the active Driver Store package and the lab package separately, before creating a recovery folder. The installer repeats this check in the elevated session.

```powershell
.\tools\Driver.ps1 -PackageKind Managed -Action Preflight -Package $package -SignerThumbprint $signer -SignTool $tools.SignTool
```

```powershell
.\tools\Driver.ps1 -PackageKind Managed -Action Install -Package $package -SignerThumbprint $signer @tools
.\tools\Driver.ps1 -Action Check
```

Check for `mt7925_wificx` in class `Net` with problem code 0. That check verifies that the driver loaded. Use the [managed-station test](session.md#observe-windows-wi-fi-authorization) to check router connectivity and AirDrop separately. The trial keeps its recovery copy in `%ProgramFiles%\AWDL-MT7925-Managed-Recovery`.

Stop the watcher and AWDL session before restoring.

```powershell
.\tools\Driver.ps1 -PackageKind Managed -Action Restore @tools
.\tools\Driver.ps1 -Action Check
```

Restore verifies the recorded original and removes the exact managed package. If Windows selects a different driver after removal, the script attempts to rebind the saved original. The mocked trial covers restoring the dedicated driver. The managed install and rollback still need a live test.

## Restore Wi-Fi after a dedicated installation

Stop the session, wait for radio shutdown, then use the same tool paths and original PC. Restore expects a backup made by this script.

```powershell
.\tools\Driver.ps1 -Action Restore @tools
.\tools\Driver.ps1
```

Restore checks the card, saved stock package and driver store. It removes only the unique driver package matching the diagnostic INF digest. If necessary it reselects the saved stock package. Confirm the original driver is running and Wi-Fi works. Before another test, archive the whole recovery folder elsewhere on the same protected disk.

If Windows requests a restart, check the card again after reboot. If the script cannot confirm restoration, use Device Manager on the identified MT7925 to update the driver from the saved `stock` folder or the manufacturer's signed package. If a driver prevents normal startup, use Windows recovery or Safe Mode with the stock package. Do not guess a published `oem*.inf` number, force-remove unrelated packages, or retry installation over an incomplete recovery.

The reusable scripts have mock coverage. The original hardware test used a machine-specific installer and a temporary local test signature. A full install and restore cycle with these generalized scripts remains unverified.
