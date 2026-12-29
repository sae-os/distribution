"""Validate one Stage 10 GPU-accelerated Sway + Wayland EGL qualification capture."""
import re
import sys
from pathlib import Path


def check(log):
    for marker in (
        "unified desktop registered (renderD128 + HDMI zero-copy, mode=Some((1280, 720)), bm=0)",
        "STAGE10_DMABUF: PRIME export/import, SCM_RIGHTS, and negative checks PASS",
        "STAGE10_DMABUF: PASS 120 zero-copy VRAM flips",
        "DCE CRTC0 live 1280x720@60.000Hz",
        "first desktop scanout active mode=vram-dmabuf",
        "DCE CRTC0 teardown complete crtcs=idle",
    ):
        if marker not in log:
            raise ValueError(f"missing marker: {marker}")

    if not re.search(
        r"WAYLAND_GL_READY renderer=AMD Radeon RX 570 Series \(radeonsi, polaris10, ACO,",
        log,
    ):
        raise ValueError("missing WAYLAND_GL_READY with Polaris10 ACO renderer")

    passes = [int(n) for n in re.findall(r"WAYLAND_GL_PASS frames=(\d+)", log)]
    if not passes or max(passes) < 60:
        raise ValueError(f"insufficient Wayland GL presented frames: {passes}")

    if "mode=cpu-sdma" in log:
        raise ValueError("unexpected fallback to CPU SDMA staging during GL desktop run")

    if re.search(
        r"\bFAIL\b|amdgpu:[^\n]*failed|SIGSEGV|panic|timed out|quiesce shutdown failed|assertion failed|GPUVM fault",
        log,
    ):
        raise ValueError("guest failure or unexpected GPUVM fault")

    actives = log.count("desktop active (GFX0 + SDMA0 + IH + VM_CONTEXT1, bm=1)")
    exits = [line for line in log.splitlines() if "renderD128 quiesced" in line]
    if not exits or len(exits) != actives:
        raise ValueError(f"unbalanced hardware active ({actives}) vs quiesced ({len(exits)})")

    for line in exits:
        if "bm=0 pending=0 ih=Ok(Some(())) gfx=Ok(()) sdma=Ok(())" not in line:
            raise ValueError(f"unclean quiesce: {line}")

    if "vram_used=0 pt_used=0 faults=0" not in exits[-1]:
        raise ValueError(f"leaked VRAM/PT or fault at final quiesce: {exits[-1]}")


if __name__ == "__main__":
    for filename in sys.argv[1:]:
        check(Path(filename).read_text())
        print("PASS", filename)
