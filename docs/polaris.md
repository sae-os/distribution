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
probe before using guest VFIO on that group. In Stage 1 mode the driver
leaves GPU registers unmapped. Neither mode provides graphics acceleration.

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

## Stage 2 read-only discovery

Enable the same kernel feature as Stage 1. Use `saeos.amdgpu=discover`
for a single register snapshot during PCI probe. The default stays off.
The `probe` mode still stops after PCI and firmware checks. Neither mode
uploads firmware, enables bus mastering, programs a ring or sets a mode.

With the lab environment above, run one case at a time. After each boot,
use the serial log path printed by the helper and stop the diskless guest
before the next case.

```sh
features="$(cargo run --quiet -p ratconf -- features),amdgpu"
make lab-run LAB_FIRMWARE=polaris10 FEATURES="$features" \
    CMDLINE='loglevel=info saeos.amdgpu=discover'
make lab-stop
# Set capture to the path printed after "Serial log".
python3 scripts/polaris-check.py discover "$capture"
```

The checker expects 8192 MiB by default.
Compare it with Linux's `mem_info_vram_total` in bytes divided by 1048576.
Use `--mib 4096` only when the reference device reports that size.

| Checker case | Boot parameter | Image | Expected outcome |
|---|---|---|---|
| discover | saeos.amdgpu=discover | Polaris | Capacity, block reports and graphics ownership |
| probe | saeos.amdgpu=probe | Polaris | Graphics ownership without register reports |
| missing | saeos.amdgpu=discover | Base | Firmware error before MMIO, graphics unclaimed |

For the base case set `LAB_FIRMWARE=` explicitly. The checker uses the
final PCI listing and checks the audio function separately. An optional
field may print `?`. A missing report line is a capture or driver error.
A zero busy bit only describes the instant sampled. It cannot confirm that
a block is present, powered or ready for work.

### Mapping and ownership

The driver rechecks the live PCI ID, class, revision, BAR5 and memory
decode after validating both firmware files. It requires D0 when a PCI
power capability is exposed. It never changes the power state. If
the firmware left memory decoding off, as it can for a card that is not its
display, the probe turns it on and opens the PCI bridges above the card. The
Polaris10 identification comes from the supported PCI profile. The fuse
revision is a separate observation.

One boot-time aperture can be protected before process roots exist.
The kernel checks for other translations and maps the 256 KiB BAR
as 64 supervisor-only, uncacheable, read-only, non-executable pages.
The boot CPU and secondary CPUs enable CR0.WP. Permission changes include
a synchronous TLB flush. Kernel remaps and user aliases are refused for
the life of the guard. On failure the guard restores previous translations
or removes new leaves. A split huge page can remain split.

Only a valid capacity of 4096 or 8192 MiB permits ownership. An all-ones
read, a short BAR or an unexpected capacity fails that core check. For
optional fields, the driver treats all ones or an unknown encoding as
unavailable. A hardware hang or machine check cannot be handled like an
invalid returned value. Stop the experiment if the guest stalls.

### Register inventory

Each index below counts 32-bit words from the live BAR5 base. The reader
checks that all four bytes fit before one aligned volatile read. Use
`index * 4` for a byte offset. The 19 reads happen in sequence. State can change between them.
Only CONFIG_MEMSIZE is required.

| Block | DWORD indices in hex | Observation and access rule |
|---|---|---|
| BIF | 150a, fc3 | CONFIG_MEMSIZE in MiB, PCIE_EFUSE4 revision bits 31-28 only |
| GMC | 801, 9d8 | MC_SHARED_CHMAP channel code and MC_ARB_RAMCFG channel width. Multiply to obtain bus width |
| SRBM | 394, 393, 395 | STATUS, STATUS2 and STATUS3. Sample once and reuse for memory, interrupt, power and media fields |
| GFX and GRBM | 2004, 2002 | GUI activity and RLC busy from global status. No shader selection |
| Command processor | 21a0 | CP_STAT busy bit. No queue or ring access |
| SDMA 0 and 1 | 340d, 360d | STATUS_REG idle bit per engine. No pointer updates |
| IH | e30 | IH_RB_CNTL enable bit. Read busy from SRBM. Never acknowledge interrupts |
| DCE | 1b9c, 1d9c, 1f9c, 419c, 439c, 459c | CRTC master enable per pipe. No display programming |
| UVD and VCE | shared 394, 393 | UVD and two VCE busy bits. Avoid local media registers and instance selection |
| SMU | shared 394 | Pending request bit only. The indirect SMC path needs index writes |

The table follows the Polaris10 hardware blocks in
[Linux v6.12 vi.c](https://github.com/torvalds/linux/blob/v6.12/drivers/gpu/drm/amd/amdgpu/vi.c#L2135-L2156).
The version numbers in that list describe the family. SaeOS does not
query an IP discovery table. The driver avoids ROM access, indexed
GRBM windows, write-to-clear status, interrupt queues, HDP flush commands,
power transitions and debug ports. The PCI audio function remains
independent. The Linux virtual display and APU-only blocks do not
describe extra physical RX 570 engines.

Register names and bit layouts can be checked in the AMD
[ASIC tables](https://github.com/torvalds/linux/tree/v6.12/drivers/gpu/drm/amd/include/asic_reg).
Use the matching `_d.h` and `_sh_mask.h` files for BIF 5.0, GMC 8.1,
OSS 3.0, GFX 8.0 and DCE 11.0. The register table versions and the
marketing or IP versions can differ. For the interpretation, see the
[VRAM calculation](https://github.com/torvalds/linux/blob/v6.12/drivers/gpu/drm/amd/amdgpu/gmc_v8_0.c#L506-L560),
[direct status registers](https://github.com/torvalds/linux/blob/v6.12/drivers/gpu/drm/amd/amdgpu/vi.c#L660-L690),
[interrupt controller](https://github.com/torvalds/linux/blob/v6.12/drivers/gpu/drm/amd/amdgpu/tonga_ih.c)
and [display pipe count](https://github.com/torvalds/linux/blob/v6.12/drivers/gpu/drm/amd/amdgpu/dce_v11_0.c#L489-L529).
The Linux driver also has cached and indexed paths. A name appearing
in its query list alone does not justify reading it during early boot.

### Observed on the ASRock RX 570

Five Linux to SaeOS to Linux handoffs with this card returned 8192 MiB
and a 256-bit bus on every discovery boot. Linux reported 8589934592
bytes. The fuse revision was 1 and the PCI revision was ef. Both SDMA
idle bits were set. The six CRTC master enables and the interrupt ring
enable were clear. Treat these as observations on this board, not
required defaults for other cards.

Proxmox warned about individual PCI reset on each return. The Linux
reference guest still passed the RadeonSI pixel check after every
handoff. This verifies the tested return path only. It does not establish
support for a function-level reset.

### Reproduce the checks

```sh
cargo test -p host-tests
cargo miri test -p host-tests -- amdgpu polaris mmio_pages
(cd sources/kernel && cargo kani -p kani-mapping --harness mmio_span_is_minimal_and_bounded)
make smp-test KVM=false
make initramfs polaris-initramfs
python3 scripts/test_polaris.py
```

Kani checks range arithmetic. The simulated reads check the exact offset
set and error handling. The QEMU boot test uses disposable write-back RAM
to exercise a real supervisor write fault, rollback and alias rejection.
Never test write protection by storing to the physical GPU. For handoff
testing, start with a successful Linux render, then repeat the discovery
boot and Linux render five times. Check both guests are stopped between
assignments and retain each serial log and renderer result.

## Stage 3 VBIOS and ASIC_Init POST

Stage 3 adds two boot modes under the same `amdgpu` kernel feature while
leaving `probe` (Stage 1) and `discover` (Stage 2) unchanged:

- `saeos.amdgpu=vbios`: read-only VBIOS acquisition and AtomBIOS table
  inspection on top of Stage 2 discovery, using `ReadOnlyMmio` only.
- `saeos.amdgpu=post`: VBIOS acquisition, AtomBIOS VM construction,
  Polaris10 BACO reset (with PCI CONFIG fallback), live AtomBIOS
  `ASIC_Init` execution under `ReadWriteMmio`, and post-POST verification
  under `ReadOnlyMmio`.

Neither mode uploads microcode, enables PCI bus mastering, allocates
VRAM/GART buffers, programs DMA rings, or brings up display outputs.

```sh
features="$(cargo run --quiet -p ratconf -- features),amdgpu"
make lab-run LAB_FIRMWARE=polaris10 FEATURES="$features" \
    CMDLINE='loglevel=info saeos.amdgpu=post'
make lab-stop
# Set capture to the path printed after "Serial log".
python3 scripts/polaris-check.py post "$capture"
```

| Checker case | Boot parameter | Image | Expected outcome |
|---|---|---|---|
| vbios | saeos.amdgpu=vbios | Polaris | Stage 2 reports plus VBIOS source and AtomBIOS tables (no writes) |
| post | saeos.amdgpu=post | Polaris | VBIOS, reset, live ASIC_Init POST (`BIOS_SCRATCH_7=0x200`, `bm=0`), and Stage 2 reports |

### VBIOS acquisition and AtomBIOS parsing

VBIOS acquisition follows Linux `amdgpu_get_bios()` ordering adapted for
early boot:

1. ACPI `VFCT` table (`acpi::find_boot_table(*b"VFCT")`), matching the
   live PCI vendor, device, and bus/device/function identity.
2. BAR0 VRAM shadow when `BIOS_SCRATCH_7` reports `ATOM_S7_ASIC_INIT_COMPLETE`
   (`0x200`).
3. PCI Expansion ROM BAR (`0x30`), sized non-destructively and restored
   unconditionally after reading.
4. SMC ROM aperture fallback (`post` mode only, when writable MMIO is
   permitted).

Every candidate image is validated for the `0x55 0xaa` ROM signature,
512-byte declared length, zero byte checksum, `PCIR` vendor/device match,
and `ATOM` header signature before parsing.

The pure-Rust, unaligned-safe AtomBIOS parser requires the core header,
`MasterCommandTable`, `MasterDataTable`, `FirmwareInfo` v2.2, and
`VRAM_Info` v2.2. Optional tables (`Object_Header`, `PowerPlayInfo`,
`VRAM_UsageByFirmware`, `GFX_Info`) and `IndirectIOAccess` (IIO) methods
degrade gracefully when absent.

### BACO reset and live ASIC_Init execution

Before requesting writable MMIO in `post` mode, the driver acquires and
validates the VBIOS and constructs the AtomBIOS virtual machine (all 126
opcodes plus the IIO micro-engine, with explicit ROM bounds checks, step
limits, IIO limits, and a 16-frame call-depth cap, using no `unsafe`
code).

Writable access uses `ReadWriteMmio`, a bounded early-boot uncacheable
BAR5 guard that shares the exclusive aperture tracker with `ReadOnlyMmio`
and unmaps on `Drop`. PCI bus mastering (`COMMAND_BUS_MASTER`) is checked
and cleared before reset and verified as `bm=0` after `ASIC_Init`.

On Polaris10 parts advertising BACO (`CC_BIF_BX_FUSESTRAP0` bit 1 set),
the driver runs the pure-Rust Polaris10 BACO (Bus Alive, Chip Off) reset
sequence matching Linux `polaris_baco.c` and `smu7_baco.c` using only BAR5
MMIO registers. Inside QEMU/VFIO, PCI config offset `0x7c` falls inside
read-only PCIe `DEVCAP2`, so guest writes to `0x7c` are dropped and
running `ASIC_Init` without a prior BACO reset wedges the Polaris10 SMC.
BACO resets the core and SMC cleanly, clears `BIOS_SCRATCH_7` to `0x0`,
and leaves the ASIC in cold unPOSTed state for `ASIC_Init`. Cards without
BACO fall back to the PCI CONFIG reset path.

After `ASIC_Init` completes, `ReadWriteMmio` is dropped immediately and
the driver re-maps BAR5 under `ReadOnlyMmio` to verify `CONFIG_MEMSIZE`,
`BIOS_SCRATCH_7 & 0x200 != 0`, `COMMAND_BUS_MASTER == 0`, and all 19
Stage 2 register checks before claiming the graphics function.

### Observed on the ASRock RX 570 (Stage 3)

On the ASRock RX 570 (1002:67df rev ef, subsystem 1849:5031), SaeOS
acquired a 59,904-byte VBIOS from ACPI `VFCT` (ATOM rev 1.1, part number
`113-EXT800156-L02`, version `015.050.002.001.800156`, date
`2022/03/14 22:30`, `D00033 Polaris20 XL A1 GDDR5 256Mx32 8GB
300e/400m`).

The parser reported 62/81 command tables, 21/35 data tables, 6 IIO
methods, `FirmwareInfo` v2.2 (`sclk=300000 kHz`, `mclk=400000 kHz`,
`ref=100000/100000 kHz`, `vddc=900 mV`), `VRAM_Info` v2.2 (1 SK Hynix
GDDR5 8192 MiB module, `H5GC8H24AJR`), `Object_Header` v1.3 (5
connectors/encoders/paths), `PowerPlayInfo` v7.1 (833 bytes),
`VRAM_UsageByFirmware` v1.5 (32 KiB firmware / 32 KiB driver), and
`GFX_Info` v2.3 (`ip=8.1`, 4 SE, 1 SH/SE, 9 CU/SH, 8 pipes).

Across five consecutive `saeos.amdgpu=post` to Linux RadeonSI handoff
cycles (bracketed by `probe`, `discover`, `missing`, and `vbios` runs
plus initial and final Linux reference checks):

- BACO reset cleared `BIOS_SCRATCH_7` from `0x200` to `0x0` with
  `CONFIG_MEMSIZE=0x2000`.
- Live `ASIC_Init` executed 152 command tables (max call depth 5,
  44,656 to 45,329 bytecode opcodes, 15,985 to 16,210 register reads,
  1,359 to 1,474 register writes, 42 IIO reads, 61 IIO writes, 3,914 us
  total delay across the five cycles), restoring `BIOS_SCRATCH_7=0x200`
  with `bm=0` and all Stage 2 checks passing.
- After every POST boot, the Debian 13 reference guest bound `amdgpu`,
  reported `8589934592` bytes of VRAM, and passed the headless RadeonSI
  magenta pixel check.

### Reproduce Stage 3 checks

```sh
cargo test -p host-tests
cargo miri test -p host-tests -- amdgpu polaris mmio_pages expansion_rom_bar_sizing_preserves_state
(cd sources/kernel && cargo kani -p kani-mapping)
make smp-test KVM=false
make firmware-test KVM=false
python3 scripts/test_polaris.py
```

## Stage 4A post-POST inventory

`saeos.amdgpu=inventory` performs the Stage 3 BACO reset and live ASIC_Init
on the ASRock 1849:5031 profile. These steps write hardware. Only the
additional inventory is read-only. It requires PCI power management, D0,
a matching live BAR0 and BAR5, and BACO support. There is no PCI reset
fallback in this mode. Use the dedicated VFIO pair described above.

```sh
features="$(cargo run --quiet -p ratconf -- features),amdgpu"
make lab-run LAB_FIRMWARE=polaris10 FEATURES="$features" \
    CMDLINE='loglevel=info saeos.amdgpu=inventory'
make lab-stop
# Set capture to the path printed after "Serial log".
python3 scripts/polaris-check.py inventory "$capture"
```

Read the raw MC_VM_FB_LOCATION, HDP_NONSURFACE_BASE, BIF_FB_EN and
VGA_HDP_CONTROL samples alongside the Stage 2 CRTC report. The checker
recomputes the 8 GiB GPU range and the 256 MiB visible window. Ranges
use byte units and exclusive ends. BAR0 is a CPU physical address.
Shadow and Atom reservations are offsets from VRAM start. The low
64 KiB is conservatively excluded. For VRAM_UsageByFirmware v1.5, a
nonzero KiB start separates driver storage below from firmware above.
A zero start puts driver storage at the aperture end on this profile.
In that case `fw_end=0x0` means unknown firmware placement.
The ROM itself has a zero start and no firmware storage. Firmware fills in
both when it starts the card. If it did not, for example because the display
is on the iGPU, the driver reserves the same final 64 KiB that firmware would.

The domain field reports the guest IOMMU translation state at probe.
It cannot establish that a future DMA allocation is isolated. MC and
SMU loading remain deferred and the two SDMA files are only validated.
No scratch page is selected, even when the checker passes. Review scanout,
firmware ownership and HDP coherency before introducing any VRAM writes.

### First inventory observation

The ASRock RX 570 reported CPU BAR0 at `0x7000000000`, GPU VRAM at
`[0xf400000000, 0xf600000000)` and the visible GPU window at
`[0xf400000000, 0xf410000000)`. The Atom v1.5 start was 8388576 KiB.
Driver and firmware storage occupied the final two 32 KiB ranges.
BIF_FB_EN was 3, VGA_HDP_CONTROL was 0 and all six CRTC enables were
clear. These observations alone cannot establish scratch ownership.

The guest reported no DMAR or IVRS table and used direct physical DMA
addressing. The GPU remained at `bm=0`. Require a verified translated
guest domain before any later host DMA experiment.

### Strict VT-d inventory profile

On this host the default virtual IOMMU width of 48 exceeded the VFIO
limit of 39 bits. QEMU also rejected assigning both functions in group 2
to separate guest address spaces. For this profile only, the stopped
development guest uses `machine: q35,viommu=intel,aw-bits=39` and
`hostpci0: 0000:01:00.0,pcie=1`. Keep HDMI audio bound to VFIO on the
host. Never assign it to another running guest. The reference guest still
uses both functions and must remain stopped while SaeOS runs.

Set `LAB_EXPECT='1002:67df'` for the development guest and validate with
`python3 scripts/polaris-check.py inventory --gpu-only "$capture"`.
This requires strict VT-d, a translated graphics domain and no RX 570
audio function. The default checker still requires both functions.
The first strict boot reported 39-bit addressing, queued invalidation
and interrupt remapping enabled, and BM off. This establishes domain
selection only. Validate each actual DMA mapping before enabling BM.

## Stage 4 hardware diagnostics

These are finite, destructive-to-device-state boot experiments for the
dedicated ASRock RX 570 VFIO lab. Keep the console on the separate QEMU
display. Neither a live desktop nor bare metal is qualified. Each mode
runs the previous checks and adds one experiment. No mode starts by
default. Use the strict graphics-only profile above and an image built
with the checked-in firmware hashes. Use two online vCPUs for IRQ tests.

| saeos.amdgpu | Additional work | Required evidence |
|---|---|---|
| scratch | Guard BAR5 and three BAR0 pages together | Two patterns, both neighbors unchanged, original page and VGA state restored |
| ucode | Train MC, boot SMU7, stage the firmware table in VRAM | All requested bits in UcodeLoadStatus, BM off, recovery BACO and POST |
| gart | Map the diagnostic buffers under strict guest translation | VMID0 table readback and invalidation, no bus mastering |
| ring | Enable bus mastering and submit a polled SDMA0 WRITE and FENCE | Marker, fence and read-pointer writeback |
| copy | Exercise both legs of a transfer and wrap the ring | Intermediate and host comparisons, source and guard checks |
| irq | Use Tonga IH and remapped MSI on AP 1 for the same work | 71 correlated SDMA traps, consumed vectors, MSI disabled |

For example, after the earlier gates have passed:

```sh
mode=scratch
features="$(cargo run --quiet -p ratconf -- features),amdgpu"
make lab-run LAB_FIRMWARE=polaris10 FEATURES="$features" \
    CMDLINE="loglevel=info saeos.amdgpu=$mode"
make lab-stop
# Set capture to the serial log printed by the helper.
python3 scripts/polaris-check.py "$mode" --gpu-only "$capture"
```

Keep both guests stopped between runs. For each new writing milestone
require five consecutive paired SaeOS captures and Debian reference
checks. Confirm hardware rendering and 8589934592 bytes of VRAM every
time. A failed or partial capture does not count. Stop on a fault, timeout,
missing recovery or failed reference render. Confirm quiescence before
reassigning the card. Never start the peer while the device is active.

### Ownership and teardown

The inventory reports the state before the write checks. The scratch
mode additionally verifies console separation, idle SDMA, disabled
CRTCs and a matching Atom layout. It temporarily disables VGA memory
access and uses HDP flush and invalidate readbacks. VRAM offsets below
are relative to the GPU framebuffer base.

| Region | Use |
|---|---|
| First 64 KiB | Excluded ROM shadow |
| 244 to 246 MiB | GART table, default page and intermediate copy storage |
| 248 to 250 MiB | SMU table, scratch and firmware staging |
| Page at 255 MiB and neighbors | Reversible CPU scratch diagnostic |
| Last 64 KiB of 8 GiB | Atom driver and firmware reservations |

Only the scratch test restores the page contents. Firmware and queue
modes consume private staging storage until reset. MC and SMU uploads
are restricted to the pinned firmware set. SDMA1 receives firmware but
does not submit work. The CPU uses BAR5 write-pointer updates, with no
doorbell or user queues.

VMID0 addresses at 4 GiB refer to 34 pages within a 2 MiB GART window.
The ring and source are device-readable, the destination device-writable,
and writeback is shared. The IH ring uses a separate device DMA address.
The allocator must return actual translations below the 39-bit lab limit.
Ring progress and interrupt delivery are checked independently. Shutdown
drains clients, disables the GPU mappings, checks bus mastering and PCIe
pending status, then releases buffers. A failed drain retains mappings
and halts the guest. Firmware modes finish with a second BACO and POST.

### RX 570 VFIO results

Each of scratch, ucode, gart, ring, copy and irq passed five consecutive
SaeOS-to-Debian handoffs. The reference guest reported 8589934592 bytes
and rendered the RadeonSI magenta pixel after every qualifying boot.
The individual PCI reset warning remained present. VFIO group resets and
the reference render were checked separately. The graphics-only VM used
a 39-bit Intel vIOMMU. The gart through irq test images omitted the
unrelated emulated HDA driver after a timeout before PCI GPU probe.

The protected SMU reported status 0x5fe for mask 0x47e. VMID0 used the
table at 0xf40f400000. SDMA0 returned marker 0x5ae00000, fence 1 and a
64-byte read pointer. The 4096, 8192 and 65408 byte copies matched in
both directions. The last ran after ring wrap. With interrupts enabled,
each run consumed 71 source-224 vectors on ring zero. Both IH pointers
reached 1136 bytes. The first implementation left IH_BUSY set after
masking interrupts. The final sequence checks the drain, disables the
ring, zeros both pointers, waits 1 ms and verifies idle before release.
The earlier quarantined boot is excluded from the five successful runs.

## Stage 5 GFX8 ring, interrupts, and compute

Stage 5 adds three opt-in boot modes on top of the Stage 4 strict
graphics-only VFIO profile (`machine: q35,viommu=intel,aw-bits=39`,
`hostpci0: 0000:01:00.0,pcie=1`, two online vCPUs) while keeping all
Stage 1 through Stage 4 modes intact. No mode starts by default. Neither
a live desktop nor bare metal is qualified.

| saeos.amdgpu | Additional work | Required evidence |
|---|---|---|
| gfx-ring | Enable GFX 8.0 CP (`CP_RB0`) and submit polled PM4 packets | Scratch `0xdeadbeef`, marker `0x5ae50000`, fence 2, `rptr=512`, `bm=1`, clean recovery |
| gfx-irq | Route CP EOP (`source=181`) through Tonga IH and remapped MSI on AP 1 across two `CP_RB0` wraps | 8 submissions, fence 10, `rptr=512`, 16 consumed `source=181` traps, 8 MSIs, MSI disabled |
| compute | Dispatch a live GCN4 (`gfx803`) compute shader in VRAM and across VMID0 GART with SDMA0 interop | Pass 1 VRAM (16384 words, 256 groups, `sdma=ok`), Pass 2 GART (16128 words, 252 groups, `guards=ok`), 0 mismatches, 4 traps, 2 MSIs |

Run one mode at a time with both guests stopped between runs:

```sh
mode=compute
features="$(cargo run --quiet -p ratconf -- features),amdgpu"
make lab-run LAB_FIRMWARE=polaris10 FEATURES="$features" \
    CMDLINE="loglevel=info saeos.amdgpu=$mode"
make lab-stop
# Set capture to the serial log printed by the helper.
python3 scripts/polaris-check.py "$mode" --gpu-only "$capture"
```

### Private VRAM layout and non-executable host GART

Stage 5 keeps all shader code and the `CP_RB0` PM4 ring buffer inside the
private 244 to 246 MiB VRAM window, which avoids mapping any host RAM as
GPU-executable. All host-RAM VMID0 GART PTEs remain strictly
non-executable (the `EXECUTABLE` PTE bit is never set). Offsets below are
relative to the 244 MiB (`0xf40f400000`) private region base:

| Offset | Size | Use |
|---|---|---|
| `0x00000` | 4 KiB | VMID0 GART page table |
| `0x01000` | 4 KiB | Default dummy page |
| `0x10000` | 64 KiB | Intermediate VRAM buffer A (SDMA0 and compute source) |
| `0x20000` | 64 KiB | Intermediate VRAM buffer B (compute Pass 1 destination) |
| `0x30000` | 4 KiB | `CP_RB0` PM4 ring buffer (1024 dwords, BAR5 `WPTR` updates only) |
| `0x40000` | 256 bytes | 256-byte-aligned GCN4 (`gfx803`) compute shader binary |

### GFX8 CP bring-up, EOP interrupts, and GCN4 compute

SMU7 already loads and verifies `RLC`, `CE`, `PFP`, `ME`, and `MEC`
microcode during Stage 4 firmware bring-up (`mask=0x47e`, `status=0x5fe`).
Stage 5 initializes `GRBM`, `SRBM`, `GC_USER_RB_BACKEND_DISABLE`,
`PA_SC_RASTER_CONFIG`, tiling modes, `SH_MEM_CONFIG`, and
`SH_MEM_BASES = 0x6000_6000` (so 40-bit VRAM and VMID0 GART flat
addresses with upper bits `0x0000` never collide with the LDS or scratch
apertures), unhalts `CP_ME_CNTL`, and runs `CP_RB0` with BAR5
`CP_RB0_WPTR` writes and no doorbells.

Each `CP_RB0` fence uses Linux v6.12's double `EVENT_WRITE_EOP` sequence
(`CACHE_FLUSH_AND_INV_TS_EVENT`) to flush L2 and write back the 64-bit
fence value to host writeback memory. With `CP_INT_CNTL_RING0` enabled,
each submission posts two `source=181` (`context=0`, `ring=0`) IV entries
to the Tonga IH ring, coalesced into one remapped MSI on AP 1.
`gfx-irq` submits 8 fenced batches across two full 1024-dword ring wraps
(fence 2 through 10, `rptr=512`, 16 `source=181` IVs, 8 MSIs,
`rptr=256 wptr=256`).

The `compute` mode dispatches a 26-dword hand-encoded GCN4 (`gfx803`)
compute shader (`s_load_dwordx4`, `flat_load_dword`, `v_xor_b32`,
`v_add_u32`, `flat_store_dword`, `s_endpgm`) with 64 threads per
workgroup and `COMPUTE_VMID = 0` programmed explicitly alongside
`COMPUTE_PGM_RSRC1` and `COMPUTE_PGM_RSRC2` (BACO/POST leaves
`COMPUTE_VMID` uninitialized):

1. Pass 1 (`vram`): transforms 16,384 words (64 KiB, 256 workgroups,
   seed `0x13579bdf`) from VRAM buffer A to VRAM buffer B, then uses
   SDMA0 to copy VRAM buffer B back to translated host RAM for
   word-by-word CPU verification (`sdma=ok mismatches=0`).
2. Pass 2 (`gart`): transforms 16,128 words (63 KiB, 252 workgroups,
   seed `0x2468ace1`) from VRAM buffer A directly into the translated
   host destination buffer via VMID0 GART and 39-bit Intel VT-d,
   verifying every output word plus 64-byte leading and trailing guard
   strips (`guards=ok mismatches=0`).

Teardown masks `CP_INT_CNTL_RING0`, drains and disables the Tonga IH
ring and MSI vector, halts `CP_ME_CNTL` and `CP_RB0_CNTL`, disables
VMID0 GART, verifies `pending=0 faults=0 bm=0`, releases DMA buffers,
and runs a full recovery BACO reset and AtomBIOS `ASIC_Init` POST. If
any engine fails to quiesce, DMA mappings are retained and the guest
halts rather than freeing in-flight pages.

### RX 570 VFIO results (Stage 5)

Each of `gfx-ring`, `gfx-irq`, and `compute` passed five consecutive
paired SaeOS-to-Debian RadeonSI handoffs (15 Stage 5 cycles), followed
by one Stage 4 `irq` regression cycle (16 total paired cycles) on the
ASRock RX 570 (`1002:67df` rev `ef`, subsystem `1849:5031`) under the
39-bit Intel vIOMMU graphics-only profile:

- `gfx-ring` (5/5): `scratch=0xdeadbeef`, `marker=0x5ae50000`, `fence=2`,
  `rptr=512`, `bm=1`, `GART disabled pending=0 faults=0 bm=0`, recovery
  BACO POST verified.
- `gfx-irq` (5/5): `wrap=ok`, `submissions=8`, `fence=10`, `rptr=512`,
  `IH drained traps=16 msis=8 rptr=256 wptr=256`,
  `IH traps=16 source=181 ring=0 ack=ok msi=off`, clean GART teardown and
  recovery BACO POST.
- `compute` (5/5): Pass 1 `vram` (`words=16384 groups=256 seed=0x13579bdf
  sdma=ok mismatches=0`), Pass 2 `gart` (`words=16128 groups=252
  seed=0x2468ace1 guards=ok mismatches=0`),
  `IH drained traps=4 msis=2 rptr=64 wptr=64`,
  `IH traps=4 source=181 ring=0 ack=ok msi=off`, clean GART teardown and
  recovery BACO POST.
- `irq` regression (1/1): Stage 4 SDMA0 71-trap `source=224` run passed
  unchanged.
- After all 16 boots, the Debian 13 reference guest reported `8589934592`
  bytes of VRAM and rendered the RadeonSI magenta pixel
  (`[255, 0, 255, 255]`). The host individual PCI reset warning remained
  present.

### Reproduce Stage 5 checks

```sh
cargo test -p host-tests
cargo miri test -p host-tests -- amdgpu
cargo kani --manifest-path sources/kernel/Cargo.toml -p kani-mapping \
    --harness pm4_ring_span_and_dispatch_bounds_never_overflow
make smp-test KVM=false
make firmware-test KVM=false
python3 -m unittest -v scripts/test_polaris.py
```

## Stage 6 offscreen graphics diagnostics

These modes use the Stage 5 RX 570
profile, private VRAM and strict device translation. They leave display
scanout alone. Select one mode with `saeos.amdgpu=` in the ISO command
line. The normal image and Stage 4/5 images omit the graphics bundle.

| Mode | Expected result per boot |
|---|---|
| `rt-copy` | SDMA0 returns all 49,152 bytes of a nonuniform pattern |
| `triangle` | One solid magenta triangle after a no-draw control |
| `triangle-rgb` | Three interpolated color channels |
| `triangle-texture` | Two draws sampling different images at the same address |
| `triangle-irq` | Eight alternating draws, two CP ring wraps and eight interrupt completions |

### External assets and ABI

Run `make polaris-shaders` with LLVM 23.1.7 (AMDGPU target, llc,
llvm-readobj, llvm-objcopy and llvm-objdump). The distribution compiles
the IR under `shaders/polaris/` for amdgcn-amd-unknown, gfx803. This
triple avoids the two implicit Mesa ABI SGPRs. Review the .asm files in
`target/polaris/draw/`. Reject relocations, scratch, unexpected memory
operations or changes to the graphics ABI when updating both digest pins.

The 1,596-byte little-endian bundle begins with S6PM, version 1, target
803 and three stages. Each stage stores a 32-bit length and a 256-byte
zero-padded code slot in VS, color PS, sampler PS order. Three sets of
three 32-byte vertex records follow, then two tightly packed 8x8 RGBA8
textures. The build and kernel independently pin the entire file. The
firmware service loads `saeos/polaris/draw.bin` before queue setup.
There is no fallback program. The kernel constructs all GPU addresses.

- VS uses s[0:1] for the vertex base and v0 for the vertex ID. Three
  non-indexed vertices produce POS0 and PARAM0. Clip W is one.
- PS receives center IJ in v[0:1] and the primitive mask in s12.
  PARAM0 carries color or UV. The texture variant uses s[0:7] for the
  image, s[8:11] for the sampler and image_sample_lz. Both export
  compressed FP16_ABGR to MRT0. Each stage has 8 VGPRs and 24 SGPRs.
- No new host mappings. Offsets below are bytes from the 244 MiB
  reservation. SMU staging begins separately at 248 MiB.

| Offset | Ownership |
|---|---|
| 0x50000, 0x51000, 0x52000 | One zero-filled 4 KiB page per shader |
| 0x54000 | Three 32-byte records for the current draw |
| 0x60000 | Eight texture rows at 256-byte pitch, 256-byte guards |
| 0x80000 | 128x96 RGBA8 target at 512-byte pitch, 256-byte guards |

### Submission and verification

Register offsets in draw.rs are dwords. Mesa 25.0.7 sources:
`src/amd/registers/gfx8.json` (field positions and enumerations),
`src/amd/addrlib/inc/addrtypes.h` (linear aligned index 8),
`src/amd/common/ac_cmdbuf.c` (GFX8 setup) and RadeonSI
`si_state_draw.cpp` and `si_build_pm4.h` (index 1 on IA_MULTI_VGT_PARAM
and VGT_PRIMITIVE_TYPE). See Linux v6.12 gfx_v8_0.c for the existing
ring and double EOP sequence. Program GB_TILE_MODE8 to 0x304 with CP
halted, then verify it. Initialize the seven context ranges from Linux
v6.12 clearstate_vi.h in five polled batches (fences 3 through 7) before
arming interrupts. Preserve the board-specific raster configuration.

The driver writes complete context state for CB0, viewport, scissors,
SPI, PA and VGT. Single sample, no compression, depth, blending or
streamout. CB base is expressed in 256-byte units, pitch in groups of
eight pixels minus one, slice in groups of 64 minus one. The sampler
uses normalized coordinates, nearest filtering and clamp-to-edge.
Publish uploads with HDP sync, invalidate shader and texture caches,
submit a triangle list and wait for the EOP fence and idle before SDMA
readback. Including both EOPs, the color and textured streams use 179
and 193 dwords respectively, each padded to 256 of 1,024 ring dwords.

Only after DMA shutdown does the kernel export the saved rows. Each
serial run contains an 8-bit repeat count and the exact RGBA bytes.
The checker requires 96 ordered rows per frame, 128 pixels per row,
a matching SHA-256 and a complete recovery trace. Pillow is needed
for PNG export and the lossless round-trip test.

The independent reference uses pixel centers and integer edge tests.
The vertices (16,12), (112,27), (40,81) cover 3,132 pixels with no
edge ties. Texture boundaries lie on integer coordinates. The closest
center is half a pixel away. Background, solid color, alpha and texture
codes must match exactly. Interpolated RGB permits one UNORM8 step
for FP16 conversion and quantization. Reject any larger deviation.

```sh
make polaris-iso FIRMWARE_OFFLINE=1 FEATURES="$(target/debug/ratconf features),amdgpu" \
    CMDLINE="loglevel=info saeos.amdgpu=triangle-texture"
python3 scripts/polaris-check.py triangle-texture capture.serial --gpu-only
python3 -m unittest scripts/test_polaris.py
```

Use the existing graphics-only lab profile without emulated HDA. Require
five consecutive paired VFIO handoffs per new mode on a fixed image,
then one compute and one SDMA IRQ regression. Keep failed captures
separate. A CPU fixture, successful build or reference guest render
does not qualify a SaeOS draw.

### Stage 6 VFIO results, 28 December 2026

All five modes passed five consecutive paired handoffs each. The compute
and SDMA IRQ regressions each passed once. Debian 13 reported 8 GiB and
rendered the expected RadeonSI pixel after all 27 qualifying boots.
The individual PCI reset warning persists. The host logged group resets
of both functions. This qualification covers the VFIO profile only.

The 60 drawn frames included five solid, 25 RGB and 30 textured frames.
Solid and texture bytes matched exactly. RGB differed by at most one
UNORM8 step. Each interrupt boot completed fences 8 through 15 with
16 source-181 vectors and eight MSI deliveries. All five patterned
SDMA captures matched byte for byte.

Excluded attempts included a POST tile entry of 0x05802424 and two
background-only captures. Pipeline counters showed three VS invocations,
one primitive and no PS invocations. Explicit context initialization
fixed the missing coverage. The readback-only streak used the earlier
image. All actual draw streaks used the corrected graphics setup.

## Stage 7 HDMI diagnostics

Use the dedicated diskless VFIO profile above with host graphics on the
iGPU. Connect the monitor before boot. Only the hotplug diagnostic asks
for cable changes. These opt-in tests leave the serial console available
and turn the display off before returning the card. They provide no
desktop, HDMI audio, DisplayPort or bare-metal qualification.

| Mode | Evidence |
| --- | --- |
| `hdmi-ddc` | Resolve the AtomBIOS route, sense HPD, compare two full EDID reads and select a progressive RGB mode with bus mastering off. |
| `hdmi-scanout` | Stage two linear XRGB8888 surfaces using SDMA and check samples and guards with the output off. |
| `hdmi-light` | Enable CRTC0, DIG and the transmitter together, check frame progress and hold a test card for six seconds. |
| `hdmi-flip` | Require at least 120 synchronous flips with vblank and page-flip interrupts. |
| `hdmi-render` | Draw RGB and two textured triangles with the Stage 6 shader bundle, read them back and composite them on the display. |
| `hdmi-hotplug` | Cancel an in-flight flip, tear down the first link, read EDID again and present the cached scene on a new link in the same boot. |

CRTC timing and physical output are tested together in `hdmi-light`.
The scanout-only test checks memory staging. At 1280x720 the pitch is
1280 pixels or 5120 bytes. Each surface occupies 3,686,400 bytes. The
planner starts outside the 256 MiB CPU aperture, checks the firmware
reservations and places a guard page before, between and after the two
surfaces. DCE receives the high address before the triggering low write.

### Running a test

Use the lab environment from the VFIO setup and the cached firmware.
Select the mode at build time so the image includes the required assets.
Only render and hotplug need the draw bundle among the HDMI modes.

```sh
mode=hdmi-hotplug
make polaris-iso FIRMWARE_OFFLINE=1 FEATURES="$(cargo run --quiet -p ratconf -- features),amdgpu" \
    CMDLINE="loglevel=info saeos.amdgpu=$mode"
sha256sum target/polaris/saeos.iso
python3 scripts/lab.py --attended run target/polaris/saeos.iso
python3 scripts/lab.py stop
python3 scripts/polaris-check.py "$mode" capture.serial --gpu-only
```

Replace `capture.serial` with the serial path printed for that boot.
Omit `--attended` for unattended modes. The attended boot deadline is
180 seconds. Wait for UNPLUG, disconnect only the external HDMI cable,
then wait for REPLUG before reconnecting once. Each cue allows 45 seconds.
Expect a changed marker and about five seconds of resumed output at
60 Hz. Record what the monitor actually showed separately from the log.
A successful serial check alone cannot confirm a visible picture.

Count five consecutive successful SaeOS and Debian handoffs on one
image per mode. Start a new streak on failure or image change. For each
pair retain the image digest, serial capture, host journal cursor and
both VFIO reset records. Require a clean DMA shutdown, Debian reporting
8 GiB and the expected RadeonSI pixel, both guests stopped, bus mastering
off and no pending PCI transactions. Stop on failure and verify recovery
before retesting. Repeat triangle-irq, compute and irq once each.

### Offline checks

```sh
python3 scripts/test_polaris.py LabTests DiscoveryTests
cargo test -p host-tests amdgpu_
cargo miri test -p host-tests amdgpu_
make kani-scanout
```

The synthetic tests run without lab access. Native host tests also use a
local board capture at `target/stage7/a1/vbios.rom` when present. Keep
firmware, monitor identifiers and raw captures out of the patch series.

## Stage 8 native HDMI desktop

Use the dedicated diskless lab VM described above. The test image includes
test accounts and a serial shell. Keep it off untrusted networks.

```sh
make polaris-sway-test-iso FIRMWARE_OFFLINE=1
sha256sum target/polaris/sway.iso
```

The image uses `saeos.amdgpu=display`. It requires translated DMA, interrupt
remapping, two online CPUs and a supported digital HDMI EDID advertising
1280x720 at 60 Hz. Keep emulated video for the text VTs. The physical HDMI
output stays dark until an application submits pixels. The display has no
legacy framebuffer mapping or render node. Pixman renders in userspace.
SDMA copies full BGRX frames into guarded VRAM and DCE flips at vblank.

1. Check the serial log for `native HDMI registered mode=Some((1280, 720))`.
   Log in as the ordinary test user on tty1 with the VM keyboard.
2. Run `flip > /tmp/flips` on tty1. Check for a white border around red,
   green and alternating blue bars. Read `cat /tmp/flips` over serial.
   Require the Polaris PCI identity, 120 successful results, intact guards,
   and a clean release with no bus mastering or pending transactions.
3. Run `sway` on tty1. Use Super+Return to open foot and type a marker.
   Check `ps -ef` and `swaymsg -s /run/user/1000/sway-ipc.1000.PID.sock -t get_tree`
   over serial, replacing PID with the Sway PID. Switch workspaces with
   Super+2 and Super+1. Switch VTs with Ctrl+Alt+F2 and Ctrl+Alt+F1.
4. With the same compositor running, disconnect HDMI, wait five seconds,
   reconnect and check that the terminal returns. Type a new marker and
   verify the original Sway and foot PIDs. Exit with Super+Shift+E and
   repeat the launch without rebooting. Wait for clean release before stopping.
5. Recheck both PCI IDs after each VM stops. Capture the pair's host kernel
   journal from the pre-boot cursor. Run `python3 scripts/polaris-handoff.py
   STATE JOURNAL` on the final snapshot. STATE contains one line per PCI
   function with the full address and live `setpci` value for register `0.l`,
   followed by the GPU's `lspci -vv` Control and DevSta lines. A reset
   confirmation alone cannot establish that the card is accessible.

## Stage 9 offscreen RadeonSI EGL via DRM render node

Stage 9 adds an opt-in DRM render node (`/dev/dri/renderD128`, char major 226,
minor 128) gated on `saeos.amdgpu=render` alongside the Stage 8 native display
mode (`saeos.amdgpu=display`). Hardware remains quiescent (`bm=0`) when no
client holds `/dev/dri/renderD128`, and auto-quiesces with a clean BACO/POST
cycle when the last client closes.

```sh
make polaris-mesa-test-iso FIRMWARE_OFFLINE=1
sha256sum target/graphics/mesa.iso
```

The lab-only image stays separate from the default and Sway images. It bundles
upstream `libdrm` 2.4.124 (`amdgpu`), `libelf` (`elfutils` 0.192), and Mesa
25.0.7 compiled with `-Dgallium-drivers=radeonsi -Dllvm=disabled -Degl=enabled
-Dgles2=enabled -Dgbm=disabled -Dglx=disabled` (ACO shader compiler, no userspace
`libLLVM`), plus three verification binaries:

- `/bin/render-test`: kernel UAPI suite covering `/sys/dev/char/226:128/device/*`
  discovery, `DRM_IOCTL_VERSION`, `DRM_IOCTL_GET_CAP`, `DRM_AMDGPU_INFO`
  (including whitelisted Polaris10 MMR reads), VRAM and strict 39-bit Intel
  vIOMMU GTT BOs, 2-level per-client GPUVM (`VMID 1..=15`), GFX8 + SDMA0
  indirect-buffer execution, binary `SYNCOBJ`, concurrent 2-client isolation,
  intentional bad-VA (`0x800000`) GPUVM fault guilt isolation, and abrupt
  `SIGKILL` teardown with zero leaked VRAM/PTs.
- `/bin/drm-test`: upstream `libdrm_amdgpu` device discovery, BO allocation,
  GPUVA mapping, CPU mapping, and GFX8 command submission plus `open_memstream`
  and `F_DUPFD_QUERY` checks.
- `/bin/egl-test` (and setuid-1001 `/bin/egl-peer`): surfaceless EGL + GLES2
  rendering on RadeonSI ACO verifying magenta clear (`[255, 0, 255, 255]`),
  asymmetric RGB triangle (within 1 UNORM8 step), and textured quad readbacks
  across two concurrent ordinary users (UIDs 1000 and 1001) and 100 context
  create/destroy cycles.

### Isolation and memory safety

- VRAM is partitioned into CPU-visible BAR0 (`[64 KiB..228 MiB)`), a kernel-only
  GPUVM page-table pool (`[228..244 MiB)`), reserved VMID0 GART/ring/SMU/scratch
  storage (`[244..256 MiB)`), and invisible GPU VRAM (`[256 MiB..driver_start)`).
  The top AtomBIOS driver/firmware reservations and low 64 KiB ROM shadow are
  excluded from user allocation.
- Each render fd gets a private 2-level GPUVM address space (`[64 KiB..8 GiB)`)
  dynamically bound to hardware VMIDs `1..=15`; VMID 0 remains kernel-only.
- GTT BOs require strict 39-bit Intel vIOMMU DMA mappings and keep their backing
  frames and DMA mappings pinned until all VMAs, GPUVM PTEs, and in-flight
  fences retire.

### Offline checks

```sh
make host-test
cargo miri test -p host-tests amdgpu_
make kani-scanout kani-gpuvm
make c-sdk-test
python3 -m unittest scripts/test_polaris.py
```

Validate each live RX 570 qualification capture with
`python3 scripts/polaris-mesa-check.py CAPTURE.serial` and pair five consecutive
runs on one frozen image with Debian 13 (8 GiB VRAM + RadeonSI magenta) and
`scripts/polaris-handoff.py`, followed by one regression each of `display`
(Sway), `hdmi-flip`, `triangle-irq`, `compute`, and `irq`.

## Stage 10 GPU-accelerated Sway on RX 570 HDMI (zero-copy VRAM scanout)

Stage 10 adds an opt-in unified desktop mode (`saeos.amdgpu=desktop`) that
combines the Stage 9 DRM render node (`/dev/dri/renderD128`) with SaeOS's
native modesetting interface (`/dev/gpu/0/modeset`) for zero-copy direct VRAM
scanout -- without introducing Linux KMS (`/dev/dri/card0`).

```sh
make polaris-gl-sway-iso FIRMWARE_OFFLINE=1
sha256sum target/gl-desktop/gl-sway.iso
```

### Architecture

- **PRIME DMA-BUF on `/dev/dri/renderD128`**: `DRM_CAP_PRIME` advertises
  `DRM_PRIME_CAP_IMPORT | DRM_PRIME_CAP_EXPORT`. `DRM_IOCTL_PRIME_HANDLE_TO_FD`
  exports a GEM BO as a seekable anonymous DMA-BUF fd (`lseek(SEEK_END)`
  reports BO size, passable across processes over Unix sockets via
  `SCM_RIGHTS`, supporting `DMA_BUF_IOCTL_SYNC` and `DMA_BUF_SET_NAME_*`).
  `DRM_IOCTL_PRIME_FD_TO_HANDLE` imports a DMA-BUF fd back with per-fd GEM
  handle deduplication.
- **Zero-copy native display import (`SAEOS_GPU_IMPORT_DMABUF`)**: `/dev/gpu/0/modeset`
  advertises `SAEOS_CAP_DMABUF` (`32`). `SAEOS_GPU_IMPORT_DMABUF` validates a
  256-byte-aligned linear `XRGB8888`/`ARGB8888` VRAM BO against Polaris10 DCE
  11.2 40-bit address limits (rejecting GTT BOs, non-linear modifiers, bad
  strides/offsets, truncated BOs, and foreign fds) and returns a standard
  `SAEOS_GPU_SUBMIT` handle.
- **Unified hardware lifecycle**: `/dev/dri/renderD128` and `/dev/gpu/0/modeset`
  share one `RenderDevice` with a multiplexed Tonga IH handler (GFX EOP, SDMA
  TRAP, VM_CONTEXT1 faults, CRTC0 VBlank, PageFlip, and HPD). Before latching
  a zero-copy flip, the display worker waits for the BO's GFX/SDMA fences and
  keeps the active `Arc<BoBacking>` pinned until VBlank latches the replacement
  surface or CRTC0 tears down. Hardware auto-quiesces (`bm=0`) only when both
  `render_clients == 0` and `!display_active`.
- **Userspace stack**: Mesa 25.0.7 is built with `-Dgbm=enabled -Dplatforms=wayland`
  (requiring POSIX `ppoll()` in `SAEOS_1.16` and `u_screen.c` DMA-BUF cap
  detection for `__saeos__`). An isolated `target/gl-desktop/` build compiles
  `libwlroots-0.18.so` with `-Dbackends=saeos -Drenderers=gles2 -Dallocators=gbm`
  so default QEMU and Stage 8 Sway images remain lightweight Pixman builds.
  `wlroots-saeos` automatically enables `wlr_gles2_renderer`, `wlr_gbm_allocator`,
  and `zwp_linux_dmabuf_v1` when `SAEOS_CAP_DMABUF` is present and matches
  `/dev/dri/renderD128` by PCI address (preserving `WLR_RENDERER=pixman`
  fallback).
- **Compressed initramfs**: `fs::initramfs::unpack` transparently decompresses
  RFC 1952/1951 gzip-compressed CPIO archives (bounded to 256 MiB with full
  CRC32 + ISIZE verification) so `polaris-gl-sway-iso` stays well inside El
  Torito's 32 MiB UEFI CD ESP limit (~22 MiB ESP).

### Text console

The text console moves to the HDMI port when the driver starts, if a monitor
with 1280x720 at 60 Hz is connected there or if the firmware had its screen on
the card. It draws into CPU-visible VRAM. The display worker scans that buffer
out while no program owns the output, so text terminals, the time before login
and a kernel panic are visible. The hardware then stays active without clients.
The firmware's screen on another card stops changing.

`saeos.console=boot` keeps the console on the firmware's screen. The driver then
does not start if that is on the RX 570. Use this option for the captures below,
as `polaris-desktop-check.py` expects idle hardware at the end.

### Verification binaries and qualification

- `/bin/dmabuf-test`: exercises `DRM_CAP_PRIME`, `PRIME_HANDLE_TO_FD` /
  `lseek(SEEK_END)` / `PRIME_FD_TO_HANDLE` dedup, cross-process `SCM_RIGHTS`,
  7 negative `SAEOS_GPU_IMPORT_DMABUF` security rejections, GBM linear
  1280x720 VRAM allocation + RadeonSI GLES2 rendering, and 120 zero-copy VBlank
  flips at 60 Hz.
- `/bin/polaris-wl-gl`: live Wayland EGL/GLES2 client (`xdg-shell` +
  `wl_egl_window` + `EGL_PLATFORM_WAYLAND_KHR`) rendering an animated RGB
  triangle on RadeonSI ACO over `zwp_linux_dmabuf_v1` into GLES2 Sway.

Validate each live RX 570 qualification capture with
`python3 scripts/polaris-desktop-check.py CAPTURE.serial` and pair five
consecutive runs on one frozen `gl-sway.iso` (Run 1 attended on the physical
HDMI monitor with `foot`, `polaris-wl-gl`, and monitor-end HDMI hotplug
recovery; Runs 2-5 unattended) with Debian 13 + `scripts/polaris-handoff.py`,
followed by regressions of Stage 9 `render`, Stage 8 `display`, `hdmi-flip`,
`triangle-irq`, `compute`, and `irq`.

### Graphics notices and redistribution

Both Polaris Mesa images install notices under `/usr/share/licenses`.
The graphics manifests use the unpacked sources from the build, including
Mesa's license index and texts, the individual author notices in Mesa and
libdrm, and the LLVM runtime licenses. The desktop overlay also carries
the wlroots license and the notices from the generated xdg-shell code.
The collected source notices cover more files than the linked subset.
An entry in Mesa's license catalog does not identify the license of every
object in Gallium.

These are lab images. Before publishing binaries, retain the matching
source archives, exact SaeOS revisions, ports patches, and build scripts.
In particular, Gallium incorporates modified elfutils libelf statically.
For the LGPLv3 option, provide the corresponding library source and the
application code and build inputs needed to relink with a modified libelf.
See section 4 of `elfutils/COPYING-LGPLV3` in the installed notices.
Also account for the bootloader and other copyleft components in the ISO.
The notice files alone do not supply corresponding source.

## Stage 11 Vulkan on the accelerated desktop

Stage 11 ports upstream Mesa RADV 25.0.7 with ACO, and the Khronos loader,
`vulkaninfo` and `vkcube` 1.4.304. Applications find the driver through
`/usr/share/vulkan/icd.d/radeon.json` and submit through
`/dev/dri/renderD128`. Sway keeps its GLES2 renderer and composites the
Vulkan client's DMA-BUFs into its own VRAM scanout.

```sh
make polaris-vulkan-sway-iso FIRMWARE_OFFLINE=1
sha256sum target/vulkan/vk.iso
```

Boot with the Stage 10 desktop lab setup. In `foot`, run
`vulkaninfo --summary` or `vkcube --wsi wayland`.

### Synchronization

Each ring finishes its jobs in order, so a fence is one position on each ring,
and merging two fences takes the later position. Binary and timeline sync
objects, sync files and the fences of a DMA-BUF all hold such fences.
Eventfds and `poll` report them. These rules apply.

- A wait ends when another thread signals the object. A signal raises no
  GPU interrupt, so it has its own event count next to the interrupt count.
- An expired wait returns `ETIME`. Mesa treats any other error as a fault.
- Waits honor the caller's deadline. An object with no submitted work can
  wait forever and stays killable.
- Freeing or unmapping a buffer waits for the jobs of the same client that use
  it. Mesa leaves this wait to the kernel, as on Linux.
- A submission waits for its dependencies before it is queued, up to five
  seconds. Mesa's submit thread handles wait-before-signal.
- If work is on a ring and nothing completes for ten seconds, the GPU counts as
  dead. All waits and later submissions then fail with `EIO` until a reboot.

The port reports no sparse binding or residency. The kernel does not
implement those operations.

### Verification

- `/bin/sync-test` checks binary sync objects, including signals from another
  thread on an idle GPU and a wait longer than five seconds.
- `/bin/fence-test` checks sync files, timelines, eventfds, buffer fences and
  clients that die with work in flight. `/bin/fence-test hang` stops the GPU
  and needs a reboot.
- `/bin/implicit-test [frames]` checks that the kernel orders jobs of two
  processes that share a buffer, on every pair of engines. It also frees
  buffers that a running job still reads. It ends with a control without
  ordering, which must fail.
- `/bin/vk-test [cycles]` checks a transfer, a triangle readback and timeline
  ordering. `/bin/vk-test stress` runs two users on RADV beside a RadeonSI
  client.

Run `python3 scripts/polaris-vulkan-check.py CAPTURE.log` on each capture,
then pair it with the Debian reference. SaeOS `sh` expands `$?` before it
runs a line, so put `echo status=$?` on its own line.

The Vulkan overlay installs the loader, tools, headers and volk notices next
to the Mesa ones. RADV also links the modified libelf statically, so the
Stage 10 redistribution requirements apply to `libvulkan_radeon.so` too.

This is lab bring-up evidence. It does not claim Vulkan conformance or
general application compatibility.
