"""Check a single SaeOS lab capture against the RX 570 discovery contract."""
import argparse
from pathlib import Path
import re


DIAGNOSTICS = ("BIF fuse revision", "SRBM VMC", "GRBM GUI", "SDMA idle",
               "SRBM UVD", "DCE CRTC")
VBIOS_REPORTS = ("amdgpu: VBIOS ", "amdgpu: ATOM BIOS pn=",
                 "amdgpu: ATOM tables ", "amdgpu: FirmwareInfo ",
                 "amdgpu: VRAM_Info ")


DRAW = ("rt-copy", "triangle", "triangle-rgb", "triangle-texture", "triangle-irq")
GFX = ("gfx-ring", "gfx-irq", "compute", *DRAW)
ADVANCED = ("gart", "ring", "copy", "irq", *GFX)
FIRMWARE = ("ucode", *ADVANCED)
WRITES = ("scratch", *FIRMWARE)
INVENTORY = ("inventory", *WRITES)
POST = ("post", *INVENTORY)
ATOM = ("vbios", *POST)
REPORT = ("discover", *ATOM)


def check_inventory(boot, slot, mib):
    prefix = f"amdgpu: {slot}.0 "
    markers = ("Polaris10 rev ef subsystem 1849:5031", "AtomVM ready",
               "BACO reset complete", "ASIC_Init POST complete",
               "inventory bar0=", "inventory atom_kib ", "inventory gpu=",
               "inventory shadow=", "inventory domain=", "discovery complete")
    positions = [boot.find(prefix + key) for key in markers]
    if (mib != 8192 or positions != sorted(positions)
            or any(boot.count(prefix + key) != 1 for key in markers)):
        raise ValueError("incomplete or out-of-order inventory")
    rows = [line.split(prefix + "inventory ", 1)[-1] for line in boot.splitlines()
            if "amdgpu:" in line and " inventory " in line]
    if len(rows) != 5:
        raise ValueError("unexpected inventory records")
    raw = re.fullmatch(r"bar0=(0x[0-9a-f]+) fb=(0x[0-9a-f]+) hdp=(0x[0-9a-f]+) "
                       r"bif=(0x[0-9a-f]+) vga=(0x[0-9a-f]+)", rows[0])
    atom = re.fullmatch(r"atom_kib start=([0-9]+) fw=([0-9]+) drv=([0-9]+)", rows[1])
    if not raw or not atom:
        raise ValueError("invalid inventory samples")
    bar, fb, hdp, bif, vga = (int(v, 16) for v in raw.groups())
    start, fw, drv = map(int, atom.groups())
    base = (fb & 0xffff) << 24
    end = ((fb >> 16) + 1) << 24
    aperture = 256 << 20
    if (not 0 < bar < (1 << 64) - aperture or bar % aperture
            or max(fb, hdp, bif, vga) >= 0xffffffff
            or end - base != 8 << 30 or hdp << 8 != base
            or rows[2] != f"gpu={base:#x}..{end:#x} visible={base:#x}..{base + aperture:#x}"):
        raise ValueError("inconsistent framebuffer inventory")
    boundary = start << 10 if start else aperture
    first = boundary - (drv << 10)
    last = boundary + (fw << 10)
    if (not 0 < min(fw, drv) <= max(fw, drv) <= 65535
            or first < 65536 or last > end - base or (first | boundary | last) % 4096
            or rows[3] != (f"shadow=0..0x10000 driver={first:#x}..{boundary:#x} "
                           f"fw_end={last if start else 0:#x} scanout=unverified scratch=blocked")):
        raise ValueError("inconsistent Atom exclusions")
    if not re.fullmatch(r"domain=(translated|untranslated|disabled) mc=deferred "
                        r"smu=deferred sdma=validated-only bm=0", rows[4]):
        raise ValueError("invalid inventory completion")


def check(text, mode, mib=8192, *, gpu_only=False):
    boot, marker, listing = text.partition("lspci -kv")
    if not marker or text.count("cmdline:") != 1:
        raise ValueError("expected one boot and a final lspci -kv listing")
    cmdline = boot.split("cmdline:", 1)[1].splitlines()[0].split()
    modes = [arg for arg in cmdline if arg.startswith("saeos.amdgpu=")]
    if mode == "missing":
        if len(modes) != 1 or modes[0] not in ("saeos.amdgpu=discover",
                                               "saeos.amdgpu=vbios",
                                               "saeos.amdgpu=post"):
            raise ValueError("wrong boot mode")
    elif modes != [f"saeos.amdgpu={mode}"]:
        raise ValueError("wrong boot mode")
    gpu = re.findall(r"^([\da-f]{2}:[\da-f]{2})\.0 1002:67df (.*)$", listing, re.M)
    if len(gpu) != 1:
        raise ValueError("expected one Polaris graphics function")
    slot, line = gpu[0]
    audio = re.findall(rf"^{re.escape(slot)}\.1 1002:aaf0 (.*)$", listing, re.M)
    if gpu_only:
        if mode not in INVENTORY or re.search(r"^\S+ 1002:aaf0 ", listing, re.M):
            raise ValueError("expected graphics-only inventory")
        if ("iommu: intel-vtd active (mode=strict," not in boot
                or f"amdgpu: {slot}.0 inventory domain=translated " not in boot):
            raise ValueError("expected strict VT-d translation for graphics")
    elif len(audio) != 1 or "driver found: amdgpu" in audio[0]:
        raise ValueError("missing or incorrectly claimed audio function")
    owner = "(no driver)" if mode == "missing" else "(driver found: amdgpu)"
    if owner not in line:
        raise ValueError(f"expected {owner} on {slot}.0")
    if f"amdgpu: {slot}.0 Polaris10 rev ef" not in boot:
        raise ValueError("missing Polaris10 identity")
    if mode == "missing":
        if "SDMA firmware unavailable" not in boot or "discovery complete" in boot:
            raise ValueError("expected failure before ownership")
    else:
        for name in ("sdma", "sdma1"):
            if f"amdgpu/polaris10_{name}.bin version " not in boot:
                raise ValueError(f"missing firmware check for {name}")
        if f"amdgpu: {slot}.0 discovery complete" not in boot:
            raise ValueError("missing completion message")
    expected_size = f"amdgpu: {slot}.0 CONFIG_MEMSIZE reports {mib} MiB VRAM"
    reports = [expected_size]
    reports.extend(f"amdgpu: {label}" for label in DIAGNOSTICS)
    if mode in REPORT:
        if mode not in POST and boot.count("CONFIG_MEMSIZE") != 1:
            raise ValueError("expected one capacity sample")
        for report in reports:
            if boot.count(report) != 1:
                raise ValueError(f"expected exactly one {report}")
    elif "CONFIG_MEMSIZE" in boot or any(report in boot for report in reports[1:]):
        raise ValueError("unexpected register report")

    if mode in ATOM:
        for report in VBIOS_REPORTS:
            if boot.count(report) != 1:
                raise ValueError(f"expected exactly one {report}")
    elif any(report in boot for report in VBIOS_REPORTS):
        raise ValueError("unexpected VBIOS report")

    post_markers = (
        f"amdgpu: {slot}.0 AtomVM ready",
        f"amdgpu: {slot}.0 ASIC_Init POST complete",
    )
    reset_markers = (
        f"amdgpu: {slot}.0 BACO reset complete",
        f"amdgpu: {slot}.0 PCI CONFIG reset complete",
    )
    if mode in POST:
        for marker_line in post_markers:
            if boot.count(marker_line) != 1:
                raise ValueError(f"expected exactly one {marker_line}")
        if sum(boot.count(m) for m in reset_markers) != 1:
            raise ValueError(f"expected exactly one reset completion marker for {slot}.0")
        if not re.search(
            rf"amdgpu: {re.escape(slot)}\.0 ASIC_Init POST complete \(.*BIOS_SCRATCH_7=0x[0-9a-fA-F]+, bm=0\)",
            boot,
        ):
            raise ValueError("missing verified POST completion telemetry with bm=0")
        match = re.search(r"BIOS_SCRATCH_7=(0x[0-9a-fA-F]+), bm=0\)", boot)
        if not match or (int(match.group(1), 16) & 0x200) == 0:
            raise ValueError("ASIC_Init complete bit not set in BIOS_SCRATCH_7")
    elif any(marker_line in boot for marker_line in post_markers + reset_markers):
        raise ValueError("unexpected POST report")

    if mode in INVENTORY:
        check_inventory(boot, slot, mib)
    elif re.search(r"amdgpu: .* inventory ", boot):
        raise ValueError("unexpected inventory report")

    prefix = f"amdgpu: {slot}.0 "
    if mode in WRITES:
        proof = (prefix + "scratch offset=0xff00000 bytes=4096 patterns=2 "
                 "guards=ok restore=ok vga=restored bm=0")
        if (boot.count(prefix + "scratch ") != 1 or boot.count(proof) != 1
                or not boot.index(prefix + "inventory domain=") < boot.index(proof)
                < boot.index(prefix + "discovery complete")
                or "inventory atom_kib start=8388576 fw=32 drv=32" not in boot
                or "DCE CRTC master enables [0,0,0,0,0,0]" not in boot):
            raise ValueError("invalid scratch evidence")
    elif prefix + "scratch " in boot:
        raise ValueError("unexpected scratch test")

    if mode in FIRMWARE:
        events = [prefix + "scratch offset=", "amdgpu: Polaris MC trained version=",
                  "amdgpu: SMU7 started version=", prefix + "SMU7 ucode mask=",
                  prefix + "recovery BACO POST verified bm=0",
                  prefix + "discovery complete (firmware test reset)"]
        positions = [boot.find(key) for key in events]
        loaded = re.search(re.escape(prefix) + r"SMU7 ucode mask=0x47e status=(0x[0-9a-f]+) bm=0", boot)
        blobs = re.findall(r"amdgpu: verified amdgpu/polaris10_(\w+)\.bin version=0x[0-9a-f]+ bytes=[1-9][0-9]*", boot)
        expected = ["mc", "k_smc", "rlc", "ce_2", "pfp_2", "me_2", "mec_2", "sdma", "sdma1"]
        if (any(boot.count(key) != 1 for key in events) or positions != sorted(positions)
                or not loaded or int(loaded.group(1), 16) & 0x47e != 0x47e
                or blobs != expected):
            raise ValueError("invalid SMU loading or recovery evidence")
    elif prefix + "SMU7 ucode" in boot or "amdgpu: Polaris MC trained" in boot:
        raise ValueError("unexpected firmware upload")

    if mode in ADVANCED:
        if prefix + "inventory domain=translated " not in boot:
            raise ValueError("GART requires a translated device")
        events = [prefix + "SMU7 ucode mask=",
                  prefix + "GART vmid=0 table=0xf40f400000 pages=34 translated=1 invalidate=ok bm=0",
                  prefix + "GART disabled pending=0 faults=0 bm=0",
                  prefix + "recovery BACO POST verified bm=0"]
        positions = [boot.find(key) for key in events]
        if any(boot.count(key) != 1 for key in events) or positions != sorted(positions):
            raise ValueError("invalid GART evidence")
    elif prefix + "GART " in boot:
        raise ValueError("unexpected GART test")

    ring = "amdgpu: SDMA0 marker=0x5ae00000 fence=1 rptr=64 bm=1"
    if mode in ("ring", "copy", "irq"):
        if (boot.count(ring) != 1 or not boot.index(prefix + "GART vmid=")
                < boot.index(ring) < boot.index(prefix + "GART disabled")):
            raise ValueError("missing SDMA execution evidence")
    elif "amdgpu: SDMA0 marker=" in boot:
        raise ValueError("unexpected SDMA submission")
    if mode in ("copy", "irq"):
        events = [ring]
        for off, length, seq in ((4096, 4096, 1), (4080, 8192, 3), (64, 65408, 69)):
            events.append(f"amdgpu: SDMA copy offset={off} bytes={length} seed={seq * 147} "
                          "intermediate=ok guards=ok mismatches=0")
        events.extend(["amdgpu: SDMA0 wrap=ok fence=71", prefix + "GART disabled"])
        positions = [boot.find(key) for key in events]
        if any(boot.count(key) != 1 for key in events) or positions != sorted(positions):
            raise ValueError("missing SDMA copy evidence")
    elif "amdgpu: SDMA copy " in boot:
        raise ValueError("unexpected SDMA copy")

    gfx_ring = "amdgpu: GFX0 ring scratch=0xdeadbeef marker=0x5ae50000 fence=2 rptr=512 bm=1"
    if mode in GFX:
        if (boot.count(gfx_ring) != 1 or not boot.index(prefix + "GART vmid=")
                < boot.index(gfx_ring) < boot.index(prefix + "GART disabled")):
            raise ValueError("missing GFX0 ring execution evidence")
    elif "amdgpu: GFX0 " in boot:
        raise ValueError("unexpected GFX0 execution")

    if mode in DRAW:
        import runpy
        checker = runpy.run_path(str(Path(__file__).with_name("polaris_frames.py")))
        checker["check_draw"](mode, boot, prefix, gfx_ring)
    elif mode == "irq":
        vector = re.findall(r"amdgpu: IH vector=(\d+) remapped=1 target=1", boot)
        drained = "amdgpu: IH drained traps=71 rptr=1136 wptr=1136"
        ack = "amdgpu: IH traps=71 source=224 ring=0 ack=ok msi=off"
        if (len(vector) != 1 or not 32 <= int(vector[0]) <= 255 or boot.count(ack) != 1
                or boot.count(drained) != 1
                or not boot.index("amdgpu: IH vector=") < boot.index(ring)
                < boot.index("amdgpu: SDMA0 wrap=ok") < boot.index(drained) < boot.index(ack)
                < boot.index(prefix + "GART disabled")):
            raise ValueError("missing IH delivery or teardown")
    elif mode == "gfx-irq":
        vector = re.findall(r"amdgpu: IH vector=(\d+) remapped=1 target=1", boot)
        wrap = "amdgpu: GFX0 irq wrap=ok submissions=8 fence=10 rptr=512"
        drained = "amdgpu: IH drained traps=16 msis=8 rptr=256 wptr=256"
        ack = "amdgpu: IH traps=16 source=181 ring=0 ack=ok msi=off"
        if (len(vector) != 1 or not 32 <= int(vector[0]) <= 255
                or "amdgpu: GFX0 compute " in boot
                or any(boot.count(line) != 1 for line in (wrap, drained, ack))
                or not boot.index(gfx_ring) < boot.index("amdgpu: IH vector=")
                < boot.index(wrap) < boot.index(drained) < boot.index(ack)
                < boot.index(prefix + "GART disabled")):
            raise ValueError("missing GFX0 EOP interrupt or teardown evidence")
    elif mode == "compute":
        vector = re.findall(r"amdgpu: IH vector=(\d+) remapped=1 target=1", boot)
        vram = ("amdgpu: GFX0 compute pass=vram words=16384 groups=256 "
                "seed=0x13579bdf sdma=ok mismatches=0")
        gart = ("amdgpu: GFX0 compute pass=gart words=16128 groups=252 "
                "seed=0x2468ace1 guards=ok mismatches=0")
        drained = "amdgpu: IH drained traps=4 msis=2 rptr=64 wptr=64"
        ack = "amdgpu: IH traps=4 source=181 ring=0 ack=ok msi=off"
        if (len(vector) != 1 or not 32 <= int(vector[0]) <= 255
                or "amdgpu: GFX0 irq " in boot
                or any(boot.count(line) != 1 for line in (vram, gart, drained, ack))
                or not boot.index(gfx_ring) < boot.index("amdgpu: IH vector=")
                < boot.index(vram) < boot.index(gart) < boot.index(drained) < boot.index(ack)
                < boot.index(prefix + "GART disabled")):
            raise ValueError("missing GFX0 compute or teardown evidence")
    else:
        if "amdgpu: IH " in boot or "amdgpu: GFX0 irq " in boot or "amdgpu: GFX0 compute " in boot:
            raise ValueError("unexpected interrupts or GFX0 diagnostics")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", choices=("probe", "missing", *REPORT))
    parser.add_argument("capture", type=Path)
    parser.add_argument("--mib", type=int, choices=(4096, 8192), default=8192)
    parser.add_argument("--gpu-only", action="store_true",
                        help="require graphics-only inventory with strict VT-d")
    args = parser.parse_args()
    try:
        check(args.capture.read_text(errors="replace"), args.mode, args.mib, gpu_only=args.gpu_only)
        if args.mode in DRAW:
            from polaris_frames import save
            save(args.mode, args.capture)
    except ValueError as error:
        parser.exit(1, f"{args.capture}: {error}\n")
    print(f"PASS {args.mode} {args.capture}")
