#!/usr/bin/env python3
"""Resolve SaeOS live image profiles and assemble a hybrid ISO."""

import argparse
import curses
import filecmp
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import tomllib

ROOT = Path(__file__).resolve().parents[1]
PROFILES = ROOT / "configs/images"
SESSIONS = ("console", "sway", "hyprland")


def load(path):
    return tomllib.loads(Path(path).read_text())


def catalogue():
    result = {}
    for path in sorted((ROOT / "sources/ports").glob("*/ports.toml")):
        for key, port in load(path).items():
            if key in result:
                raise ValueError(f"duplicate port {key} in {path}")
            result[key] = port
    return result


def resolve(ports, selected, session):
    if session not in SESSIONS:
        raise ValueError(f"unknown session {session}")
    reasons = {}
    visiting = []

    def visit(key, reason):
        if key not in ports:
            raise ValueError(f"missing port {key} needed by {reason}")
        if key in visiting:
            raise ValueError("dependency cycle: " + " -> ".join(visiting + [key]))
        if key not in reasons:
            visiting.append(key)
            for dep in ports[key].get("requires", []):
                visit(dep, key)
            visiting.pop()
            reasons[key] = []
        reasons[key].append(reason)

    for key in sorted(set(selected)):
        visit(key, "selected")
    if session != "console":
        visit(session, "session")
    return reasons


def command(*args, **kwargs):
    subprocess.run(args, check=True, **kwargs)


def profile_path(value):
    path = Path(value)
    return path if path.suffix or path.is_file() else PROFILES / (value + ".toml")


def save(path, profile):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(
        "".join(
            f"{k} = {json.dumps(profile[k])}\n" for k in ("kernel", "session", "ports")
        )
    )


def configure(win, ports, profile, destination):
    curses.curs_set(0)
    index = 0
    query = ""
    message = ""
    kernels = ["current"] + sorted(
        p.stem for p in Path("configs").glob("*.toml") if "kernel" in load(p)
    )
    profiles = sorted(PROFILES.glob("*.toml"))
    if destination.exists() and destination not in profiles:
        profiles.append(destination)
    preset = -1
    while True:
        win.erase()
        height, width = win.getmaxyx()

        def line(row, text, attr=0):
            if 0 <= row < height - 1 and width > 3:
                win.addnstr(row, 1, text, width - 3, attr)

        selected = set(profile["ports"])
        reasons = resolve(ports, selected, profile["session"])
        keys = sorted(
            (
                k
                for k, p in ports.items()
                if query.lower() in (k + " " + p["name"] + " " + p["category"]).lower()
            ),
            key=lambda k: (ports[k]["category"], k),
        )
        index = min(max(index, 0), max(0, len(keys) - 1))
        line(0, "SaeOS  /  Live image builder", curses.A_BOLD)
        line(
            2,
            f"Kernel  {profile['kernel']}    Session  {profile['session']}    Ports  {len(reasons)}",
        )
        line(3, "Search  " + (query or "all ports"))
        rows = max(1, height - 10)
        start = max(0, index - rows + 1)
        for i in range(start, min(len(keys), start + rows)):
            key = keys[i]
            mark = "x" if key in selected else "+" if key in reasons else " "
            line(
                5 + i - start,
                f"[{mark}] {ports[key]['category']:14} {ports[key]['name']}",
                curses.A_REVERSE if i == index else 0,
            )
        if keys:
            line(
                height - 5,
                keys[index] + "   " + ", ".join(reasons.get(keys[index], ["optional"])),
            )
        line(
            height - 4,
            message or "[x] selected    [+] required    Space toggles selection",
        )
        line(height - 3, "/ search   K kernel   D session   L load   S save")
        line(height - 2, "B build ISO   Q quit", curses.A_BOLD)
        ch = win.getch()
        if 65 <= ch <= 90:
            ch += 32
        message = ""
        if ch in (ord("q"), 27):
            return False
        if ch == ord("b"):
            return True
        if ch == curses.KEY_UP:
            index -= 1
        if ch in (curses.KEY_DOWN, ord("j")):
            index += 1
        if ch == ord(" ") and keys:
            selected.symmetric_difference_update({keys[index]})
            profile["ports"] = sorted(selected)
        if ch in (ord("d"), ord("k")):
            field, choices = (
                ("session", SESSIONS) if ch == ord("d") else ("kernel", kernels)
            )
            profile[field] = choices[(choices.index(profile[field]) + 1) % len(choices)]
        if ch == ord("s"):
            save(destination, profile)
            message = f"Saved {destination}"
            if destination not in profiles:
                profiles.append(destination)
        if ch == ord("l") and profiles:
            preset = (preset + 1) % len(profiles)
            profile.update(load(profiles[preset]))
            message = "Loaded " + profiles[preset].name
        if ch == ord("/") and height > 5 and width > 15:
            win.move(3, 9)
            win.clrtoeol()
            curses.echo()
            curses.curs_set(1)
            try:
                query = win.getstr(3, 9, min(width - 12, 64)).decode(errors="replace")
            finally:
                curses.noecho()
                curses.curs_set(0)
            index = 0


class Payload:
    def __init__(self):
        self.files = {}
        self.libraries = []
        self.programs = set()
        self.replace_base = set()

    def add(self, source, target, mode=None):
        src = Path(source).resolve(strict=True)
        if (
            not target.startswith("/")
            or ".." in Path(target).parts
            or str(Path(target)) != target
        ):
            raise ValueError(f"invalid destination {target}")
        if src.is_dir():
            for child in sorted(src.rglob("*")):
                if child.is_file():
                    self.add(child, target + "/" + str(child.relative_to(src)))
            return
        if mode is None:
            mode = 0o755 if src.stat().st_mode & 0o111 else 0o644
        if target in self.files:
            prev, old_mode = self.files[target]
            if mode != old_mode or not filecmp.cmp(src, prev, shallow=False):
                raise ValueError(f"conflict at {target}: {prev} and {src}")
            return
        self.files[target] = (src, mode)

    def port(self, port):
        self.libraries.extend(Path(x) for x in port.get("libraries", []))
        for name in port.get("programs", []):
            target = "/usr/bin/" + name
            self.add(Path(port["prefix"]) / "bin" / name, target, 0o755)
            self.programs.add(target)
        self.replace_base.update(
            "/bin/" + name for name in port.get("replace_base", [])
        )
        for source, target, *modes in port.get("files", []):
            matches = sorted(Path(".").glob(source))
            if not matches:
                raise ValueError(f"missing resource {source}")
            for src in matches:
                self.add(
                    src, target + src.name if target.endswith("/") else target, *modes
                )
        if "notices" in port:
            for path in sorted(Path(port["notices"]).glob("*/*")):
                if path.name.startswith(("COPYING", "LICENSE")) and path.is_file():
                    self.add(
                        path,
                        f"/usr/share/licenses/{path.parent.name}/{path.name}",
                        0o644,
                    )
        for manifest in port.get("manifests", []):
            for item in load(manifest)["file"]:
                if not item["target"].startswith("/bin/"):
                    self.add(
                        Path(manifest).parent / item["source"],
                        item["target"],
                        item["mode"],
                    )

    def dependencies(self):
        pending = list(self.files)
        while pending:
            target = pending.pop()
            src, mode = self.files[target]
            with src.open("rb") as f:
                if f.read(4) != b"\x7fELF":
                    continue
            info = subprocess.check_output(
                ["readelf", "-W", "-l", "-d", src],
                text=True,
                env=dict(os.environ, LC_ALL="C"),
            )
            for loader in re.findall(r"Requesting program interpreter: (.*?)\]", info):
                if loader not in self.files:
                    raise ValueError(f"{target} needs {loader}")
            for lib in re.findall(r"\(NEEDED\).*?\[(.*?)\]", info):
                if Path(lib).name != lib:
                    raise ValueError(f"invalid dependency {lib}")
                dest = "/usr/lib/" + lib
                if dest in self.files or "/lib/" + lib in self.files:
                    continue
                source = next(
                    (d / lib for d in self.libraries if (d / lib).is_file()), None
                )
                if source is None:
                    raise ValueError(f"{target} needs missing {lib}")
                self.add(source, dest, 0o755)
                pending.append(dest)

    def stage(self, work, profile):
        root = work / "root"
        root.mkdir()
        base = load("initramfs.toml")
        entries = ['[[directory]]\ntarget="/tmp"\nmode=0o1777\n']
        for tree in base["tree"]:
            entries.append(
                f'[[tree]]\nsource={json.dumps(str(Path(tree["source"]).resolve()))}\ntarget="/"\n'
            )
        for d in base["directory"]:
            entries.append(
                f'[[directory]]\ntarget="{d["target"]}"\nmode={d["mode"]}\nuid={d["uid"]}\ngid={d["gid"]}\n'
            )
        for item in base["file"]:
            if not item.get("test") and item["target"] not in self.replace_base:
                self.add(item["source"], item["target"], item["mode"])
        if "wayland" in profile["resolved"]:
            for path in ["/run", "/run/user"]:
                entries.append(f'[[directory]]\ntarget="{path}"\nmode=0o755\n')
            for name, value in [("desktop", "1"), ("live-session", profile["session"])]:
                (work / name).write_text(value + "\n")
                self.add(work / name, "/etc/saeos/" + name, 0o644)
        absent = self.replace_base - self.files.keys()
        if absent:
            raise ValueError(f"missing base replacements {sorted(absent)}")
        self.dependencies()
        for target, (src, mode) in sorted(self.files.items()):
            if target.startswith(("/etc/", "/lib/firmware/")):
                entries.append(
                    f"[[file]]\nsource={json.dumps(str(src))}\ntarget={json.dumps(target)}\nmode={mode}\n"
                )
                if target.startswith("/etc/"):
                    continue
            dest = root / target[1:]
            dest.parent.mkdir(parents=True, exist_ok=True)
            if (
                target in self.programs
                or target.startswith("/usr/lib/")
                and ".so." in dest.name
            ):
                command("llvm-strip", "-o", dest, src)
            else:
                shutil.copyfile(src, dest)
            dest.chmod(mode)
        manifest = work / "early.toml"
        manifest.write_text("\n".join(entries))
        command(
            "cargo",
            "run",
            "--quiet",
            "-p",
            "mkinitramfs",
            "--",
            "build",
            manifest,
            "-o",
            work / "early.cpio",
        )
        command(
            "mksquashfs",
            root,
            work / "root.sqf",
            "-all-root",
            "-comp",
            "gzip",
            "-b",
            "128K",
            "-no-fragments",
            "-no-xattrs",
            "-no-exports",
            "-noappend",
            "-quiet",
            "-no-progress",
        )


def build(profile, ports, args):
    reasons = resolve(ports, profile["ports"], profile["session"])
    builds = list(dict.fromkeys(t for k in reasons for t in ports[k].get("build", [])))
    kernel = profile["kernel"]
    if not re.fullmatch("[A-Za-z0-9_-]+", kernel):
        raise ValueError("invalid kernel profile")
    config = ".config" if kernel == "current" else f"configs/{kernel}.toml"
    settings = subprocess.check_output(
        ["cargo", "run", "--quiet", "-p", "ratconf", "--", "--config", config, "build-settings"],
        text=True,
    ).strip()
    limits, _, features = settings.partition(" ")
    required = {"usb-storage", "live-media", "initramfs-gzip"} | {
        f for k in reasons for f in ports[k].get("features", [])
    }
    missing = required - set(features.split(","))
    if missing:
        raise ValueError(
            f"{config} lacks {', '.join(sorted(missing))}. Choose another kernel profile or use make menuconfig."
        )
    plan = dict(profile, resolved=reasons, build=builds)
    print(json.dumps(plan, indent=2), flush=True)
    if args.dry_run:
        return
    if not args.staged:
        command("make", "userspace", *builds)
        command(
            "make",
            "-C",
            "sources/kernel",
            "O=" + str(ROOT / "target"),
            "bios",
            "uefi",
            "PROFILE=dev-kernel",
            "FEATURES=" + features,
            "SAEOS_LIMITS=" + limits,
        )
    payload = Payload()
    for key in reasons:
        payload.port(ports[key])
    output = args.output.resolve()
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent, prefix=".live-") as tmp:
        work = Path(tmp)
        payload.stage(work, plan)
        argsline = os.getenv("CMDLINE", "")
        if "polaris" in reasons and "saeos.amdgpu=" not in argsline:
            argsline += " saeos.amdgpu=desktop"
        command(
            "./scripts/make-iso.sh",
            "target/x86_64-unknown-none/dev-kernel/saeos",
            "target/x86_64-unknown-uefi/dev-kernel/saeos.efi",
            work / "early.cpio",
            work / "image.iso",
            env=dict(
                os.environ, LIVE_ROOTFS=str(work / "root.sqf"), CMDLINE=argsline.strip()
            ),
        )
        plan.update(
            files=sorted(payload.files),
            squashfs_bytes=(work / "root.sqf").stat().st_size,
            early_bytes=(work / "early.cpio").stat().st_size,
        )
        (work / "image.iso").replace(output)
        output.with_suffix(".manifest.json").write_text(
            json.dumps(plan, indent=2) + "\n"
        )
        print(f"Built {output} ({output.stat().st_size/1048576:.1f} MiB)")


def main():
    os.chdir(ROOT)
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--profile", default="minimal")
    cli.add_argument("--kernel")
    cli.add_argument("--session", choices=SESSIONS)
    cli.add_argument("--include", nargs="+", default=[])
    cli.add_argument("--output", type=Path, default=Path("target/saeos.iso"))
    cli.add_argument("--save", type=Path)
    cli.add_argument("--tui", action="store_true")
    cli.add_argument("--dry-run", action="store_true")
    cli.add_argument(
        "--staged",
        action="store_true",
        help="reuse already built kernels and port artifacts",
    )
    cli.add_argument("--make", action="store_true", help=argparse.SUPPRESS)
    args = cli.parse_args()
    if args.make:
        args.profile = os.getenv("ISO_PROFILE") or os.getenv("PROFILE") or args.profile
        args.output = Path(os.getenv("OUTPUT") or os.getenv("ISO_IMAGE") or args.output)
        args.include = os.getenv("INCLUDE", "").replace(",", " ").split()
        args.kernel = os.getenv("KERNEL_PROFILE") or None
        args.session = os.getenv("SESSION") or None
        args.dry_run = os.getenv("DRY_RUN", "").lower() in ("1", "yes", "y", "true")
        if os.getenv("SAVE"):
            args.save = Path(os.environ["SAVE"])
        # Do not forward image settings as Cargo profiles to the recipe builds.
        for key in ("PROFILE", "MAKEFLAGS", "MFLAGS", "MAKEOVERRIDES"):
            os.environ.pop(key, None)
    ports = catalogue()
    profile = load(profile_path(args.profile))
    if args.session:
        profile["session"] = args.session
    if args.kernel:
        profile["kernel"] = args.kernel
    profile["ports"] = sorted(set(profile["ports"] + args.include))
    if args.tui:
        if not sys.stdin.isatty():
            cli.error("interactive selection needs a terminal")
        if not curses.wrapper(
            configure, ports, profile, args.save or Path("target/live-profile.toml")
        ):
            return
    build(profile, ports, args)
    if args.save:
        save(args.save, profile)


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError, KeyError, subprocess.CalledProcessError) as e:
        sys.exit(f"mkiso: {e}")
