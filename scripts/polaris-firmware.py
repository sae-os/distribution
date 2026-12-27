"""Stage only the pinned Polaris files, including AMD's redistribution terms."""
import base64
import hashlib
import json
import os
from pathlib import Path
import tempfile
import urllib.request

ROOT = "https://kernel.googlesource.com/pub/scm/linux/kernel/git/firmware/linux-firmware.git/+/"


def stage(cache, spec, offline):
    entries = []
    for name, digest in spec["files"].items():
        path = cache / name
        if path.is_file():
            data = path.read_bytes()
        elif offline:
            raise SystemExit(f"Missing cached firmware: {path}")
        else:
            url = ROOT + spec["revision"] + "/" + name + "?format=TEXT"
            with urllib.request.urlopen(url, timeout=45) as response:
                data = base64.b64decode(response.read(), validate=True)
        if hashlib.sha256(data).hexdigest() != digest:
            raise SystemExit(f"SHA-256 mismatch: {path}")
        if not path.exists():
            path.parent.mkdir(parents=True, exist_ok=True)
            with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as temp:
                temp.write(data)
            os.replace(temp.name, path)
        dest = "/usr/share/licenses/amdgpu/" if name == "LICENSE.amdgpu" else "/lib/firmware/"
        entries.append(f'[[file]]\nsource = "{name}"\ntarget = "{dest}{name}"\nmode = 0o644\n')
    (cache / "overlay.toml").write_text("\n".join(entries))


if __name__ == "__main__":
    stage(Path("target/polaris"), json.loads(Path("configs/polaris10.json").read_text()),
          os.getenv("FIRMWARE_OFFLINE") == "1")
