"""Stage the two locally built AWDL helpers and their pinned runtime dependencies."""

import argparse
import base64
import hashlib
import http.client
import io
import json
from pathlib import Path
import tempfile
import urllib.request
import zipfile


BUILDS = {"awdl": "awdld.exe", "radio": "winawdl_mt7925.exe"}
WINTUN = "https://www.wintun.net/builds/wintun-0.14.1.zip"
ARCHIVE_SHA256 = "07c256185d6ee3652e09fa55c0b673e2624b565e02c4b9091c79ca7d2f24ef51"
FIRMWARE = ("https://kernel.googlesource.com/pub/scm/linux/kernel/git/firmware/"
            "linux-firmware/+/3c11e660d3a8f8b35e12809b4b721a722b597148/")
RUNTIME = {
    "wintun.dll": "wintun/bin/amd64/wintun.dll",
    "LICENSE.txt": "wintun/LICENSE.txt",
}
MEDIA = {
    "LICENCE.mediatek": "LICENSES/LICENCE.mediatek",
    "WIFI_MT7925_PATCH_MCU_1_1_hdr.bin": "mediatek/mt7925/WIFI_MT7925_PATCH_MCU_1_1_hdr.bin",
    "WIFI_RAM_CODE_MT7925_1_1.bin": "mediatek/mt7925/WIFI_RAM_CODE_MT7925_1_1.bin",
}
DEPENDENCIES = {
    "wintun.dll": "e5da8447dc2c320edc0fc52fa01885c103de8c118481f683643cacc3220dafce",
    "LICENSE.txt": "183adac21e7d96c508c8fd34d394b7b6708bc81564ad1bad61ab66143a008cd2",
    "LICENCE.mediatek": "a90d3f66704d85889945fec5525ea77622549da83aced1aac99828383f8f1805",
    "WIFI_MT7925_PATCH_MCU_1_1_hdr.bin": "8eb46014d2a6b4124472eee7476d995008a6f40b1daffef87eb42f30d98699e1",
    "WIFI_RAM_CODE_MT7925_1_1.bin": "23ff53b4bb639b30481e2e06bb1688569ad1ba971b897936db539882abfbd120",
}


def check(name, data, expected):
    if not data or not isinstance(expected, str) or hashlib.sha256(data).hexdigest() != expected.lower():
        raise ValueError(f"Missing or incorrect SHA-256 for {name}")
    return data


def helper(folder, name):
    report = json.loads((folder / "verification.json").read_bytes())
    if (not isinstance(report, dict) or report.get("success") is not True
            or report.get("hardware_access") is not False or not isinstance(report.get("artifacts"), dict)):
        raise ValueError(f"Expected a passing offline build report for {name}")
    return check(name, (folder / name).read_bytes(), report["artifacts"].get(name))


def fetch(url):
    # Sizes include Gitiles' base64 expansion. No expected response exceeds 2 MiB.
    limit = 2 * 1024 * 1024
    with urllib.request.urlopen(url, timeout=30) as response:
        data = response.read(limit + 1)
    if len(data) > limit:
        raise ValueError(f"Download too large: {url}")
    return data


def download_files():
    archive = check("Wintun ZIP", fetch(WINTUN), ARCHIVE_SHA256)
    with zipfile.ZipFile(io.BytesIO(archive)) as package:
        for name, member in RUNTIME.items():
            yield name, package.read(member)
    for name, path in MEDIA.items():
        data = fetch(FIRMWARE + path + "?format=TEXT")
        yield name, base64.b64decode(data.strip(), validate=True)


def offline_files(folder):
    for name in DEPENDENCIES:
        yield name, (folder / ("runtime" if name in RUNTIME else "firmware") / name).read_bytes()


def prepare(artifacts, out, dependencies):
    if out.exists() or out.is_symlink():
        raise FileExistsError(f"Choose a fresh output directory: {out}")
    files = {name: helper(artifacts / part, name) for part, name in BUILDS.items()}
    for name, data in dependencies:
        files[name] = check(name, data, DEPENDENCIES[name])
    if not DEPENDENCIES.keys() <= files.keys():
        raise ValueError("Incomplete bundle")
    # Only publish the exact bytes checked above, and only after all seven files pass.
    out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=out.parent, prefix="awdl-") as tmp:
        stage = Path(tmp) / "bundle"
        stage.mkdir()
        for name, data in files.items():
            (stage / name).write_bytes(data)
        stage.rename(out)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--offline", type=Path, metavar="DIR", help="read runtime/ and firmware/ from DIR")
    mode.add_argument("--download", action="store_true", help="download pinned Wintun and MediaTek files")
    parser.add_argument("--artifacts", type=Path, default=Path("artifacts"),
                        help="root containing the awdl/ and radio/ build outputs")
    parser.add_argument("--out", type=Path, default=Path("artifacts/bundle"), help="new output folder")
    args = parser.parse_args(argv)
    try:
        dependencies = download_files() if args.download else offline_files(args.offline)
        prepare(args.artifacts, args.out, dependencies)
    except (OSError, ValueError, http.client.HTTPException, zipfile.BadZipFile) as exc:
        parser.exit(1, f"Bundle preparation failed: {exc}\n")
    print(f"Verified and staged seven files in {args.out}")


if __name__ == "__main__":
    main()
