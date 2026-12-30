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


class LabTests(unittest.TestCase):
    def test_graphics_notices(self):
        collect = runpy.run_path("scripts/polaris-notices.py")["collect"]
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            out = root / "NOTICES"
            with self.assertRaises(ValueError):
                collect(root, ["*"], out)
            grant = b"/* Copyright Example\n * Permission is hereby granted. */"
            (root / "a.c").write_bytes(b"/* Description */\n" + grant + b"\nint x;")
            (root / "b.h").write_bytes(grant + b"\n// SPDX-" b"License-Identifier: MIT\n")
            collect(root, ["*"], out)
            text = out.read_bytes()
            self.assertEqual(text.count(grant), 1)
            self.assertIn(b"SPDX-" b"License-Identifier: MIT", text)
            self.assertNotIn(b"int x;", text)

    def test_reset_done_does_not_prove_recovery(self):
        handoff = runpy.run_path("scripts/polaris-handoff.py")["check"]
        state = "0000:01:00.0 67df1002\n0000:01:00.1 aaf01002\nBusMaster- TransPend-"
        journal = "".join(f"vfio-pci 0000:01:00.{f}: reset done\n" for f in (0, 1))
        handoff(state, journal)
        for value in ("67df1002", "aaf01002", "BusMaster-", "TransPend-"):
            with self.assertRaises(ValueError):
                handoff(state.replace(value, "ffffffff"), journal)
        # Stage 7 final reference shutdown, after both reset confirmations.
        with self.assertRaises(ValueError):
            handoff(state, journal + "vfio-pci 0000:01:00.0: Unable to change power state "
                    "from D3cold to D0, device inaccessible")

    def test_attended_deadlines(self):
        deadlines = runpy.run_path("scripts/lab.py")["capture_deadlines"]
        self.assertEqual(deadlines(False), (45, 95))
        boot, socket = deadlines(True)
        self.assertGreater(boot, 3 * 45)
        self.assertGreater(socket, boot + 45)

    def test_failure_before_or_after_recovery_prompt(self):
        check_boot = runpy.run_path("scripts/lab.py")["check_boot"]
        check_boot("amdgpu: recovery BACO POST verified bm=0", "log", prompt=True)
        for prompt in (True, False):
            for event in ("initial HDMI plug", "HDMI unplug", "HDMI replug"):
                with self.subTest(event=event, prompt=prompt), self.assertRaisesRegex(
                        SystemExit, "Operator timeout"):
                    check_boot("firmware diagnostic failed: operator timeout waiting for " + event,
                               "log", prompt=prompt)
            with self.assertRaisesRegex(SystemExit, "Driver failure"):
                check_boot("GPU register unavailable\nrecovery BACO POST verified bm=0",
                           "log", prompt=prompt)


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

        hdmi_probe = (
            "amdgpu: HDMI route conn=0x310c enc=0x2121 dig=0 phy=2 pll=2 ddc=4 hpd=3\n"
            "amdgpu: HDMI EDID v1.4 blocks=2 crc=0x1234abcd mfg=SAM prod=0x1234 "
            "name='SyncMaster' hdmi=1 modes=4\n"
            "amdgpu: HDMI mode=1280x720@60.000Hz pclk=74250kHz htot=1650 vtot=750 vic=4 frac60=0\n"
        )
        ddc_work = (
            "amdgpu: 02:00.0 HDMI HPD3 sense=1\n"
            + hdmi_probe
            + "amdgpu: 02:00.0 hdmi-ddc ok avi_chk=0x5a bm=0 reads=2\n"
        )
        ddc_cap = scratch.replace("amdgpu=scratch", "amdgpu=hdmi-ddc").replace(done, ddc_work + done)
        check(ddc_cap, "hdmi-ddc", gpu_only=True)
        for bad in (
            ddc_cap.replace("sense=1", "sense=0"),
            ddc_cap.replace("bm=0\n", "bm=1\n"),
            ddc_cap.replace("hdmi-ddc ok", "hdmi-ddc err"),
            ddc_cap.replace("reads=2", "reads=1"),
            ddc_cap.replace(done, "amdgpu: DCE CRTC0 live 1280x720\n" + done),
        ):
            with self.subTest(mode="hdmi-ddc"), self.assertRaises(ValueError):
                check(bad, "hdmi-ddc", gpu_only=True)

        scanout_work = (
            hdmi_probe
            + "amdgpu: 02:00.0 hdmi-scanout ok run=0x5ae70001 front=0xf410001000 "
              "back=0xf410386000 pitch=1280 bytes=3686400 chunks=57 guards=ok mismatches=0\n"
        )
        scanout_cap = loaded.replace("amdgpu=ucode", "amdgpu=hdmi-scanout").replace(
            reset, table + scanout_work + stopped + reset)
        check(scanout_cap, "hdmi-scanout", gpu_only=True)
        for bad in (scanout_cap.replace("guards=ok", "guards=bad"),
                    scanout_cap.replace("mismatches=0", "mismatches=1")):
            with self.subTest(mode="hdmi-scanout"), self.assertRaises(ValueError):
                check(bad, "hdmi-scanout", gpu_only=True)

        live_line = "amdgpu: DCE CRTC0 live 1280x720@60.000Hz pclk=74250kHz dig=0 phy=2 pll=2 frames=2\n"
        td_line = "amdgpu: DCE CRTC0 teardown complete crtcs=idle\n"
        light_work = (
            hdmi_probe
            + live_line
            + "S7 CUE: hdmi-light active 1280x720 run=0x5ae70002 holding 6000ms for visual check\n"
            + "amdgpu: 02:00.0 hdmi-light ok run=0x5ae70002 frames=360 guards=ok underflows=0\n"
            + td_line
        )
        light_cap = loaded.replace("amdgpu=ucode", "amdgpu=hdmi-light").replace(
            reset, table + light_work + stopped + reset)
        check(light_cap, "hdmi-light", gpu_only=True)
        for bad in (light_cap.replace("frames=360", "frames=10"),
                    light_cap.replace("underflows=0", "underflows=1"),
                    light_cap.replace(td_line, ""),
                    light_cap.replace("run=0x5ae70002 frames", "run=0x5ae79999 frames")):
            with self.subTest(mode="hdmi-light"), self.assertRaises(ValueError):
                check(bad, "hdmi-light", gpu_only=True)

        ih_vec = "amdgpu: IH vector=65 remapped=1 target=1\n"
        ih_flip_drain = "amdgpu: IH display drained ivs=252 vblank=126 pflip=126 hpd=0 gfx=0 msis=250 ptr=4032\n"
        flip_work = (
            hdmi_probe
            + ih_vec
            + live_line
            + "amdgpu: 02:00.0 hdmi-flip ok run=0x5ae70003 flips=125 vblank=126 pflip=125 frames=125 guards=ok underflows=0\n"
            + td_line
            + ih_flip_drain
        )
        flip_cap = loaded.replace("amdgpu=ucode", "amdgpu=hdmi-flip").replace(
            reset, table + flip_work + stopped + reset)
        check(flip_cap, "hdmi-flip", gpu_only=True)
        for bad in (flip_cap.replace("flips=125", "flips=99"),
                    flip_cap.replace("msis=250", "msis=0"),
                    flip_cap.replace(ih_flip_drain, "")):
            with self.subTest(mode="hdmi-flip"), self.assertRaises(ValueError):
                check(bad, "hdmi-flip", gpu_only=True)

        panels_lines = (
            "amdgpu: HDMI GFX8 panel=0 kind=1 pixels=3132 fence=8 guards=ok\n"
            "amdgpu: HDMI GFX8 panel=1 kind=2 pixels=3132 fence=9 guards=ok\n"
            "amdgpu: HDMI GFX8 panel=2 kind=2 pixels=3132 fence=10 guards=ok\n"
        )
        ih_render_drain = "amdgpu: IH display drained ivs=260 vblank=128 pflip=125 hpd=0 gfx=3 msis=258 ptr=4160\n"
        render_work = (
            hdmi_probe
            + ih_vec
            + live_line
            + gfx_ring
            + panels_lines
            + "amdgpu: 02:00.0 hdmi-render ok run=0x5ae70004 panels=3 flips=125 vblank=128 pflip=125 gfx_eop=3 guards=ok underflows=0\n"
            + td_line
            + ih_render_drain
        )
        render_cap = loaded.replace("amdgpu=ucode", "amdgpu=hdmi-render").replace(
            reset, table + render_work + stopped + reset)
        check(render_cap, "hdmi-render", gpu_only=True)
        for bad in (render_cap.replace("gfx_eop=3", "gfx_eop=0"),
                    render_cap.replace("pixels=3132", "pixels=10"),
                    render_cap.replace("pixels=3132", "pixels=12288"),
                    render_cap.replace("fence=10 guards", "fence=9 guards"),
                    render_cap.replace("live 1280x720", "live 1920x1080"),
                    render_cap.replace("hdmi=1 modes", "hdmi=0 modes"),
                    render_cap.replace("panel=2 ", "panel=9 ")):
            with self.subTest(mode="hdmi-render"), self.assertRaises(ValueError):
                check(bad, "hdmi-render", gpu_only=True)

        ih_hp_drain = "amdgpu: IH display drained ivs=520 vblank=260 pflip=255 hpd=2 gfx=3 msis=510 ptr=8320\n"
        hotplug_work = (
            hdmi_probe
            + ih_vec
            + live_line
            + gfx_ring
            + panels_lines
            + "S7 CUE: UNPLUG HDMI cable now (boot_id=0x5ae70005 gen=1 flips=125 timeout 45s)\n"
            + "amdgpu: 02:00.0 HDMI hotplug disconnect gen=1 flips=130 action=Teardown { generation: 1 }\n"
            + td_line
            + "S7 CUE: REPLUG HDMI cable now (boot_id=0x5ae70005 gen1_teardown=ok timeout 45s)\n"
            + hdmi_probe
            + live_line
            + "amdgpu: 02:00.0 hdmi-hotplug ok boot_id=0x5ae70005 gen=1->2 flips_before=130 flips_after=125 "
              "hpd_iv=2 hpd_ev=2 disconnects=1 reconnects=1 gfx_eop=3 guards=ok underflows=0\n"
            + td_line
            + ih_hp_drain
        )
        hp_cap = loaded.replace("amdgpu=ucode", "amdgpu=hdmi-hotplug").replace(
            reset, table + hotplug_work + stopped + reset)
        check(hp_cap, "hdmi-hotplug", gpu_only=True)
        for bad in (hp_cap.replace("boot_id=0x5ae70005 gen=1->2", "boot_id=0x5ae7ffff gen=1->2"),
                    hp_cap.replace("hpd_iv=2", "hpd_iv=0"),
                    hp_cap.replace("flips_before=130", "flips_before=129"),
                    hp_cap.replace("flips=125 timeout", "flips=131 timeout"),
                    hp_cap.replace("pflip=255", "pflip=254"),
                    hp_cap.replace("disconnects=1", "disconnects=2"),
                    hp_cap.replace(hdmi_probe, "").replace(ih_vec, hdmi_probe * 2 + ih_vec),
                    hp_cap.replace(td_line, "amdgpu: GPU register unavailable\n" + td_line, 1),
                    hp_cap.replace(td_line, "amdgpu: BAR5 read failed reg=0x1 sample=None\n" + td_line, 1),
                    hp_cap.replace("flips_after=125", "flips_after=20"),
                    hp_cap.replace(td_line, "", 1)):
            with self.subTest(mode="hdmi-hotplug"), self.assertRaises(ValueError):
                check(bad, "hdmi-hotplug", gpu_only=True)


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


class MesaCheckTests(unittest.TestCase):
    def setUp(self):
        self.check_mesa = runpy.run_path("scripts/polaris-mesa-check.py")["check"]
        draws = (
            "magenta [255,0,255,255] PASS\n"
            "RGB triangle PASS\n"
            "textured quad PASS\n"
        )
        self.log = (
            "amdgpu: 01:00.0 renderD128 active (GFX0 + SDMA0 + IH + VM_CONTEXT1, bm=1)\n"
            "STAGE9: gfx+sdma PASS\n"
            "amdgpu: 01:00.0 GPUVM fault vmid=2 addr=0x800000 status=0x40\n"
            "amdgpu: 01:00.0 renderD128 quiesced bm=0 pending=0 ih=Ok(Some(())) gfx=Ok(()) sdma=Ok(()) vram_used=0 pt_used=0 faults=1\n"
            "STAGE9: isolation+fault+sigkill PASS\n"
            "STAGE9: ALL NATIVE RENDER TESTS PASS\n"
            "memory stream PASS\n"
            "amdgpu: 01:00.0 renderD128 active (GFX0 + SDMA0 + IH + VM_CONTEXT1, bm=1)\n"
            "amdgpu: 01:00.0 renderD128 quiesced bm=0 pending=0 ih=Ok(Some(())) gfx=Ok(()) sdma=Ok(()) vram_used=0 pt_used=0 faults=1\n"
            "STAGE9: libdrm BO+CS PASS\n"
            "amdgpu: 01:00.0 renderD128 active (GFX0 + SDMA0 + IH + VM_CONTEXT1, bm=1)\n"
            "uid=1000 renderer=AMD Radeon RX 570 Series (radeonsi, polaris10, ACO, DRM 3.35, 0.1)\n"
            "uid=1001 renderer=AMD Radeon RX 570 Series (radeonsi, polaris10, ACO, DRM 3.35, 0.1)\n"
            + draws * 6
            + "polaris-egl-test PASS cycles=3\n"
            "polaris-egl-test PASS cycles=3\n"
            "STAGE9: concurrent EGL users PASS\n"
            "amdgpu: 01:00.0 renderD128 quiesced bm=0 pending=0 ih=Ok(Some(())) gfx=Ok(()) sdma=Ok(()) vram_used=0 pt_used=0 faults=1\n"
            "amdgpu: 01:00.0 renderD128 active (GFX0 + SDMA0 + IH + VM_CONTEXT1, bm=1)\n"
            "uid=1000 renderer=AMD Radeon RX 570 Series (radeonsi, polaris10, ACO, DRM 3.35, 0.1)\n"
            + draws * 100
            + "polaris-egl-test PASS cycles=100\n"
            "amdgpu: 01:00.0 renderD128 quiesced bm=0 pending=0 ih=Ok(Some(())) gfx=Ok(()) sdma=Ok(()) vram_used=0 pt_used=0 faults=1\n"
        )

    def test_valid_stage9_capture(self):
        self.check_mesa(self.log)

    def test_rejects_leaks_bad_faults_and_missing_markers(self):
        for bad in (
            self.log.replace("STAGE9: libdrm BO+CS PASS", "missing"),
            self.log.replace("uid=1001 ", "uid=1000 "),
            self.log.replace("ACO,", "LLVM,"),
            self.log.replace("addr=0x800000", "addr=0x900000"),
            self.log.replace("vmid=2", "vmid=0"),
            self.log.replace("vram_used=0 pt_used=0 faults=1", "vram_used=4096 pt_used=0 faults=1"),
            self.log.replace("bm=0 pending=0", "bm=1 pending=0", 1),
            self.log + "amdgpu: 01:00.0 renderD128 active (GFX0)\n",
            self.log + "kernel panic: test\n",
        ):
            with self.assertRaises(ValueError):
                self.check_mesa(bad)


class DesktopCheckTests(unittest.TestCase):
    def setUp(self):
        self.check_desktop = runpy.run_path("scripts/polaris-desktop-check.py")["check"]
        self.log = (
            "amdgpu: 01:00.0 unified desktop registered (renderD128 + HDMI zero-copy, mode=Some((1280, 720)), bm=0)\n"
            "amdgpu: 01:00.0 desktop active (GFX0 + SDMA0 + IH + VM_CONTEXT1, bm=1)\n"
            "STAGE10_DMABUF: PRIME export/import, SCM_RIGHTS, and negative checks PASS\n"
            "amdgpu: DCE CRTC0 live 1280x720@60.000Hz pclk=74250kHz dig=3 phy=3 pll=23 frames=3\n"
            "amdgpu: first desktop scanout active mode=vram-dmabuf elapsed_us=40120\n"
            "STAGE10_DMABUF: PASS 120 zero-copy VRAM flips elapsed_ms=1980\n"
            "amdgpu: DCE CRTC0 teardown complete crtcs=idle\n"
            "amdgpu: 01:00.0 renderD128 quiesced bm=0 pending=0 ih=Ok(Some(())) gfx=Ok(()) sdma=Ok(()) vram_used=0 pt_used=0 faults=0\n"
            "amdgpu: 01:00.0 desktop active (GFX0 + SDMA0 + IH + VM_CONTEXT1, bm=1)\n"
            "amdgpu: DCE CRTC0 live 1280x720@60.000Hz pclk=74250kHz dig=3 phy=3 pll=23 frames=3\n"
            "WAYLAND_GL_READY renderer=AMD Radeon RX 570 Series (radeonsi, polaris10, ACO, DRM 3.35, 0.1) size=640x480\n"
            "WAYLAND_GL_PASS frames=90\n"
            "amdgpu: DCE CRTC0 teardown complete crtcs=idle\n"
            "amdgpu: 01:00.0 renderD128 quiesced bm=0 pending=0 ih=Ok(Some(())) gfx=Ok(()) sdma=Ok(()) vram_used=0 pt_used=0 faults=0\n"
        )

    def test_valid_stage10_capture(self):
        self.check_desktop(self.log)

    def test_rejects_cpu_fallback_leaks_and_missing_markers(self):
        for bad in (
            self.log.replace("mode=vram-dmabuf", "mode=cpu-sdma"),
            self.log.replace("WAYLAND_GL_PASS frames=90", "WAYLAND_GL_PASS frames=5"),
            self.log.replace("ACO,", "LLVM,"),
            self.log.replace("vram_used=0 pt_used=0 faults=0", "vram_used=4096 pt_used=0 faults=0"),
            self.log + "amdgpu: GPUVM fault vmid=1 addr=0x800000 status=0x40\n",
            self.log + "amdgpu: 01:00.0 desktop active (GFX0 + SDMA0 + IH + VM_CONTEXT1, bm=1)\n",
        ):
            with self.assertRaises(ValueError):
                self.check_desktop(bad)


class VulkanCheckTests(unittest.TestCase):
    def setUp(self):
        self.check = runpy.run_path("scripts/polaris-vulkan-check.py")["check"]
        quiesced = "renderD128 quiesced bm=0 pending=0 ih=Ok(Some(())) vram_used=0 pt_used=0 faults=0\n"
        self.log = (
            "amdgpu: 01:00.0 unified desktop registered (renderD128 + HDMI zero-copy, bm=0)\n"
            "STAGE11 syncobj PASS\n"
            "STAGE11 triangle and timeline PASS\n"
            "STAGE11 transfer 4096 bytes PASS\n"
            "STAGE11 Vulkan PASS cycles=1\n"
            "STAGE11 concurrent users PASS\n"
            "\tdriverID           = DRIVER_ID_MESA_RADV\n"
            "amdgpu: first desktop scanout active mode=vram-dmabuf elapsed_us=41418\n"
            "saeos:/home/sae$ /bin/vkcube --wsi wayland --c 300\n"
            "Selected GPU 0: AMD Radeon RX 570 Series (RADV POLARIS10), type: DiscreteGpu\n"
            "saeos:/home/sae$ echo status=$?\n"
            "status=0\n"
            "amdgpu: DCE CRTC0 teardown complete crtcs=idle\n" + quiesced
        )

    def test_valid_capture(self):
        self.check(self.log)

    def test_rejects_failures(self):
        for bad in (
            self.log.replace("DRIVER_ID_MESA_RADV", "DRIVER_ID_MESA_LLVMPIPE"),
            self.log.replace("status=0", "status=132"),
            self.log.replace("STAGE11 syncobj PASS\n", ""),
            self.log.replace("STAGE11 concurrent users PASS\n", ""),
            self.log.replace("vram_used=0", "vram_used=4096"),
            self.log + "[pid 53 'init'] killed by SIGILL: INVALID OPCODE (#UD)\n",
            self.log + "cube.c:1327: demo_draw: assertion '!err' failed\n",
        ):
            with self.assertRaises(ValueError):
                self.check(bad)


if __name__ == "__main__":
    unittest.main()
