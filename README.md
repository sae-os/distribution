# SaeOS

SaeOS is a small, experimental x86_64 operating system written in Rust. It boots
on BIOS and UEFI and runs in QEMU. The project explores the whole stack, from
boot and memory management to scheduling, userspace, and filesystems.

## Quick start

With Nix, boot SaeOS in QEMU from the repository root:

```sh
nix run           # UEFI
nix run .#bios    # BIOS
```

Both create a persistent `target/disk.img` in the launch directory.
Use `DISK=none nix run` to skip disk creation.

A normal boot opens an interactive shell. Run `help` to see the available commands.

For the opt-in software-rendered desktop, see [Sway and foot](docs/sway.md).

## Work on SaeOS

Install [MESS](https://github.com/sae-os/mess) and Git. From a new directory run

```sh
mess init https://github.com/sae-os/distribution.git saeos
cd saeos
mess sync
make defconfig
make run
```

See [build dependencies](docs/build.md). Use Git inside the changed projects
under `sources/`. Test related edits together from this root. Open a pull
request in each changed project. Maintainers update the distribution pins
after those changes merge. Use `mess validate --locked` and `mess status`
to inspect the workspace.

## Build just the kernel

From the distribution directory after `mess init`, fetch the kernel, ELF,
crypto and ABI repositories and enter the Linux kernel development shell.

```sh
mess sync --profile kernel
nix develop .#kernel
make defconfig
make bios uefi
make kernel-check
```

The [kernel build guide](docs/build.md#kernel-only-builds) lists the output
paths and native prerequisites. Run `mess sync` to fill in the rest of the
workspace before building a full image. The `libc` and `userspace` profiles
remain available for source checkouts.

## Documentation

See the [documentation index](docs/README.md) for build and configuration
instructions, usage, development, and the roadmap.

## License

SaeOS is free software released under the [GNU Affero General Public License
version 3 only](LICENSE) (`AGPL-3.0-only`). See [REUSE.toml](REUSE.toml) for
file-level licensing, [AUTHORS](AUTHORS) for authorship, and
[MAINTAINERS](MAINTAINERS) for project maintenance.
