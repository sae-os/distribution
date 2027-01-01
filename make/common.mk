# A partial checkout cannot run the distribution Cargo workspace.
# Prefer local Ratconf when Cargo can load it. Never mask command failures.
ifeq ($(origin RATCONF),undefined)
RATCONF := ratconf
ifneq ($(wildcard sources/ratconf/Cargo.toml),)
# Reuse an up-to-date local tool on the normal development path. Defer to
# Cargo for custom targets, build flags, or changes to source and manifests.
ratconf-bin := target/debug/ratconf
ratconf-inputs := Cargo.toml Cargo.lock rust-toolchain.toml .cargo/config.toml sources/ratconf/Cargo.toml sources/ratconf/src
ifeq ($(strip $(CARGO_TARGET_DIR)$(CARGO_BUILD_TARGET)$(RUSTFLAGS)$(CARGO_ENCODED_RUSTFLAGS)),)
ratconf-current := $(shell test -x $(ratconf-bin) && test -z "$$(find $(ratconf-inputs) -newer $(ratconf-bin) -print -quit 2>/dev/null)" && echo yes)
endif
ifeq ($(ratconf-current),yes)
RATCONF := $(ratconf-bin)
else ifeq ($(shell cargo metadata --no-deps --format-version 1 >/dev/null 2>&1 && echo yes),yes)
RATCONF := cargo run --quiet -p ratconf --
endif
endif
endif
KERNEL := saeos
BIOS_TARGET := x86_64-unknown-none
UEFI_TARGET := x86_64-unknown-uefi
LAUNCHER := python3 scripts/launch.py
ifeq ($(origin BOOT),undefined)
BOOT := $(shell $(LAUNCHER) firmware)
endif
check-choice = $(if $(and $(filter 1,$(words $($1))),$(filter $2,$($1))),,$(error $1 must be one of [$2], got '$($1)'))

# Fetch the selection once, after olddefconfig has finished. A Ratconf
# failure must never silently become a kernel with no configured features.
define read-features
$(eval kernel-settings := $(shell $(RATCONF) build-settings))\
$(if $(filter-out 0,$(.SHELLSTATUS)),$(error Cannot resolve kernel features))\
$(eval export SAEOS_LIMITS := $(firstword $(kernel-settings)))\
$(eval FEATURES := $(word 2,$(kernel-settings)))\
$(FEATURES)
endef
FEATURES = $(strip $(read-features))
KERNEL_MAKE = $(MAKE) --no-print-directory -C sources/kernel O="$(abspath target)"

# Firmware names are also the public kernel targets.
kernel-target = $(if $(filter uefi,$1),$(UEFI_TARGET),$(BIOS_TARGET))
profile-dir = $(if $(filter dev,$1),debug,$1)
kernel-file = target/$(call kernel-target,$1)/$(call profile-dir,$2)/$(KERNEL)$(if $(filter uefi,$1),.efi)
build-kernel = $(KERNEL_MAKE) $1 PROFILE=$2 FEATURES='$(FEATURES)'

# The initramfs (built from initramfs.toml) and kernel command line given to
# the run and debug targets: make run BOOT=bios BUILD=debug CMDLINE="loglevel=debug".
# Set GNU_CORE_UTILS=y to replace overlapping SaeOS Rust coreutils with
# dynamically linked GNU Coreutils 9.7 (including tty, stty, and stdbuf).
GNU_CORE_UTILS ?= n
GNU_CORE_UTILS_ENABLED := $(filter y yes true 1,$(GNU_CORE_UTILS))
IS_DEV ?= n
IS_DEV_ENABLED := $(filter y yes true 1,$(IS_DEV))
MKINITRAMFS := cargo run --quiet -p mkinitramfs --
INITRAMFS_BASE_IMAGE := target/initramfs.cpio
INITRAMFS_GNU_IMAGE := target/initramfs-gnu.cpio
INITRAMFS_IMAGE := $(if $(GNU_CORE_UTILS_ENABLED),$(INITRAMFS_GNU_IMAGE),$(INITRAMFS_BASE_IMAGE))
INITRAMFS_TARGET := $(if $(GNU_CORE_UTILS_ENABLED),initramfs-gnu,initramfs)
DEV_INITRAMFS_BASE_IMAGE := target/initramfs-dev.cpio
DEV_INITRAMFS_GNU_IMAGE := target/initramfs-dev-gnu.cpio
DEV_INITRAMFS_IMAGE := $(if $(GNU_CORE_UTILS_ENABLED),$(DEV_INITRAMFS_GNU_IMAGE),$(DEV_INITRAMFS_BASE_IMAGE))
DEV_INITRAMFS_TARGET := $(if $(GNU_CORE_UTILS_ENABLED),initramfs-dev-gnu,initramfs-dev)
DEV_KERNEL_PROFILE ?= dev-kernel
DEV_KERNEL_DIR = $(call profile-dir,$(DEV_KERNEL_PROFILE))
INITRAMFS_TEST_IMAGE := target/initramfs-test.cpio
CMDLINE ?=
SSH_DEV_DIR := target/ssh-dev
SSHD ?= false
DEBUG_SSH = $(or $(filter true,$(SSHD)),$(filter saeos.sshd=on,$(CMDLINE)))
DEBUG_CMDLINE = $(if $(DEBUG_SSH),$(if $(filter saeos.sshd=on,$(CMDLINE)),$(CMDLINE),saeos.sshd=on $(CMDLINE)),$(CMDLINE))
DEBUG_INITRAMFS = $(if $(DEBUG_SSH),ssh-dev-image,$(INITRAMFS_TARGET))

.PHONY: check-std-lock userspace initramfs initramfs-test all bios uefi asm asm-bios asm-uefi symbolize check menuconfig defconfig tinyconfig olddefconfig savedefconfig
.PHONY: net-test net-peer-test tcp-test prep-sshd ssh-dev-image ssh-test rng-test storage-test storage-bench mkdisk ensure-disk usb-keyboard-test usb-keyboard-iso
.PHONY: netboot netboot-serve netboot-test
.PHONY: fb-multi-test modeset-test gpu-modeset-test virtio-gpu-virgl-test
.PHONY: authors
.PHONY: headers_check headers_install clean distclean mrproper fmt-check clippy host-test kani kani-mapping kani-buddy kani-scanout kani-gpuvm verus-check lean-check verify mm-test miri mm-stress mm-stress-uefi mm-guard-test fault-test panic-lock-test boot-test iommu-test vfio-test smp-test smp-stress user-test sound-test fb-test virtio-gpu-test badapple-test badapple-data iso iso-test test help
