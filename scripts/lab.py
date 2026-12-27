"""Deploy a SaeOS ISO to a dedicated diskless Proxmox VM over verified SSH."""
import hashlib
import os
from pathlib import Path
import re
import select
import subprocess
import sys
import time


def remote(command, *, stdin=subprocess.DEVNULL, timeout=90):
    return subprocess.run(ssh + [command], stdin=stdin, stdout=subprocess.PIPE,
                          timeout=timeout, check=True).stdout.decode().strip()


def status(number):
    return remote(f"qm status {number}")


def config(number):
    return dict(line.split(": ", 1) for line in remote(f"qm config {number}").splitlines()
                if ": " in line)


def check_guest(cfg):
    if "args" in cfg:
        raise SystemExit("Refusing custom QEMU arguments")
    if cfg.get("name") != os.environ["LAB_NAME"] or cfg.get("serial0") != "socket":
        raise SystemExit("Check LAB_NAME and serial0")
    for key, value in cfg.items():
        if re.fullmatch(r"(ide|scsi|sata|virtio)\d+", key):
            if key != "ide2" or "media=cdrom" not in value:
                raise SystemExit("Refusing a VM with writable disks")
    if "media=cdrom" not in cfg.get("ide2", ""):
        raise SystemExit("Expected an ide2 CD drive")


def deploy(image):
    digest = hashlib.sha256(image.read_bytes()).hexdigest()
    name = f"saeos-{digest}.iso"
    # The lab uses Proxmox's default directory storage for optical media.
    path = "/var/lib/vz/template/iso/" + name
    with image.open("rb") as f:
        if remote(f"test -e {path} && echo cached || echo missing") == "missing":
            remote(f"set -e; tmp=$(mktemp {path}.XXXXXX); cat > $tmp; "
                   f"echo '{digest}  '$tmp | sha256sum -c -; mv $tmp {path}",
                   stdin=f, timeout=180)
    if remote(f"sha256sum {path}").split()[0] != digest:
        raise SystemExit("Remote ISO checksum mismatch")
    remote(f"qm set {vm} --ide2 local:iso/{name},media=cdrom")
    print("Deployed", name)


def capture(*, running):
    folder = Path("target/lab")
    folder.mkdir(parents=True, exist_ok=True)
    log = folder / f"{vm}-{time.time_ns()}.log"
    print("Serial log", log, flush=True)
    command = f"timeout 95 socat - UNIX-CONNECT:/run/qemu-server/{vm}.serial0"
    with log.open("wb") as out, subprocess.Popen(
        ssh + [command], stdin=subprocess.PIPE, stdout=subprocess.PIPE
    ) as proc:
        def until_prompt():
            data = bytearray()
            end = time.monotonic() + 45
            while (remaining := end - time.monotonic()) > 0:
                if not select.select([proc.stdout], [], [], remaining)[0]:
                    break
                chunk = os.read(proc.stdout.fileno(), 8192)
                if not chunk:
                    break
                out.write(chunk)
                data.extend(chunk)
                if re.search(rb"saeos:[^\r\n]*[$#] $", data):
                    return data.decode(errors="replace")
            raise SystemExit(f"Missing serial prompt, inspect {log}")

        try:
            if running:
                proc.stdin.write(b"\n")
                proc.stdin.flush()
            until_prompt()
            proc.stdin.write(b"lspci -kv\n")
            proc.stdin.flush()
            data = until_prompt()
        finally:
            proc.terminate()
    if "PCI bridge" not in data or "bar0 " not in data:
        raise SystemExit(f"Missing lspci output, inspect {log}")
    for dev in os.getenv("LAB_EXPECT", "").split():
        if dev not in data:
            raise SystemExit(f"Missing {dev}, inspect {log}")
    print("Serial PCI enumeration passed")


if __name__ == "__main__":
    action = sys.argv[1]
    vm = int(os.environ["LAB_VM"])
    ssh = ["ssh", "-oBatchMode=yes", "-oStrictHostKeyChecking=yes", "-oConnectTimeout=8"]
    if os.getenv("LAB_SSH_CONFIG"):
        ssh += ["-F", os.environ["LAB_SSH_CONFIG"]]
    ssh += ["--", os.environ["LAB_HOST"]]
    guest = config(vm)
    check_guest(guest)
    state = status(vm)
    print(vm, guest["name"], state, flush=True)
    if action == "status":
        print(guest.get("hostpci0", "No PCI passthrough"))
    elif action == "stop":
        if state == "status: running":
            remote(f"qm stop {vm}")
    elif action == "serial":
        capture(running=True)
    elif action in ("deploy", "run"):
        if state != "status: stopped":
            raise SystemExit("Stop the lab guest before deployment")
        if any(k.startswith("hostpci") for k in guest):
            peer = int(os.environ["LAB_PEER"])
            if peer == vm or status(peer) != "status: stopped":
                raise SystemExit("Release the device from the reference VM first")
        deploy(Path(sys.argv[2]))
        if action == "run":
            remote(f"qm start {vm}")
            capture(running=False)
    else:
        raise SystemExit("Unknown lab operation")
