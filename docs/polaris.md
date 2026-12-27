# Polaris hardware lab

Use a Linux reference VM to prove that the GPU works before and after each
SaeOS test. SaeOS can enumerate the PCI functions without a native graphics
driver. Firmware packaging prepares files for a future loader. It does not
upload microcode or enable acceleration.

## Build the optional firmware image

Run these commands from the distribution root. The default image stays
firmware-free.

```sh
make polaris-firmware
make polaris-iso FIRMWARE_OFFLINE=1
make initramfs
python3 scripts/test_polaris.py
```

The first command caches the pinned files in `target/polaris/`. The offline
flag forbids firmware downloads. A missing or mismatched file fails the
build. Move the affected cache file aside and fetch again. The test checks
the contents of both archives against [the inventory](../configs/polaris10.json).
The output is `target/polaris/saeos.iso`. Nix users can build the same
profile with `nix build .#polaris-iso`. Check the reported EFI partition
size against the [optical boot limit](build.md) before deploying.

The profile includes the Polaris10 family variants listed in the pinned
[linux-firmware manifest](https://kernel.googlesource.com/pub/scm/linux/kernel/git/firmware/linux-firmware.git/+/5e8604bf711921f55a8cfe25c2b9c44ede2c0d83/WHENCE).
The files under `/lib/firmware/amdgpu` retain
[AMD's binary redistribution terms](https://kernel.googlesource.com/pub/scm/linux/kernel/git/firmware/linux-firmware.git/+/5e8604bf711921f55a8cfe25c2b9c44ede2c0d83/LICENSE.amdgpu).
Keep the supplied `/usr/share/licenses/amdgpu/LICENSE.amdgpu` with the
firmware when redistributing. The inventory includes alternatives. A
future loader must select the right files for each card.

## Configure the two guests

Use Q35 with OVMF, Secure Boot off, and a serial socket on COM1. Keep
host graphics on the iGPU. Check IOMMU isolation before assigning devices.
On the test board, the RX 570 and its HDMI audio function shared a group
with their upstream bridge. Leave that bridge with the host.

1. Boot Debian 13 without passthrough. Install firmware-amd-graphics from
   non-free-firmware, Mesa and the QEMU guest agent. Shut down cleanly.
2. Prepare a dedicated diskless SaeOS guest with an ide2 optical drive,
   an EFI variables disk and no network interface. Boot the base ISO.
3. Configure both AMD functions as one PCIe assignment on each stopped VM.
   Only one guest may run with the device. Disable automatic starts.
4. Boot Debian. Check the amdgpu binding, initialized DRM device and a
   hardware render test. A PCI listing alone cannot prove execution.
   Run `python3 scripts/polaris-render.py` inside the reference VM with
   render-node access, libegl1, libgles2 and libgl1-mesa-dri installed.

## Deploy and capture

The helper uses an existing SSH host alias with a verified host key,
Proxmox's default local ISO directory, qm and socat. Keep connection
details in an untracked environment file. These names and IDs are examples.

```sh
export LAB_HOST=pve-lab LAB_VM=101 LAB_NAME=polaris-dev LAB_PEER=100
export LAB_EXPECT='1002:67df 1002:aaf0'
make lab-status
make lab-run LAB_FIRMWARE=polaris10
make lab-serial
make lab-stop
```

Set `LAB_SSH_CONFIG` for a custom SSH config. Omit `LAB_EXPECT` for a
control boot without the card. Omit `LAB_FIRMWARE` for the base ISO.
Use `make lab-build` to build locally or `make lab-deploy` to build and
attach the image without starting. Each distinct ISO stays on the host
under its SHA-256 name. Check free space before repeated deployments.

Start with both guests stopped. The helper checks the development VM name,
disk layout and serial socket. It checks the designated peer before a
passthrough deployment. Keep other operators and VMs off the card during
testing. The helper does not reserve hardware against concurrent starts.

The run target boots the image, waits for the SaeOS shell, runs
`lspci -kv` and saves output under `target/lab/`. Serial capture expects
the default first-boot shell. On failure inspect the log and VM state.
The stop target cuts power to the diskless test guest and discards its
RAM. Always shut down the Linux reference guest cleanly.

## Reference observations

On an ASRock RX 570 (1002:67df, subsystem 1849:5031, revision ef),
SaeOS reported a 256 MiB BAR0, 2 MiB BAR2, 256-byte I/O BAR4 and
256 KiB BAR5. Discover guest addresses at runtime. The graphics function
had no driver. HDA probed the audio function (1002:aaf0), found no
analog output and left it unbound. Both IDs appeared on all five boots.
The reference guest passed all ten restarts and five return render tests.

The host advertised only bus reset. Proxmox reported a failed individual
reset before startup. Check the later VFIO reset log and actual rendering
before judging the handoff. To reproduce the test, read back a magenta
pixel from a headless GLES surface using RadeonSI on Polaris10. Reject
software renderers. Repeat after ten full Linux shutdown/start cycles
and after each of five Linux to SaeOS to Linux transfers.

If initialization stalls, stop the series. Save host and guest logs,
check the VM holding the device, and release it before retrying. Restore
the control configuration while stopped if needed. Leave host power
cycling to the operator.

## Stage 1 discovery

The kernel option `kernel.drivers.amdgpu` defaults to false. Enable AMD
Polaris discovery in `make menuconfig`, then pass `saeos.amdgpu=probe` at
boot. For a one-off lab boot without changing the saved configuration,
set the lab variables above and run the following from the distribution
root with both guests stopped.

```sh
make lab-run LAB_FIRMWARE=polaris10 CMDLINE=saeos.amdgpu=probe \
    FEATURES="$(cargo run --quiet -p ratconf -- features),amdgpu"
```

Only the tested VGA endpoint profile is supported (1002:67df revision
ef, type 0, with the BAR layout above). The driver reads the subsystem
IDs from PCI configuration space. It checks both Polaris10 SDMA files
before returning success. The tested files have 52-byte version 1.1
headers, IP 3.1, firmware version 58 and a 12,436-byte payload at
offset 256. The parser uses the field layout in AMD's
[amdgpu_ucode.h](https://codebrowser.dev/linux/linux/drivers/gpu/drm/amd/amdgpu/amdgpu_ucode.h.html).
It checks structure and bounds. The distribution verifies file hashes
during packaging.

| Case | Expected graphics function in lspci -kv |
| --- | --- |
| Feature off, or parameter absent | (no driver) |
| Missing SDMA file | (no driver), with a missing file diagnostic |
| Truncated SDMA file | (no driver), with a header diagnostic |
| Both valid | (driver found: amdgpu) |

For the missing case, boot the base ISO with the feature and parameter.
For truncation tests, use a separate test archive with a synthetic short
file at /lib/firmware/amdgpu/polaris10_sdma.bin. Leave the verified cache
intact. Save serial output for each case and stop the diskless guest
before changing the ISO. Check the final ownership in lspci. The earlier
PCI arrow only says a probe started.

A successful probe reserves the graphics function and retains both
images for this boot. The audio function remains independent. Disable the
probe before using guest VFIO on that group. The driver does not map GPU
registers, upload firmware, enable DMA or provide graphics acceleration.

## Firmware service tests

```sh
make firmware-test KVM=false
cargo test -p host-tests firmware
cargo miri test -p host-tests firmware
(cd target && kani ../sources/kernel/src/drivers/gpu/amdgpu/firmware.rs)
```

The boot test uses a synthetic initramfs file. Both BIOS and UEFI must
report the early read, cancellation and deferred callback before QEMU
exits. Kani checks the payload range arithmetic. The host tests exercise
cache sharing, pin budgets, provider fallback, header rejection and PCI
resource checks.
