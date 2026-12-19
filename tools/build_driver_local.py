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


SOURCE = Path(__file__).resolve().parents[1] / "driver" / "mt7925"
DRIVER = "mt7925_bringup"
KMDF = "1.33"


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


def build(vc, sdk, version, out):
    tools = vc / "bin/Hostx64/x64"
    compiler = tools / "cl.exe"
    linker = tools / "link.exe"
    infverif = sdk / "Tools" / version / "x64/InfVerif.exe"
    includes = [vc / "include", *(sdk / "Include" / version / d for d in ("km", "shared", "ucrt")),
                sdk / "Include/wdf/kmdf" / KMDF]
    libs = [sdk / "Lib" / version / "km/x64", sdk / "Lib/wdf/kmdf/x64" / KMDF]
    for path in (compiler, linker, infverif, *includes, *libs):
        if not path.exists():
            raise FileNotFoundError(f"Missing MSVC, SDK or WDK component: {path}")
    names = sources()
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

        objects = []
        for name in names:
            obj = name + ".obj"
            run(compiler, "/nologo", "/c", "/W4", "/WX", "/kernel", "/Zl", "/GS", "/guard:cf",
                "/D_AMD64_", "/D_WIN64", "/D_WIN32_WINNT=0x0A00", "/DNTDDI_VERSION=0x0A00000C",
                "/DKMDF_VERSION_MAJOR=1", "/DKMDF_VERSION_MINOR=33", "/external:W0",
                *("/external:I" + str(p) for p in includes), "/Fo" + obj, SOURCE / name)
            objects.append(obj)
        binary = result / (DRIVER + ".sys")
        run(linker, "/nologo", "/driver:wdm", "/release", "/subsystem:native",
            "/entry:FxDriverEntry", "/nodefaultlib", "/machine:x64", "/integritycheck",
            "/guard:cf", "/dynamicbase", "/nxcompat", "/out:" + str(binary),
            *("/libpath:" + str(p) for p in libs), *objects, "ntoskrnl.lib", "hal.lib",
            "wmilib.lib", "WdfDriverEntry.lib", "WdfLdr.lib", "BufferOverflowFastFailK.lib")
        verify_unsigned(binary)
        inf = result / (DRIVER + ".inf")
        shutil.copyfile(SOURCE / inf.name, inf)
        shutil.copyfile(SOURCE / "LICENSE", result / "LICENSE")
        modes = ["/w", "/h", "/u"]
        for mode in modes:
            run(infverif, mode, "/v", inf)
        report = {
            "stage": "linked_unsigned_not_installed", "architecture": "AMD64",
            "sdk": version, "kmdf": KMDF, "msvc": vc.name, "infverif": modes,
            "source_sha256": {p.name: digest(p) for p in sorted(SOURCE.iterdir())
                              if p.suffix in (".c", ".h", ".inf") or p.name == "build_driver.py"},
            "sha256": digest(binary), "bytes": binary.stat().st_size,
        }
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
    args = parser.parse_args()
    if not args.vc_root or not args.sdk_root:
        parser.error("Set --vc-root and --sdk-root or run in a Visual Studio developer shell")
    if not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+\.[0-9]+", args.sdk_version):
        parser.error("Expected a four-part SDK version")
    if args.out.exists():
        parser.error("Choose a fresh output directory")
    try:
        build(args.vc_root.resolve(), args.sdk_root.resolve(), args.sdk_version, args.out.resolve())
    except (OSError, ValueError, struct.error, subprocess.CalledProcessError) as exc:
        parser.exit(1, f"Driver build failed: {exc}\n")


if __name__ == "__main__":
    main()
