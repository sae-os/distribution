"""Offline checks for firmware packaging and Polaris serial captures."""
from pathlib import Path
from itertools import groupby
import hashlib
if __package__:
    from . import polaris_frames as frames
else:
    import polaris_frames as frames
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

    def test_vbios_and_post(self):
        vbios_lines = (
            "amdgpu: VBIOS 59904 bytes from ACPI VFCT (ATOM rev 1.1, BIOS_SCRATCH_7=0x200, posted=true)\n"
            "amdgpu: ATOM BIOS pn='113-EXT800156-L02' ver='015.050.002.001.800156' date='2022/03/14 22:30' msg='D00033'\n"
            "amdgpu: ATOM tables cmd=62/81 data=21/35 iio=true\n"
            "amdgpu: FirmwareInfo v2.2 rev=0xf320201 sclk=300000 kHz mclk=400000 kHz ref=100000/100000 kHz vddc=900 mV\n"
            "amdgpu: VRAM_Info v2.2 modules=1 SK Hynix GDDR5 8192 MiB pn='H5GC8H24AJR'\n"
        )
        split = self.capture.index("amdgpu: 02:00.0 discovery complete")
        vbios = (
            self.capture[:split].replace("amdgpu=discover", "amdgpu=vbios")
            + vbios_lines
            + self.capture[split:]
        )
        check(vbios, "vbios")
        for key in ("VBIOS ", "ATOM BIOS pn=", "FirmwareInfo ", "VRAM_Info "):
            with self.subTest(key=key), self.assertRaises(ValueError):
                check(vbios.replace(key, "absent "), "vbios")
        with self.assertRaises(ValueError):
            check(vbios.replace("amdgpu=vbios", "amdgpu=discover"), "discover")

        post_lines = (
            "amdgpu: 02:00.0 AtomVM ready (iio=6 methods, scratch=32768 bytes)\n"
            "amdgpu: 02:00.0 BACO reset complete (BIOS_SCRATCH_7=0x0, CONFIG_MEMSIZE=0x2000)\n"
            "amdgpu: 02:00.0 ASIC_Init POST complete (tables=152, depth=5, ops=36664, reads=13318, writes=1369, iio=42/61, delay=3914us, BIOS_SCRATCH_7=0x200, bm=0)\n"
        )
        post = (
            self.capture[:split].replace("amdgpu=discover", "amdgpu=post")
            + vbios_lines
            + post_lines
            + self.capture[split:]
        )
        check(post, "post")
        check(post.replace("BACO reset complete", "PCI CONFIG reset complete"), "post")
        for bad in (
            post.replace("bm=0)", "bm=1)"),
            post.replace("BIOS_SCRATCH_7=0x200, bm=0)", "BIOS_SCRATCH_7=0x0, bm=0)"),
            post.replace("BACO reset complete", "reset skipped"),
        ):
            with self.assertRaises(ValueError):
                check(bad, "post")
        with self.assertRaises(ValueError):
            check(post.replace("amdgpu=post", "amdgpu=vbios"), "vbios")

        rows = (
            "bar0=0xc0000000 fb=0x1ff0000 hdp=0x0 bif=0x3 vga=0x10",
            "atom_kib start=0 fw=32 drv=32",
            "gpu=0x0..0x200000000 visible=0x0..0x10000000",
            "shadow=0..0x10000 driver=0xfff8000..0x10000000 fw_end=0x0 scanout=unverified scratch=blocked",
            "domain=translated mc=deferred smu=deferred sdma=validated-only bm=0",
        )
        def capture(entries):
            report = "".join(f"amdgpu: 02:00.0 inventory {row}\n" for row in entries)
            pos = post.index("amdgpu: 02:00.0 discovery complete")
            return post[:pos].replace("amdgpu=post", "amdgpu=inventory") + report + post[pos:]

        inventory = capture(rows)
        check(inventory, "inventory")
        single = ("iommu: intel-vtd active (mode=strict, qi=on)\n"
                  + inventory.split("02:00.1 1002:aaf0")[0])
        check(single, "inventory", gpu_only=True)
        with self.assertRaises(ValueError):
            check(single, "inventory")
        for bad in (single.replace("domain=translated", "domain=untranslated"),
                    single.replace("mode=strict", "mode=passthrough"),
                    single + "02:00.1 1002:aaf0 audio (no driver)\n"):
            with self.assertRaises(ValueError):
                check(bad, "inventory", gpu_only=True)
        check(inventory.replace("start=0", "start=8388576")
              .replace("0xfff8000..0x10000000 fw_end=0x0",
                       "0x1ffff0000..0x1ffff8000 fw_end=0x200000000"), "inventory")
        for bad in (capture(rows[:-1]), capture(rows + rows[:1]), capture(reversed(rows)),
                    inventory.replace("hdp=0x0", "hdp=0x1"),
                    inventory.replace("drv=32", "drv=33"),
                    inventory.replace("validated-only bm=0", "validated-only bm=1"),
                    inventory.replace("BACO reset", "PCI CONFIG reset"),
                    inventory.replace("1849:5031", "1849:0000"),
                    inventory.replace("scratch=blocked", "scratch=ready")):
            with self.assertRaises(ValueError):
                check(bad, "inventory")
        with self.assertRaises(ValueError):
            check(inventory.replace("amdgpu=inventory", "amdgpu=post"), "post")

        scratch = single.replace("amdgpu=inventory", "amdgpu=scratch").replace(
            "start=0", "start=8388576").replace(
            "0xfff8000..0x10000000 fw_end=0x0", "0x1ffff0000..0x1ffff8000 fw_end=0x200000000")
        done = "amdgpu: 02:00.0 discovery complete"
        proof = ("amdgpu: 02:00.0 scratch offset=0xff00000 bytes=4096 patterns=2 "
                 "guards=ok restore=ok vga=restored bm=0\n")
        scratch = scratch.replace(done, proof + done)
        check(scratch, "scratch", gpu_only=True)
        for bad in (scratch.replace(proof, ""), scratch.replace(proof, proof * 2),
                    scratch.replace("restore=ok", "restore=failed"),
                    scratch.replace("guards=ok", "guards=failed"),
                    scratch.replace("0xff00000", "0x0")):
            with self.assertRaises(ValueError):
                check(bad, "scratch", gpu_only=True)
        blobs = ("mc", "k_smc", "rlc", "ce_2", "pfp_2", "me_2", "mec_2", "sdma", "sdma1")
        firmware = ("".join(f"amdgpu: verified amdgpu/polaris10_{b}.bin version=0x1 bytes=4\n"
                            for b in blobs)
                    + "amdgpu: Polaris MC trained version=0x3b4dc40\n"
                    + "amdgpu: SMU7 started version=0x171100 protected=true\n"
                    + "amdgpu: 02:00.0 SMU7 ucode mask=0x47e status=0x47e bm=0\n"
                    + "amdgpu: 02:00.0 recovery BACO POST verified bm=0\n")
        loaded = scratch.replace("amdgpu=scratch", "amdgpu=ucode").replace(
            done + " (no firmware upload)", firmware + done + " (firmware test reset)")
        check(loaded, "ucode", gpu_only=True)
        for key in ("MC trained", "SMU7 started", "status=0x47e", "POST verified"):
            with self.assertRaises(ValueError):
                check(loaded.replace(key, "missing"), "ucode", gpu_only=True)

        reset = "amdgpu: 02:00.0 recovery BACO POST verified bm=0"
        table = ("amdgpu: 02:00.0 GART vmid=0 table=0xf40f400000 pages=34 "
                 "translated=1 invalidate=ok bm=0\n")
        stopped = "amdgpu: 02:00.0 GART disabled pending=0 faults=0 bm=0\n"
        marker = "amdgpu: SDMA0 marker=0x5ae00000 fence=1 rptr=64 bm=1\n"
        copies = ("amdgpu: SDMA copy offset=4096 bytes=4096 seed=147 intermediate=ok guards=ok mismatches=0\n"
                  "amdgpu: SDMA copy offset=4080 bytes=8192 seed=441 intermediate=ok guards=ok mismatches=0\n"
                  "amdgpu: SDMA copy offset=64 bytes=65408 seed=10143 intermediate=ok guards=ok mismatches=0\n"
                  "amdgpu: SDMA0 wrap=ok fence=71\n")
        irq = ("amdgpu: IH vector=65 remapped=1 target=1\n" + marker + copies
               + "amdgpu: IH drained traps=71 rptr=1136 wptr=1136\n"
               + "amdgpu: IH traps=71 source=224 ring=0 ack=ok msi=off\n")
        for mode, work, key in (("gart", "", "invalidate=ok"), ("ring", marker, "rptr=64"),
                                ("copy", marker + copies, "intermediate=ok"), ("irq", irq, "traps=71")):
            report = loaded.replace("amdgpu=ucode", f"amdgpu={mode}").replace(
                reset, table + work + stopped + reset)
            check(report, mode, gpu_only=True)
            for bad in (report.replace(key, "failed"), report.replace(stopped, ""),
                        report.replace("faults=0", "faults=1"), report.replace(table, table * 2)):
                with self.subTest(mode=mode), self.assertRaises(ValueError):
                    check(bad, mode, gpu_only=True)

        gfx_ring = "amdgpu: GFX0 ring scratch=0xdeadbeef marker=0x5ae50000 fence=2 rptr=512 bm=1\n"
        for mode, kinds in frames.MODES.items():
            work = gfx_ring
            if mode == "rt-copy":
                work += "amdgpu: rt-copy bytes=49152 guards=ok mismatches=0\n"
            else:
                work += "amdgpu: GB_TILE_MODE8=0x304\namdgpu: no-draw control=ok\n"
                if mode == "triangle-irq":
                    work += "amdgpu: IH vector=65 remapped=1 target=1\n"
                for i, kind in enumerate(kinds):
                    k = {"solid": 0, "rgb": 1, "tex0": 2, "tex1": 2}[kind]
                    work += (f"amdgpu: draw frame={i} kind={k} fence={8+i} "
                             f"rptr={(8+i)*256%1024} guards=ok\n")
                if mode == "triangle-irq":
                    work += ("amdgpu: IH drained traps=16 msis=8 rptr=256 wptr=256\n"
                             "amdgpu: IH traps=16 source=181 ring=0 ack=ok msi=off\n")
            payload = "".join(DrawTests.encode(DrawTests.fixture(k), i) + "\n"
                              for i, k in enumerate(kinds))
            report = loaded.replace("amdgpu=ucode", f"amdgpu={mode}").replace(
                reset, table + work + stopped + payload + reset)
            check(report, mode, gpu_only=True)
            for bad in (report.replace("guards=ok", "guards=bad"),
                        report.replace("S6 end 0", "S6 end 1"),
                        report.replace("faults=0", "faults=1"), report.replace(reset, "")):
                with self.subTest(mode=mode), self.assertRaises(ValueError):
                    check(bad, mode, gpu_only=True)
        gfx_irq = (gfx_ring
                   + "amdgpu: IH vector=65 remapped=1 target=1\n"
                   + "amdgpu: GFX0 irq wrap=ok submissions=8 fence=10 rptr=512\n"
                   + "amdgpu: IH drained traps=16 msis=8 rptr=256 wptr=256\n"
                   + "amdgpu: IH traps=16 source=181 ring=0 ack=ok msi=off\n")
        compute = (gfx_ring
                   + "amdgpu: IH vector=65 remapped=1 target=1\n"
                   + "amdgpu: GFX0 compute pass=vram words=16384 groups=256 seed=0x13579bdf sdma=ok mismatches=0\n"
                   + "amdgpu: GFX0 compute pass=gart words=16128 groups=252 seed=0x2468ace1 guards=ok mismatches=0\n"
                   + "amdgpu: IH drained traps=4 msis=2 rptr=64 wptr=64\n"
                   + "amdgpu: IH traps=4 source=181 ring=0 ack=ok msi=off\n")
        for mode, work, key in (("gfx-ring", gfx_ring, "scratch=0xdeadbeef"),
                                ("gfx-irq", gfx_irq, "submissions=8"),
                                ("compute", compute, "guards=ok")):
            report = loaded.replace("amdgpu=ucode", f"amdgpu={mode}").replace(
                reset, table + work + stopped + reset)
            check(report, mode, gpu_only=True)
            for bad in (report.replace(key, "failed"), report.replace(stopped, ""),
                        report.replace("faults=0", "faults=1"), report.replace(table, table * 2),
                        report.replace("amdgpu=" + mode, "amdgpu=gart")):
                with self.subTest(mode=mode), self.assertRaises(ValueError):
                    check(bad, mode, gpu_only=True)
            with self.subTest(mode=mode, cross="sdma"), self.assertRaises(ValueError):
                check(report.replace(gfx_ring, gfx_ring + marker), mode, gpu_only=True)
        with self.assertRaises(ValueError):
            check(loaded.replace("amdgpu=ucode", "amdgpu=gfx-ring").replace(
                reset, table + gfx_irq + stopped + reset), "gfx-ring", gpu_only=True)
        with self.assertRaises(ValueError):
            check(loaded.replace("amdgpu=ucode", "amdgpu=compute").replace(
                reset, table + compute.replace("source=181", "source=224") + stopped + reset),
                "compute", gpu_only=True)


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



class DrawTests(unittest.TestCase):
    """Fixtures stay in memory. Only lab captures are published as evidence."""

    @staticmethod
    def fixture(kind):
        return b"".join(frames.expected(kind, x, y)[0] for y in range(96) for x in range(128))

    @staticmethod
    def encode(data, index=0):
        lines = [f"S6 begin {index} 128 96 512 rgba8 49152"]
        for y in range(96):
            row = data[512*y:512*y+512]
            pixels = (row[i:i+4] for i in range(0, 512, 4))
            runs = "".join(f"{len(list(group)):02x}{color.hex()}" for color, group in groupby(pixels))
            lines.append(f"S6 row {index} {y} {runs}")
        lines.append(f"S6 end {index} " + hashlib.sha256(data).hexdigest())
        return "\n".join(lines)

    def test_transport(self):
        for mode, kinds in frames.MODES.items():
            data = [self.fixture(kind) for kind in kinds]
            boot = "\n".join(self.encode(frame, i) for i, frame in enumerate(data))
            self.assertEqual([b for _, _, b in frames.frames(mode, boot)], data)
        with tempfile.TemporaryDirectory() as tmp:
            capture = Path(tmp) / "fixture.serial"
            capture.write_text(self.encode(self.fixture("rgb")))
            frames.save("triangle-rgb", capture)
            self.assertEqual((Path(tmp) / "fixture-0-rgb.rgba").read_bytes(), self.fixture("rgb"))

    def test_bad_rows(self):
        text = self.encode(self.fixture("solid"))
        for bad in [text[:-1], text+text, text.replace("0 1 ", "0 0 ", 1),
                    text.replace("row 0 0 80", "row 0 0 00"),
                    text.replace("row 0 0 80", "row 0 0 ff"),
                    text.replace("row 0 0 ", "row 1 0 "), text.replace("512", "513", 1)]:
            with self.assertRaises(ValueError):
                list(frames.frames("triangle", bad))

    def test_oracle(self):
        for kind in ("copy", "solid", "rgb", "tex0", "tex1"):
            frame = self.fixture(kind)
            self.assertEqual(frames.verify(frame, kind), 0)
        rgb = self.fixture("rgb")
        self.assertEqual(rgb[:4], bytes((12, 20, 36, 255)))
        self.assertEqual(sum(rgb[i] != 12 or rgb[i+1] != 20 or rgb[i+2] != 36
                             for i in range(0, len(rgb), 4)), 3132)
        for bad in (rgb[4:], rgb[512:]+rgb[:512], rgb[::-1],
                    b"".join(rgb[i:i+512] for i in range(len(rgb)-512, -1, -512)),
                    self.fixture("solid"), self.fixture("tex0")):
            with self.assertRaises(ValueError):
                frames.verify(bad, "rgb")
        with self.assertRaises(ValueError):
            frames.verify(self.fixture("tex0"), "tex1")

    def test_archive_exclusion(self):
        path = b"lib/firmware/saeos/polaris/draw.bin"
        self.assertNotIn(path, Path("target/initramfs.cpio").read_bytes())


if __name__ == "__main__":
    unittest.main()
