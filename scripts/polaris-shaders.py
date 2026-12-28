"""Compile the diagnostic gfx803 ABI. Only .text enters the guest."""
import hashlib
from pathlib import Path
import struct
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
FLAGS = ["-mtriple=amdgcn-amd-unknown", "-mcpu=gfx803", "-filetype=obj"]


def build(out):
    out.mkdir(parents=True, exist_ok=True)
    version = subprocess.check_output(["llc", "--version"], text=True)
    if "LLVM version 23.1.7\n" not in version:
        raise SystemExit("Stage 6 shader build requires LLVM 23.1.7")
    bundle = bytearray(struct.pack("<4sIII", b"S6PM", 1, 803, 3))
    for name in ("vertex", "pixel", "texture"):
        obj = out / (name + ".o")
        src = ROOT / "shaders/polaris" / (name + ".ll")
        subprocess.run(["llc", *FLAGS, src, "-o", obj], check=True)
        reloc = subprocess.check_output(["llvm-readobj", "-r", obj])
        if b"Relocations [\n]" not in reloc:
            raise ValueError("unresolved shader relocation")
        code = out / (name + ".bin")
        subprocess.run(["llvm-objcopy", "--dump-section", f".text={code}", obj], check=True)
        asm = subprocess.check_output(["llvm-objdump", "-d", "--mcpu=gfx803", obj], text=True)
        (out / (name + ".asm")).write_text(asm)
        data = code.read_bytes()
        if not 0 < len(data) <= 256 or len(data) % 4 or "s_endpgm" not in asm:
            raise ValueError("invalid shader size or termination")
        bundle.extend(struct.pack("<I", len(data)) + data.ljust(256, b"\0"))
    for kind in range(3):
        for i, (x, y) in enumerate(((16, 12), (112, 27), (40, 81))):
            attr = [(1, 0, 1), (i == 0, i == 1, i == 2), ((x-24)/80, (y-16)/56, 0)][kind]
            bundle.extend(struct.pack("<8f", x/64-1, y/48-1, 0, 1, *attr, 1))
    for frame in range(2):
        for y in range(8):
            for x in range(8):
                bundle.extend((32*x+15, 32*y+15, (x*19+y*11+frame*127) % 256, 255))
    digest = hashlib.sha256(bundle).hexdigest()
    if digest != "0a96827cc77152818326dee24b24be572bfc1ceccc36f6fa3081e8e4b525af37":
        raise ValueError("unexpected draw ABI digest, review disassembly and kernel pin")
    (out / "draw.bin").write_bytes(bundle)
    print(digest, len(bundle))
    (out / "assets.toml").write_text(
        '[[file]]\nsource = "draw.bin"\ntarget = "/lib/firmware/saeos/polaris/draw.bin"\nmode = 0o644\n')


if __name__ == "__main__":
    build(Path(sys.argv[1]))
