# SPDX-License-Identifier: MIT
"""Exercise the portable driver with synthetic firmware responses, without a WDK."""

import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


class StationTest(unittest.TestCase):
    def test_address_protocol(self):
        compiler = os.environ.get("CC") or shutil.which("clang") or shutil.which("cc")
        self.assertTrue(compiler, "Install Clang or set CC to a C11 compiler")
        harness = Path(__file__).resolve().with_name("mt7925_station.c")
        driver = harness.parents[1] / "driver" / "mt7925"
        # device.c is the sole Windows kernel binding. The rest is portable C.
        sources = sorted(p for p in driver.glob("*.c") if p.name != "device.c")
        with tempfile.TemporaryDirectory() as folder:
            exe = Path(folder) / "station_test.exe"
            subprocess.run(
                [compiler, "-std=c11", "-I", driver, harness, *sources, "-o", exe],
                cwd=folder, check=True, timeout=90,
            )
            subprocess.run([exe], cwd=folder, check=True, timeout=10)


if __name__ == "__main__":
    unittest.main()
