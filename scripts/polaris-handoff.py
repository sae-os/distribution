"""Validate the post-shutdown PCI snapshot together with the pair's kernel log."""
import argparse
from pathlib import Path
import re


def check(state, journal):
    for function, expected in enumerate(("67df1002", "aaf01002")):
        address = f"0000:01:00.{function}"
        reads = [line.split() for line in state.splitlines() if line.startswith(address + " ")]
        if reads != [[address, expected]]:
            raise ValueError(f"{address} missing or inaccessible")
        if f"vfio-pci {address}: reset done" not in journal:
            raise ValueError(f"missing reset for {address}")
    if not all(flag in state for flag in ("BusMaster-", "TransPend-")) or re.search(
        r"BusMaster\+|TransPend\+|header type 7f|rev ff", state, re.I
    ):
        raise ValueError("PCI device unavailable or still active")
    for line in journal.splitlines():
        if "01:00." in line and re.search(
            r"D3cold|inaccessible|not ready|timed? out|timeout|reset failed", line, re.I
        ):
            raise ValueError(line)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("state", type=Path)
    parser.add_argument("journal", type=Path)
    args = parser.parse_args()
    check(args.state.read_text(), args.journal.read_text())
    print("PASS Polaris PCI handoff")
