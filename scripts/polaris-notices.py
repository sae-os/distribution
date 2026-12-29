"""Emit mkinitramfs entries for the two Polaris graphics overlays."""

import json
import re
import sys
from pathlib import Path


def entry(source, name):
    path = source.resolve(strict=True)
    if not path.is_file() or not path.stat().st_size:
        raise ValueError(f"missing notice: {path}")
    print("[[file]]")
    print("source=" + json.dumps(str(path), ensure_ascii=False))
    print('target="/usr/share/licenses/' + name + '"')
    print("mode=0o644")


# Keep upstream comment blocks intact, including file-specific grants. A
# package-wide MIT template alone loses the names of individual authors.
COMMENT = re.compile(rb"/\*.*?\*/|(?://[^\n]*\n[ \t]*)+", re.S)
NOTICE = re.compile(rb"copyright|SPDX-License-Identifier|permission is hereby", re.I)


def collect(root, patterns, output):
    blocks = {}
    for path in sorted({p for pattern in patterns for p in root.glob(pattern)}):
        if path.suffix not in {".c", ".cpp", ".cc", ".cxx", ".h", ".hpp", ".inl", ".S"}:
            continue
        data = path.read_bytes()
        for match in COMMENT.finditer(data):
            block = match.group().strip()
            if NOTICE.search(block):
                blocks.setdefault(block, path.relative_to(root))
    if not blocks:
        raise ValueError(f"no copyright notices found in {root}")
    with output.open("wb") as stream:
        for block, example in blocks.items():
            stream.write(f"From {example}\n".encode() + block + b"\n\n")


def main(gfx, gl=None):
    src = gfx / "src"
    mesa = src / "mesa"
    entry(mesa / "docs/license.rst", "mesa/license.rst")
    for path in sorted((mesa / "licenses").rglob("*")):
        if path.is_file():
            entry(path, "mesa/" + str(path.relative_to(mesa)))
    for project, patterns in {
        "mesa": ["src/**/*", "include/**/*"],
        "libdrm": ["*", "amdgpu/*", "include/drm/*"],
        "elfutils": ["lib/*", "libelf/*"],
    }.items():
        output = gfx / (project + "-notices.txt")
        collect(src / project, patterns, output)
        entry(output, project + "/NOTICES")
    for name in ("COPYING", "COPYING-LGPLV3", "COPYING-GPLV2"):
        entry(src / "elfutils" / name, "elfutils/" + name)
    for project in ("libcxx", "libcxxabi", "compiler-rt"):
        entry(gfx / "llvm/src" / project / "LICENSE.TXT", project + "/LICENSE.TXT")
    work = gfx.parent / "saeos-ports/wayland/work"
    for project in ("wayland-1.23.1", "wayland-protocols-1.38"):
        entry(work / project / "COPYING", project + "/COPYING")
    entry(work / "libffi-3.4.6/LICENSE", "libffi/LICENSE")
    if gl:
        wlroots = gl / "src/wlroots-0.18.2"
        entry(wlroots / "LICENSE", "wlroots/LICENSE")
        collect(wlroots, ["**/*"], gl / "wlroots-notices.txt")
        entry(gl / "wlroots-notices.txt", "wlroots/NOTICES")
        collect(gl / "apps", ["xdg-shell-protocol.c"], gl / "xdg-notices.txt")
        entry(gl / "xdg-notices.txt", "wayland-protocols-1.38/xdg-shell")
        entry(work / "pixman-0.44.2/COPYING", "pixman/COPYING")
        entry(work / "libxkbcommon-1.7.0/LICENSE", "libxkbcommon/LICENSE")
        entry(work / "xkeyboard-config-2.43/COPYING", "xkeyboard-config/COPYING")
    else:
        entry(gfx.parent / "desktop/src/zlib/LICENSE", "zlib/LICENSE")


if __name__ == "__main__":
    main(*map(Path, sys.argv[1:]))
