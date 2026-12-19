# Build and check the Windows helpers

All steps on this page run without administrator privileges or an installed driver. They use mocked inputs and local test processes. They never start a live radio session.

## Build

Use an x64 Visual Studio Developer PowerShell with Python 3.11, the Visual C++ x64 tools, the Windows SDK and Clang with LLD available. The tested setup used MSVC 14.44.35207, SDK 10.0.19041.0 for the helpers, and LLVM 22.1.6. Install the WDK and SDK 10.0.26100.0 separately if you plan to [build the driver](build-driver.md).

```powershell
git clone https://github.com/3esmit/awdl-windows.git
Set-Location awdl-windows
$vc = $env:VCToolsInstallDir.TrimEnd('\')
$sdk = $env:WindowsSdkDir.TrimEnd('\')
$clang = (Get-Command clang.exe -ErrorAction Stop).Source
$version = '10.0.19041.0'
py -3.11 .\awdl\build_clang.py --out .\artifacts\awdl --vc-root $vc --sdk-root $sdk --sdk-version $version --clang $clang
if ($LASTEXITCODE) { throw 'AWDL build or tests failed' }
py -3.11 .\radio\build_mt7925.py --out .\artifacts\radio --vc-root $vc --sdk-root $sdk --sdk-version $version
if ($LASTEXITCODE) { throw 'Radio build or tests failed' }
```

Use a fresh output directory for each invocation. The build scripts compile the helpers and run 11 AWDL and 6 radio test programs. The station tests use synthetic beacons. Pass `--mutations` to the radio build for additional checks that deliberately change the local test copies and require the tests to catch each change. The AWDL build probes the compiler's support for the upstream bitfield layout flag, including code generation. The frame serialization tests run with either layout.

Read `verification.json` in each output directory. Expect `success` to be true and `hardware_access` to be false. Each report includes the source and executable digests, the commands and their exit codes. Keep reports local because compiler arguments can contain user paths.

## Check the controller and bundle logic

```powershell
powershell.exe -NoProfile -File .\tests\Driver.Tests.ps1
if ($LASTEXITCODE) { throw 'Driver lifecycle tests failed' }
powershell.exe -NoProfile -File .\tests\Session.Tests.ps1
if ($LASTEXITCODE) { throw 'Session tests failed' }
py -3.11 -m unittest discover -s tests -p test_mt7925_station.py
if ($LASTEXITCODE) { throw 'Station tests failed' }
py -3.11 -m unittest discover -s tests -p test_prepare_bundle.py
if ($LASTEXITCODE) { throw 'Bundle tests failed' }
```

The PowerShell tests use simulated hardware, driver packages and helper processes. Tests for the Python bundler use fixtures. You can stop here for source review. To stage runtime files without activating a card, follow [bundle preparation](bundle.md).
