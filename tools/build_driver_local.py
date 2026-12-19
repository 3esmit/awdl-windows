"""Build the unsigned x64 MT7925 driver using an installed WDK, entirely offline."""

import argparse
import ast
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile

from prepare_bundle import DEPENDENCIES, check

SOURCE = Path(__file__).resolve().parents[1] / "driver" / "mt7925"
DRIVER = "mt7925_bringup"
STATION_DRIVER = "mt7925_wificx"
KMDF = "1.33"
WIFICX = "1.0"
NETADAPTER = "2.2"


def sources():
    # Preserve the upstream link order without executing its NuGet download step.
    tree = ast.parse((SOURCE / "build_driver.py").read_text(encoding="utf-8"))
    loops = [node for node in ast.walk(tree) if isinstance(node, ast.For)
             and isinstance(node.target, ast.Name) and node.target.id == "source"]
    if len(loops) != 1:
        raise ValueError("Review the upstream build script before updating the source order")
    names = ast.literal_eval(loops[0].iter)
    if not names or sorted(names) != sorted(path.name for path in SOURCE.glob("*.c")):
        raise ValueError("The driver source files differ from the upstream build list")
    return names


def verify_unsigned(binary):
    data = binary.read_bytes()
    pe = struct.unpack_from("<I", data, 60)[0]
    opt = pe + 24
    if (data[:2] != b"MZ" or data[pe:pe + 4] != b"PE\0\0"
            or struct.unpack_from("<H", data, pe + 4)[0] != 0x8664
            or struct.unpack_from("<H", data, opt)[0] != 0x20B
            or struct.unpack_from("<H", data, opt + 68)[0] != 1
            or struct.unpack_from("<II", data, opt + 112 + 4 * 8) != (0, 0)):
        raise ValueError("Expected a native AMD64 PE32+ image with an empty certificate table")


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def station_firmware(work, folder, country, channel):
    names = ("LICENCE.mediatek", "WIFI_MT7925_PATCH_MCU_1_1_hdr.bin", "WIFI_RAM_CODE_MT7925_1_1.bin")
    license_bytes, patch, ram = (check(name, (folder / name).read_bytes(), DEPENDENCIES[name])
                                 for name in names)
    bundle = struct.pack("<IIII", 0x3546574D, 1, len(patch), len(ram)) + patch + ram
    generated = work / "station_firmware.c"
    with generated.open("w", encoding="ascii") as handle:
        handle.write('#include "device.h"\n#include "managed/managed_station.h"\n')
        handle.write("const uint8_t MtCxFirmware[] = {\n")
        for i in range(0, len(bundle), 16):
            handle.write("    " + ",".join(f"0x{byte:02x}" for byte in bundle[i:i + 16]) + ",\n")
        handle.write("};\nconst uint32_t MtCxFirmwareBytes = sizeof(MtCxFirmware);\n")
        handle.write(f"const mt_radio_config MtCxRadioConfig = "
                     f"{{{{'{country[0]}','{country[1]}'}},{{0,0}},0,{channel},{channel},20,0,18}};\n")
    return generated, license_bytes, bundle


def build(vc, sdk, version, out, station=None, station_package=False):
    tools = vc / "bin/Hostx64/x64"
    compiler = tools / "cl.exe"
    linker = tools / "link.exe"
    infverif = sdk / "Tools" / version / "x64/InfVerif.exe"
    inf2cat = sdk / "bin" / version / "x86/Inf2Cat.exe"
    includes = [vc / "include", *(sdk / "Include" / version / d for d in ("km", "shared", "ucrt")),
                sdk / "Include/wdf/kmdf" / KMDF]
    libs = [sdk / "Lib" / version / "km/x64", sdk / "Lib/wdf/kmdf/x64" / KMDF]
    driver = DRIVER
    defines = []
    extension_libs = []
    if station:
        driver = STATION_DRIVER
        includes.extend([sdk / "Include" / version / "km/wificx" / WIFICX,
                         sdk / "Include" / version / "km/netcx/kmdf/adapter" / NETADAPTER,
                         sdk / "Include" / version / "shared/netcx/shared/1.0",
                         sdk / "Include" / version / "km/wlan/2.0"])
        libs.extend([sdk / "Lib" / version / "km/x64/wificx" / WIFICX,
                     sdk / "Lib" / version / "km/x64/netcx/kmdf/adapter" / NETADAPTER,
                     sdk / "Lib" / version / "km/x64/wlan/2.0"])
        defines = ["/DMT7925_WIFICX"]
        extension_libs = ["wificxstub.lib", "netadaptercxstub.lib", "WificxTLVGenParse.lib"]
    required = [compiler, linker, *includes, *libs]
    if not station or station_package:
        required.append(infverif)
    if station_package:
        required.append(inf2cat)
    for path in required:
        if not path.exists():
            raise FileNotFoundError(f"Missing MSVC, SDK or WDK component: {path}")
    inputs = [SOURCE / name for name in sources()]
    out.parent.mkdir(parents=True, exist_ok=True)
    # Keep partial results private until the compiler, linker and INF checks pass.
    with tempfile.TemporaryDirectory(prefix="mt7925-", dir=out.parent) as tmp:
        work = Path(tmp)
        result = work / "result"
        result.mkdir()
        env = {k: v for k, v in os.environ.items()
               if k.upper() not in ("CL", "_CL_", "LINK", "_LINK_", "LIB", "LIBPATH", "INCLUDE")}
        env.update(TEMP=tmp, TMP=tmp, VSLANG="1033")

        def run(*args):
            subprocess.run(args, cwd=work, env=env, check=True)

        wdk_flags = ["/D_AMD64_", "/D_WIN64", "/D_WIN32_WINNT=0x0A00", "/DNTDDI_VERSION=0x0A00000C",
                     "/DKMDF_VERSION_MAJOR=1", "/DKMDF_VERSION_MINOR=33", "/external:W0",
                     *("/external:I" + str(p) for p in includes)]
        if station:
            firmware, license_bytes, firmware_bundle = station_firmware(work, *station)
            inputs.extend(SOURCE / "managed" / name for name in (
                "wificx_station.c", "wificx_tasks.c", "wificx_packets.c", "scan.c", "wdi_connect.c", "wdi_keys.c",
                "wdi_tlv_memory.cpp"))
            inputs.append(firmware)
            (result / "LICENCE.mediatek").write_bytes(license_bytes)
        objects = []
        for source in inputs:
            obj = source.name + ".obj"
            run(compiler, "/nologo", "/c", "/W4", "/WX", "/kernel", "/Zl", "/GS", "/guard:cf",
                *wdk_flags, *defines, "/I" + str(SOURCE), "/Fo" + obj, source)
            objects.append(obj)
        binary = result / (driver + ".sys")
        run(linker, "/nologo", "/driver:wdm", "/release", "/subsystem:native",
            "/entry:FxDriverEntry", "/nodefaultlib", "/machine:x64", "/integritycheck",
            "/guard:cf", "/dynamicbase", "/nxcompat", "/out:" + str(binary),
            *("/libpath:" + str(p) for p in libs), *objects, "ntoskrnl.lib", "hal.lib",
            "wmilib.lib", "WdfDriverEntry.lib", "WdfLdr.lib", "BufferOverflowFastFailK.lib", *extension_libs)
        verify_unsigned(binary)
        if station and firmware_bundle not in binary.read_bytes():
            raise ValueError("The linked driver does not contain the complete pinned firmware bundle")
        if station:
            # Exercise the same WDK wire codec without loading a driver.
            test = SOURCE.parents[1] / "tests/mt7925_wdi_connect.c"
            run(compiler, "/nologo", "/c", "/W4", "/WX", "/MT", *wdk_flags, test)
            run(compiler, "/nologo", "/c", "/W4", "/WX", "/MT", *wdk_flags, "/Fowdi_connect_test.obj",
                SOURCE / "managed/wdi_connect.c")
            run(compiler, "/nologo", "/c", "/W4", "/WX", "/MT", *wdk_flags, "/Fowdi_keys_test.obj",
                SOURCE / "managed/wdi_keys.c")
            run(compiler, "/nologo", "/c", "/W4", "/WX", "/MT", "/DMT_WDI_CODEC_TEST", "/external:W0",
                *("/external:I" + str(p) for p in (*includes[:1], sdk / "Include" / version / "um",
                                                   sdk / "Include" / version / "shared",
                                                   sdk / "Include" / version / "ucrt")),
                "/Fowdi_tlv_memory_test.obj", SOURCE / "managed/wdi_tlv_memory.cpp")
            test_libs = [vc / "lib/x64", sdk / "Lib" / version / "um/x64", sdk / "Lib" / version / "ucrt/x64",
                         sdk / "Lib" / version / "km/x64/wlan/2.0"]
            run(linker, "/nologo", "/subsystem:console", "/out:wdi_connect_test.exe",
                *("/libpath:" + str(p) for p in test_libs), "mt7925_wdi_connect.obj",
                "wdi_connect_test.obj", "wdi_keys_test.obj", "wdi_tlv_memory_test.obj",
                "WificxTLVGenParse.lib", "ntdll.lib")
            run(work / "wdi_connect_test.exe")
        shutil.copyfile(SOURCE / "LICENSE", result / "LICENSE")
        modes = []
        if not station or station_package:
            inf = result / (driver + ".inf")
            inf_source = SOURCE / "managed" if station else SOURCE
            shutil.copyfile(inf_source / inf.name, inf)
            modes = ["/w", "/h", "/u"]
            for mode in modes:
                run(infverif, mode, "/v", inf)
            if station_package:
                run(inf2cat, f"/driver:{result}", "/os:10_GE_X64", "/nocat")
        report = {
            "stage": "linked_unsigned_not_installed", "architecture": "AMD64",
            "sdk": version, "kmdf": KMDF, "msvc": vc.name, "infverif": modes,
            "source_sha256": {p.name: digest(p) for p in sorted(SOURCE.iterdir())
                              if p.suffix in (".c", ".h", ".inf") or p.name == "build_driver.py"},
            "sha256": digest(binary), "bytes": binary.stat().st_size,
        }
        if station:
            report["station"] = {
                "country": station[1], "channel": station[2],
                "firmware_sha256": hashlib.sha256(firmware_bundle).hexdigest(),
                "wificx": WIFICX, "netadaptercx": NETADAPTER, "offline_wdi_codec_test": "passed",
                "experimental_inf": station_package,
            }
            report["source_sha256"].update({
                p.relative_to(SOURCE).as_posix(): digest(p) for p in sorted((SOURCE / "managed").iterdir())
                if p.suffix in (".c", ".cpp", ".h") or (station_package and p.suffix == ".inf")
            })
        (result / "build-report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        result.rename(out)
        print(f"Unsigned driver in {out}, SHA-256 {report['sha256']}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--vc-root", type=Path, default=os.getenv("VCToolsInstallDir"),
                        help="MSVC version directory (defaults to VCToolsInstallDir)")
    parser.add_argument("--sdk-root", type=Path, default=os.getenv("WindowsSdkDir"),
                        help="Windows Kits/10 directory (defaults to WindowsSdkDir)")
    parser.add_argument("--sdk-version", default="10.0.26100.0")
    parser.add_argument("--out", type=Path, default=Path("artifacts/kernel"))
    parser.add_argument("--station-firmware", type=Path, help="Build the experimental WiFiCx image with pinned firmware")
    parser.add_argument("--station-country", help="Two-letter country code for the experimental image")
    parser.add_argument("--station-channel", type=int, choices=(36, 40, 44, 48, 149, 153, 157, 161, 165))
    parser.add_argument("--station-package", action="store_true", help="Include and validate the experimental station INF")
    args = parser.parse_args()
    if not args.vc_root or not args.sdk_root:
        parser.error("Set --vc-root and --sdk-root or run in a Visual Studio developer shell")
    if not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+\.[0-9]+", args.sdk_version):
        parser.error("Expected a four-part SDK version")
    if args.out.exists():
        parser.error("Choose a fresh output directory")
    station = None
    if any((args.station_firmware, args.station_country, args.station_channel, args.station_package)):
        if not args.station_firmware or not args.station_channel or not re.fullmatch("[A-Z]{2}", args.station_country or ""):
            parser.error("Station build needs --station-firmware, --station-country and --station-channel")
        station = (args.station_firmware.resolve(), args.station_country, args.station_channel)
    try:
        build(args.vc_root.resolve(), args.sdk_root.resolve(), args.sdk_version, args.out.resolve(),
              station, args.station_package)
    except (OSError, ValueError, struct.error, subprocess.CalledProcessError) as exc:
        parser.exit(1, f"Driver build failed: {exc}\n")


if __name__ == "__main__":
    main()
