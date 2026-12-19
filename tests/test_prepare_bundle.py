"""Only synthetic inputs. A real network request is a test failure."""

import base64
import contextlib
import hashlib
import io
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
import zipfile

from tools import prepare_bundle as bundle


def digest(data):
    return hashlib.sha256(data).hexdigest()


class BundleTests(unittest.TestCase):
    def setUp(self):
        self.enterContext(patch("urllib.request.urlopen", side_effect=AssertionError("Network access")))
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.out = self.root / "result"
        self.inputs = self.root / "inputs"
        self.expected = {}
        for part, name in bundle.BUILDS.items():
            folder = self.root / part
            folder.mkdir()
            data = b"test binary " + name.encode()
            self.expected[name] = data
            (folder / name).write_bytes(data)
            report = {"success": True, "hardware_access": False, "artifacts": {name: digest(data)}}
            (folder / "verification.json").write_text(json.dumps(report))
        for name in bundle.DEPENDENCIES:
            path = self.inputs / ("runtime" if name in bundle.RUNTIME else "firmware") / name
            path.parent.mkdir(parents=True, exist_ok=True)
            self.expected[name] = name.encode()
            path.write_bytes(self.expected[name])
        pins = {name: digest(self.expected[name]) for name in bundle.DEPENDENCIES}
        self.enterContext(patch.object(bundle, "DEPENDENCIES", pins))

    def invoke(self, *args):
        with contextlib.redirect_stderr(io.StringIO()), contextlib.redirect_stdout(io.StringIO()):
            bundle.main(["--artifacts", str(self.root), "--out", str(self.out), *args])

    def assert_failed(self, *args, status=1):
        with self.assertRaises(SystemExit) as failure:
            self.invoke(*args)
        self.assertEqual(failure.exception.code, status)
        self.assertFalse(self.out.exists())

    def assert_staged(self):
        self.assertEqual({p.name: p.read_bytes() for p in self.out.iterdir()}, self.expected)

    def test_requires_explicit_mode(self):
        for args in [(), ("--down",), ("--download", "--offline", str(self.inputs))]:
            with self.subTest(args=args):
                self.assert_failed(*args, status=2)

    def test_offline_ignores_extra_inputs_and_preserves_output(self):
        (self.inputs / "runtime" / "other.dll").write_bytes(b"unexpected")
        self.invoke("--offline", str(self.inputs))
        self.assert_staged()
        with self.assertRaises(SystemExit):
            self.invoke("--download")
        self.assert_staged()

    def test_rejects_unverified_helper_before_download(self):
        for part in bundle.BUILDS:
            path = self.root / part / "verification.json"
            valid = json.loads(path.read_text())
            for invalid in [{"success": 1}, {"success": False}, {"hardware_access": True},
                            {"hardware_access": None}, {"artifacts": {}}]:
                with self.subTest(part=part, invalid=invalid):
                    path.write_text(json.dumps(valid | invalid))
                    self.assert_failed("--download")
            path.write_text(json.dumps(valid))

    def test_rejects_changed_executables_and_dependencies(self):
        for path in [*(self.root / part / name for part, name in bundle.BUILDS.items()),
                     *(p for p in self.inputs.rglob("*") if p.is_file())]:
            with self.subTest(name=path.name):
                path.write_bytes(b"mismatch")
                self.assert_failed("--offline", str(self.inputs))
                path.write_bytes(self.expected[path.name])

    def test_pinned_download_selects_x64_and_decodes_gitiles(self):
        stream = io.BytesIO()
        with zipfile.ZipFile(stream, "w") as archive:
            for name, member in bundle.RUNTIME.items():
                archive.writestr(member, self.expected[name])
            archive.writestr("wintun/bin/x86/wintun.dll", b"wrong architecture")
        responses = {bundle.WINTUN: stream.getvalue()}
        for name, path in bundle.MEDIA.items():
            responses[bundle.FIRMWARE + path + "?format=TEXT"] = base64.b64encode(self.expected[name])
        with patch.object(bundle, "ARCHIVE_SHA256", digest(stream.getvalue())), \
                patch.object(bundle, "fetch", side_effect=responses.__getitem__):
            self.invoke("--download")
        self.assert_staged()

    def test_rejects_bad_zip_before_extraction(self):
        with patch.object(bundle, "fetch", return_value=b"corrupt"), patch.object(zipfile, "ZipFile") as z:
            self.assert_failed("--download")
            z.assert_not_called()


if __name__ == "__main__":
    unittest.main()
