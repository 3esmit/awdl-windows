# Reproduce the RustyFiles preview

## Software checks without a radio

From a RustyFiles clone with its [Windows development prerequisites](https://github.com/gelenmedya/rustyfiles/blob/main/CONTRIBUTING.md) installed, check out [PR #3970](https://github.com/gelenmedya/rustyfiles/pull/3970) in a clean working directory.

```powershell
gh pr checkout 3970 --repo gelenmedya/rustyfiles
$env:RUSTYFILES_MULTI_INSTANCE = '1'
$env:RUSTYFILES_CONFIG_DIR = Join-Path $env:TEMP ([guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $env:RUSTYFILES_CONFIG_DIR | Out-Null
cargo test --locked -p rf-app -p rf-win -p rf-nearby --lib airdrop
if ($LASTEXITCODE) { throw 'AirDrop tests failed' }
powershell.exe -NoProfile -File .\tools\airdrop-bridge.test.ps1
if ($LASTEXITCODE) { throw 'Bridge tests failed' }
cargo build --locked -p rf-app --bin rustyfiles
if ($LASTEXITCODE) { throw 'RustyFiles build failed' }
$inbox = Join-Path $env:RUSTYFILES_CONFIG_DIR 'Inbox'
New-Item -ItemType Directory -Path $inbox | Out-Null
[IO.File]::WriteAllText((Join-Path $inbox 'AirDrop-test.txt'), 'AirDrop test from Windows')
$env:RF_INWINDOW_MENU = '1'
& .\target\debug\rustyfiles.exe $inbox
```

The Rust tests include an IPv6 loopback sender and receiver. The bridge tests mock process and adapter cleanup. Leave the window unelevated.

Open **Settings → Context menu** and verify that **Show AirDrop commands (experimental)** starts off. Turn it on. With no usable AWDL interface, right-click the test file and then empty space in the folder. Both menus should still omit AirDrop. Opening a menu checks local interfaces in the background. It never starts a radio session or searches for phones.

## Lab hardware

1. Check the [hardware limitations](hardware.md). Prepare a PC with a separate network connection, the matching MT7925 and a lab-managed Windows signing environment. The RustyFiles controller also requires an existing RustyFiles replacement-shell session with ShellGuard. A standalone file manager window cannot take over Wi-Fi.
2. In the **awdl-windows** clone, [build the helpers](build.md), [prepare the bundle](bundle.md), and [build](build-driver.md) and [install](driver.md) the dedicated driver using your own signed lab package. Record SHA-256 digests from the build reports and your final signed SYS. We have no production signing keys.
3. Use **one** controller. For this test, run the RustyFiles bridge in the **RustyFiles** checkout from an administrator PowerShell. Leave the standalone `Session.ps1` controller stopped. Substitute the actual trusted digests, local country code, bundle directory and the exact path of the test app. Adjust the app path if Cargo uses a different target directory.

```powershell
$options = @{
    Bundle     = 'C:\path\to\awdl-windows\artifacts\bundle'
    RustyFiles = (Resolve-Path .\target\debug\rustyfiles.exe).Path
    Country    = '<local two-letter country code>'
    RadioHash  = '<SHA256 of winawdl_mt7925.exe>'
    DaemonHash = '<SHA256 of awdld.exe>'
    DriverHash = '<SHA256 of the signed mt7925_bringup.sys>'
    Seconds    = 600
}
.\tools\airdrop-bridge.ps1 @options -Check
.\tools\airdrop-bridge.ps1 @options
```

The controller creates temporary inbound rules for UDP 5353 and TCP 8770 scoped to the preview executable and IPv6 link-local peers on `awdl0`. Check `Get-NetAdapter -Name awdl0` and the current `session.log` under the newest `%ProgramFiles%\RustyFiles-AWDL-*` folder. Wait for **Ready on awdl0**.

## Transfer one file in each direction

Keep **Show AirDrop commands (experimental)** on and reopen the menu after the link is ready. Allow a moment for the command to appear. Unlock the iPhone, enable Wi-Fi and Bluetooth, and set AirDrop to **Everyone for 10 Minutes**. Use disposable files. The preview does not verify device names against Apple accounts.

- **Windows to iPhone** — Right-click the test file, choose **Send via AirDrop (preview)…**, select only the intended phone, click **Send file** and accept the offer on the phone. Check the file on the phone.
- **iPhone to Windows** — Right-click empty space in a local NTFS folder and choose **Receive via AirDrop (preview)…**. Within 60 seconds open **Share → AirDrop** on a single photo, select **RustyFiles** and accept the expected offer in Windows. Verify the saved file. The preview supports one file per operation up to 512 MiB.

Let the controller expire or create an empty `stop` file in the bundle folder to request a clean stop. Wait for the controller to exit and verify `stopped.ok` in its session folder. Remove only your own empty stop file before reuse. This driver permits one start per device generation. Repeat sessions require a restart of the dedicated device after verified shutdown. The RustyFiles and standalone controllers use separate shutdown records. Do not use one controller's records to authorize a restart with the other. Follow [recovery](driver.md#restore-wi-fi) to return the adapter to Windows.

## What was verified

Windows 11 Pro x64 build 26300, RustyFiles preview and the supported MT7925 were used for the manual tests. The iPhone 16 Pro Max on iOS 26.6 transferred both ways on the original daemon. The iPhone 17 Pro on iOS 26.1 reached the offer after the daemon used best-effort QoS on both direct and multicast data. A subsequent HEIC upload exposed a separate DVZip size limit in RustyFiles. The receiver accepted 128 KiB blocks after that fix. The phone also received the 25-byte text file from Windows.

The phone transfers used local test signing and the RustyFiles session controller. They preceded the new switch. With the switch enabled on the [channel 149 test](hardware.md#channel-149-hardware-test), both commands appeared while the link was active and disappeared when the menus were reopened after shutdown. That session did not test a transfer. The full installation, session and recovery procedure has yet to be tested on a fresh machine.
