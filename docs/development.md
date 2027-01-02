# Developing SaeOS

## Checks and development commands

```sh
make check         # Check BIOS and UEFI kernel builds
make fmt-check     # Check formatting
make clippy        # Run Clippy with warnings denied
make test          # All tests below plus the fault tests, on BIOS and UEFI
make iommu-test    # Intel VT-d and AMD-Vi DMA remapping & fault tests on Q35 (BIOS and UEFI)
make user-test     # Ring-3 tests: a test program runs as init (PID 1)
make ssh-test      # Stock OpenSSH against provisioned BIOS and UEFI guests
make sound-test    # Play tones on AC'97 and HD Audio cards and check QEMU's recording
make net-test      # BIOS and UEFI IPv4, DHCP, and ping timeout checks
make net-peer-test # Also verify hostname ping against a private DNS fixture
make rng-test KVM=false # Check CPU entropy, VirtIO entropy, and no entropy
make fb-test       # Draw on /dev/fb0 and check QEMU screendumps, pixel for pixel
make badapple-test # Play a short test clip and check its last frame and its sound
make host-test     # Host tests (tools/host-tests): kernel and userspace code built for the host
make miri          # The same host tests under Miri (undefined-behaviour checks)
make mm-stress     # Boot with MM self-tests and stress runs (also mm-stress-uefi)
make mm-guard-test # Overflow a kernel stack on purpose and check it is reported
make asm           # Emit BIOS and UEFI assembly
make userspace     # Build user programs for userspace/x86_64-unknown-saeos.json
make initramfs     # Build target/initramfs.cpio from initramfs.toml
make clean         # Remove Cargo build artifacts
```

See [formal verification](sources/kernel/verification/README.md) for the Kani, Verus, and Lean checks.

The SSH suite repeats three 128 KiB transfers in both directions with OpenSSH's
64 KiB rekey limit, checking that every transfer completes a rekey. This covers
the relay disconnect caused by rejecting exchanges less than 50 ms apart:
queued channel data can legitimately trigger another exchange immediately.
The host test `ssh_back_to_back_rekeys_do_not_disconnect_or_change_session_id`
exercises the production broker exchange with a frozen clock, including overlap
and identity-change rejection and preservation of the original session ID.

Disabled-listener checks repeat across three fresh guests. QEMU's forwarding
socket accepts locally before the guest TCP handshake; cold ARP resolution can
delay the guest-bound SYN until retransmission (observed at about 6.5 seconds).
The absence probe retries fresh connections within eight seconds and requires
EOF, reset, or refusal. Silence never passes, and any received byte fails the
check, including a fragmented SSH banner. `scripts/test_ssh_probe.py` tests these
cases with a deterministic clock and runs under both `host-test` and `ssh-test`.

## Debugging

Panics and CPU exceptions print a backtrace. Resolve it to functions and
source lines with:

```sh
make symbolize LOG=crash.log   # or: scripts/symbolize.sh crash.log
```

Attach GDB by starting QEMU halted in one terminal and the debugger in
another:

```sh
make debug BOOT=bios     # BIOS kernel, waits for GDB on :1234
make gdb BOOT=bios       # source-level: breaks at kernel_main_bios
```

`make debug` / `make gdb` work the same way at the assembly level
(the UEFI build's debug info is PDB, which GDB cannot read); `ksym [addr]`
in that session resolves addresses to source.

Kernel code logs with `kerror!`, `kwarn!`, `kinfo!`, `kdebug!` and `ktrace!`,
which work in any context, including interrupts and under the scheduler lock.
`println!` is for talking to a person at the console and is not logged. Read
the log with [`dmesg`](usage.md#kernel-log). Debug messages are only stored
after `dmesg -n 8` or booting with `CMDLINE="loglevel=debug"`. Use `loglevel
trace` in the kernel shell or `CMDLINE="loglevel=trace"` to include frequent
events such as scheduler timer sleeps.

## Project layout

The kernel is written in Rust and owns the platform, memory, and driver layers
it runs on.

```text
sources/kernel/             The SaeOS kernel
sources/kernel/src/arch/    x86_64 boot and CPU-specific code
sources/kernel/src/boot/    BIOS/UEFI boot information
sources/kernel/src/mm/      Physical memory, paging, and heap code
sources/kernel/src/drivers/ Console and hardware drivers
sources/kernel/src/time/    Timer implementations
sources/ratconf/      Configuration tool
sources/mkinitramfs/  Initramfs (cpio) builder
userspace/          User programs and libsaeos, their C library in Rust (/bin)
scripts/            QEMU runner scripts
configs/            Example configuration files
```

## Contributing

Issues, ideas, experiments, documentation improvements, and code contributions
are welcome. Since the project is still evolving, it is a good idea to open an
issue or discussion before starting a large subsystem.

Some useful areas include:

- fixing boot or QEMU issues
- improving hardware and bootloader support
- writing tests and memory-manager self-tests
- documenting kernel internals
- working on any item in the [roadmap](status.md#roadmap)

Please keep changes focused and run `make check`, `make fmt-check`, and
`make clippy` before submitting a patch when possible.

### Sending patches by email

Patches for every SaeOS repository go to one mailing list,
[saeos-devel@googlegroups.com](https://groups.google.com/g/saeos-devel). You
do not need a GitHub account or a fork, and you do not have to join the list.
Pull requests are welcome too.

Work in the repository you change: `sources/kernel` for the kernel, the top
directory for the distribution. Make one commit for each logical change,
[sign it off](#signing-off) and make sure that it builds. Then name the
repository in the subject, check the commits for common mistakes and send them:

```sh
cd sources/kernel
git config sendemail.to saeos-devel@googlegroups.com
git config format.subjectPrefix "PATCH kernel"
git config format.from true
git config format.forceInBodyFrom true
../../scripts/checkpatch.pl -g origin/main..
git send-email origin/main                            # one commit
git send-email --cover-letter --annotate origin/main  # a series
```

[git-send-email.io](https://git-send-email.io) explains how to set up
`git send-email` with your mail provider.

- The list may replace your address in the header. The two `format` settings for
  `From` repeat it in the message, so that the commit keeps the right author.
- Send plain text, with the patch in the message and not as an attachment.
- [MAINTAINERS](../MAINTAINERS) lists who looks after each file.
  `scripts/get_maintainer.pl PATCH` finds them for a patch. Send them a copy
  with `--cc`. Run it with `--self-test` after you move files or edit the list.
- Reply to all when you answer a review, and quote below the text you reply to.
- Send a new version as a whole series, with `-v2`, and say in the cover letter
  what changed.
- A first message may wait for approval before it appears on the list.

### Signing off

Every patch and every commit of a pull request must end with a line like this,
with your own name and address:

```text
Signed-off-by: Your Name <you@example.com>
```

It states that you wrote the change or have the right to submit it under the
license of the project, as the
[Developer Certificate of Origin](https://developercertificate.org) says in
full. `git commit -s` adds the line. For a series that has none yet, use
`git rebase --signoff origin/main`. `checkpatch.pl` reports patches that their
author has not signed off.

### Changes to several repositories

A change to several repositories needs one series for each of them. Say in
each cover letter which other series belong to it and in which order they
apply. Leave out changes to the commits in `manifest.sexp` and `manifest.lock`:
the maintainer updates them once the patches are merged.

To apply patches from the list, save the messages in one mbox file and run
`git am FILE`.

## License metadata and authors

New first-party files in the paths listed in [REUSE.toml](../REUSE.toml)
inherit the project's SPDX license and copyright metadata. Preserve upstream
notices when importing code or assets and record their metadata explicitly.
Run `reuse lint --lines` to check coverage locally.

Run `make authors` after a new author appears in Git history and include any
change to [AUTHORS](../AUTHORS) in your patches. The list uses non-merge
commit authors alongside preserved historical credits. CI checks both REUSE metadata and AUTHORS.
