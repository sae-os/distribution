"""Offline checks for firmware packaging and Polaris serial captures."""
from pathlib import Path
import hashlib
import json
import runpy
import tempfile
import unittest

check = runpy.run_path("scripts/polaris-check.py")["check"]
stage = runpy.run_path("scripts/polaris-firmware.py")["stage"]


class DiscoveryTests(unittest.TestCase):
    def setUp(self):
        self.capture = """cmdline: loglevel=info saeos.amdgpu=discover
amdgpu: 02:00.0 Polaris10 rev ef subsystem 1849:5031
amdgpu: amdgpu/polaris10_sdma.bin version 58
amdgpu: amdgpu/polaris10_sdma1.bin version 58
amdgpu: 02:00.0 CONFIG_MEMSIZE reports 8192 MiB VRAM
amdgpu: BIF fuse revision 1, GMC width 256 bits
amdgpu: SRBM VMC busy 0 MCC busy 0 MCD busy 0 MCC mask 0
amdgpu: GRBM GUI active ? RLC busy ? CP busy 0
amdgpu: SDMA idle [1,1] IH ring enabled 0 IH busy 0
amdgpu: SRBM UVD busy 0 VCE busy [0,0] SMU request pending 0
amdgpu: DCE CRTC master enables [0,0,0,0,0,0]
amdgpu: 02:00.0 discovery complete (no firmware upload)
saeos:/home/sae$ lspci -kv
02:00.0 1002:67df VGA (driver found: amdgpu)
02:00.1 1002:aaf0 audio (no driver)
"""

    def test_discover(self):
        check(self.capture, "discover")
        for key in ("GRBM GUI", "sdma1.bin", "driver found: amdgpu",
                    "8192", "02:00.1", "discovery complete", "lspci -kv"):
            with self.subTest(key=key), self.assertRaises(ValueError):
                check(self.capture.replace(key, "missing"), "discover")
        with self.assertRaises(ValueError):
            check(self.capture * 2, "discover")
        with self.assertRaises(ValueError):
            check(self.capture.replace("no driver", "driver found: amdgpu"), "discover")

    def test_probe_and_missing(self):
        probe = self.capture.replace("amdgpu=discover", "amdgpu=probe")
        with self.assertRaises(ValueError):
            check(probe, "probe")
        start = probe.index("amdgpu: 02:00.0 CONFIG_MEMSIZE")
        end = probe.index("amdgpu: 02:00.0 discovery complete")
        check(probe[:start] + probe[end:], "probe")
        missing = (self.capture.split("amdgpu: amdgpu/")[0]
                   + "amdgpu: SDMA firmware unavailable\n"
                   + self.capture[self.capture.index("saeos:/"):])
        with self.assertRaises(ValueError):
            check(missing, "missing")
        check(missing.replace("driver found: amdgpu", "no driver"), "missing")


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
