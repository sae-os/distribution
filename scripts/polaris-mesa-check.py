"""Validate one diskless SaeOS qualification capture before VFIO handoff."""
import re
import sys
from pathlib import Path


def check(log):
    for marker, count in {
        "STAGE9: ALL NATIVE RENDER TESTS PASS": 1,
        "STAGE9: isolation+fault+sigkill PASS": 1,
        "STAGE9: gfx+sdma PASS": 1,
        "STAGE9: libdrm BO+CS PASS": 1,
        "memory stream PASS": 1,
        "STAGE9: concurrent EGL users PASS": 1,
        "polaris-egl-test PASS cycles=3": 2,
        "polaris-egl-test PASS cycles=100": 1,
        "magenta [255,0,255,255] PASS": 106,
        "RGB triangle PASS": 106,
        "textured quad PASS": 106,
    }.items():
        if log.count(marker) != count:
            raise ValueError(f"{marker}: expected {count}, got {log.count(marker)}")
    users = re.findall(r"uid=(\d+) renderer=.*?\(radeonsi, polaris10, ACO,", log)
    if sorted(users) != ["1000", "1000", "1001"]:
        raise ValueError(f"unexpected renderer identities {users}")
    if re.search(r"FAIL|SIGSEGV|panic|timed out|quiesce shutdown failed|assertion failed", log, re.I):
        raise ValueError("guest failure")
    faults = re.findall(r"GPUVM fault vmid=(\d+) addr=(\w+)", log)
    if len(faults) != 1 or not 1 <= int(faults[0][0]) <= 15 or faults[0][1] != "0x800000":
        raise ValueError(f"unexpected GPUVM faults {faults}")
    exits = [line for line in log.splitlines() if "renderD128 quiesced" in line]
    if not exits or len(exits) != log.count("renderD128 active"):
        raise ValueError("render client still active")
    for line in exits:
        if "bm=0 pending=0 ih=Ok(Some(())) gfx=Ok(()) sdma=Ok(())" not in line:
            raise ValueError(line)
    if "vram_used=0 pt_used=0 faults=1" not in exits[-1]:
        raise ValueError(exits[-1])


if __name__ == "__main__":
    for filename in sys.argv[1:]:
        check(Path(filename).read_text())
        print("PASS", filename)
