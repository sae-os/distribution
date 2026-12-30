"""Check the serial evidence for a Polaris Vulkan desktop boot."""
from pathlib import Path
import re
import sys


def check(log):
    for marker in (
        "unified desktop registered (renderD128 + HDMI zero-copy",
        "STAGE11 syncobj PASS",
        "STAGE11 triangle and timeline PASS",
        "STAGE11 transfer 4096 bytes PASS",
        "STAGE11 Vulkan PASS cycles=1\n",
        "STAGE11 concurrent users PASS",
        "first desktop scanout active mode=vram-dmabuf",
        "Selected GPU 0: AMD Radeon RX 570 Series (RADV POLARIS10)",
        "DCE CRTC0 teardown complete crtcs=idle",
    ):
        if marker not in log:
            raise ValueError(f"missing {marker}")
    if not re.search(r"driverID\s*= DRIVER_ID_MESA_RADV", log):
        raise ValueError("missing Vulkan driver identity")
    # SaeOS sh expands $? before running a line, so the status needs its own.
    if not re.search(r"vkcube .*--c 300\nSelected GPU 0:[^\n]*\n[^\n]*echo status=\$\?\nstatus=0\n", log):
        raise ValueError("missing successful 300-frame run")
    final = log.rsplit("DCE CRTC0 teardown complete", 1)[-1]
    if not re.search(r"renderD128 quiesced bm=0 pending=0 .*vram_used=0 pt_used=0 faults=0", final):
        raise ValueError("missing clean post-desktop release")
    if re.search(r"SIGILL|SIGSEGV|VK_ERROR_|panic|GPUVM fault|assertion .*failed|timed out", log):
        raise ValueError("guest failure")


if __name__ == "__main__":
    if len(sys.argv) < 2:
        raise SystemExit("usage: polaris-vulkan-check.py LOG ...")
    for path in sys.argv[1:]:
        check(Path(path).read_text())
        print("PASS", path)
