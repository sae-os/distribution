"""Check a single SaeOS lab capture against the RX 570 discovery contract."""
import argparse
from pathlib import Path
import re


DIAGNOSTICS = ("BIF fuse revision", "SRBM VMC", "GRBM GUI", "SDMA idle",
               "SRBM UVD", "DCE CRTC")
VBIOS_REPORTS = ("amdgpu: VBIOS ", "amdgpu: ATOM BIOS pn=",
                 "amdgpu: ATOM tables ", "amdgpu: FirmwareInfo ",
                 "amdgpu: VRAM_Info ")


def check(text, mode, mib=8192):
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
    if len(audio) != 1 or "driver found: amdgpu" in audio[0]:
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
    if mode in ("discover", "vbios", "post"):
        if mode != "post" and boot.count("CONFIG_MEMSIZE") != 1:
            raise ValueError("expected one capacity sample")
        for report in reports:
            if boot.count(report) != 1:
                raise ValueError(f"expected exactly one {report}")
    elif "CONFIG_MEMSIZE" in boot or any(report in boot for report in reports[1:]):
        raise ValueError("unexpected register report")

    if mode in ("vbios", "post"):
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
    if mode == "post":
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


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", choices=("discover", "probe", "vbios", "post", "missing"))
    parser.add_argument("capture", type=Path)
    parser.add_argument("--mib", type=int, choices=(4096, 8192), default=8192)
    args = parser.parse_args()
    try:
        check(args.capture.read_text(errors="replace"), args.mode, args.mib)
    except ValueError as error:
        parser.exit(1, f"{args.capture}: {error}\n")
    print(f"PASS {args.mode} {args.capture}")
