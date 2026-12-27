"""Offline checks for make polaris-initramfs and the default initramfs."""
from pathlib import Path
import hashlib
import json
import runpy
import tempfile
import unittest

stage = runpy.run_path("scripts/polaris-firmware.py")["stage"]


class FirmwareTests(unittest.TestCase):
    def test_bad_cache(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            spec = {"files": {"LICENSE.amdgpu": hashlib.sha256(b"ok").hexdigest()}}
            with self.assertRaisesRegex(SystemExit, "Missing cached"):
                stage(root, spec, True)
            (root / "LICENSE.amdgpu").write_bytes(b"bad")
            with self.assertRaisesRegex(SystemExit, "SHA-256 mismatch"):
                stage(root, spec, True)
            self.assertFalse((root / "overlay.toml").exists())

    def test_archives(self):
        expected = json.loads(Path("configs/polaris10.json").read_text())["files"]
        self.assertIn("LICENSE.amdgpu", expected)
        for folder, files in [("target", {}), ("target/polaris", expected)]:
            found = {}
            data = (Path(folder) / "initramfs.cpio").read_bytes()
            offset = 0
            while True:
                header = data[offset:offset + 110]
                self.assertEqual(header[:6], b"070701")
                length = int(header[54:62], 16)
                namesize = int(header[94:102], 16)
                offset += 110
                name = data[offset:offset + namesize - 1].decode().lstrip("/")
                if name == "TRAILER!!!":
                    break
                offset = (offset + namesize + 3) & ~3
                if name.startswith("lib/firmware/amdgpu/") or name == "usr/share/licenses/amdgpu/LICENSE.amdgpu":
                    key = name.removeprefix("lib/firmware/").removeprefix("usr/share/licenses/amdgpu/")
                    found[key] = hashlib.sha256(data[offset:offset + length]).hexdigest()
                offset = (offset + length + 3) & ~3
            self.assertEqual(found, files)


if __name__ == "__main__":
    unittest.main()
