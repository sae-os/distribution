"""Strict RX 570 readback transport and independent pixel-center reference."""
import hashlib
from pathlib import Path
import re
import struct

MODES = {"rt-copy": ["copy"], "triangle": ["solid"], "triangle-rgb": ["rgb"],
         "triangle-texture": ["tex0", "tex1"], "triangle-irq": ["rgb", "tex0", "rgb", "tex1"]*2}


def expected(kind, x, y):
    if kind == "copy":
        return struct.pack("<I", ((y*128+x)*0x9e3779b9 ^ 0x5a6a1234) & 0xffffffff), 0

    def edge(a, b):
        return (b[0]-a[0])*(2*y+1-2*a[1]) - (b[1]-a[1])*(2*x+1-2*a[0])

    a, b, c = (16, 12), (112, 27), (40, 81)
    weights = edge(b, c), edge(c, a), edge(a, b)
    # The three edges avoid all pixel centers. UV boundaries are integral.
    if min(weights) < 0:
        return bytes((12, 20, 36, 255)), 0
    if kind == "solid":
        return bytes((255, 0, 255, 255)), 0
    if kind == "rgb":
        return bytes([round(255*w/sum(weights)) for w in weights] + [255]), 1
    u = min(7, max(0, (x-24)//10))
    v = min(7, max(0, (y-16)//7))
    return bytes((32*u+15, 32*v+15, (19*u+11*v+127*int(kind[-1])) % 256, 255)), 0


def verify(frame, kind):
    if len(frame) != 49152:
        raise ValueError("incorrect frame length")
    errors = 0
    worst = 0
    first = None
    for n in range(128*96):
        x, y = n % 128, n // 128
        ref, tol = expected(kind, x, y)
        got = frame[4*n:4*n+4]
        diff = max(abs(a-b) for a, b in zip(got, ref))
        worst = max(worst, diff)
        if diff > tol or got[3] != ref[3]:
            errors += 1
            first = first or (x, y, got.hex(), ref.hex())
    if errors:
        raise ValueError(f"{kind}: {errors} pixels differ, max={worst}, first x,y,got,want={first}")
    return worst


def frames(mode, boot):
    lines = iter(line for line in boot.splitlines() if line.startswith("S6 "))
    for i, kind in enumerate(MODES[mode]):
        if next(lines, "") != f"S6 begin {i} 128 96 512 rgba8 49152":
            raise ValueError("invalid frame header")
        data = bytearray()
        for y in range(96):
            row = re.fullmatch(rf"S6 row {i} {y} ([0-9a-f]{{10,1280}})", next(lines, ""))
            if not row:
                raise ValueError(f"bad frame {i} row {y}")
            runs = bytes.fromhex(row[1])
            if (len(runs) % 5 or 0 in runs[::5] or sum(runs[::5]) != 128):
                raise ValueError("invalid pixel run")
            for off in range(0, len(runs), 5):
                data.extend(runs[off+1:off+5] * runs[off])
        if next(lines, "") != f"S6 end {i} {hashlib.sha256(data).hexdigest()}":
            raise ValueError("frame checksum mismatch")
        yield i, kind, bytes(data)
    if next(lines, None) is not None:
        raise ValueError("surplus frame data")


def check_draw(mode, boot, prefix, ring):
    events = [ring]
    kinds = MODES[mode]
    if mode == "rt-copy":
        events.append("amdgpu: rt-copy bytes=49152 guards=ok mismatches=0")
    else:
        tiles = re.findall(r"amdgpu: GB_TILE_MODE8=(0x[0-9a-f]+)", boot)
        if len(tiles) != 1 or int(tiles[0], 16) != 0x304:
            raise ValueError("invalid linear tile mode")
        events.extend(["amdgpu: GB_TILE_MODE8=", "amdgpu: no-draw control=ok"])
        if mode == "triangle-irq":
            vectors = re.findall(r"amdgpu: IH vector=(\d+) remapped=1 target=1", boot)
            if len(vectors) != 1 or not 32 <= int(vectors[0]) <= 255:
                raise ValueError("missing remapped draw vector")
            events.append("amdgpu: IH vector=")
        for i, kind in enumerate(kinds):
            k = 0 if kind == "solid" else 1 if kind == "rgb" else 2
            events.append(f"amdgpu: draw frame={i} kind={k} fence={8+i} rptr={(8+i)*256%1024} guards=ok")
    if mode == "triangle-irq":
        events.extend(["amdgpu: IH drained traps=16 msis=8 rptr=256 wptr=256",
                       "amdgpu: IH traps=16 source=181 ring=0 ack=ok msi=off"])
    elif "amdgpu: IH " in boot:
        raise ValueError("unexpected interrupt")
    events.extend([prefix+"GART disabled", "S6 begin 0 ", prefix+"recovery BACO POST verified"])
    if (any(boot.count(e) != 1 for e in events)
            or [boot.index(e) for e in events] != sorted(boot.index(e) for e in events)
            or boot.count("amdgpu: draw frame=") != (0 if mode == "rt-copy" else len(kinds))):
        raise ValueError("invalid graphics sequence")
    for _, kind, frame in frames(mode, boot):
        verify(frame, kind)


def save(mode, capture):
    from PIL import Image
    for i, kind, frame in frames(mode, capture.read_text(errors="replace")):
        print(f"frame={i} {kind} max_error={verify(frame, kind)}")
        base = Path(f"{capture.with_suffix('')}-{i}-{kind}")
        base.with_suffix(".rgba").write_bytes(frame)
        png = base.with_suffix(".png")
        Image.frombytes("RGBA", (128, 96), frame).save(png)
        with Image.open(png) as decoded:
            if decoded.tobytes() != frame:
                raise ValueError("PNG pixel mismatch")
