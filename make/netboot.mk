ISO_IMAGE := target/saeos.iso
.PHONY: iso iso-config iso-legacy live-polaris
# Preserve existing unattended callers and accept explicit live image profiles.
iso iso-config: export CMDLINE := $(CMDLINE)
iso iso-config: export ISO_IMAGE := $(ISO_IMAGE)
iso iso-config:
	@if [ "$@" = iso-config ]; then python3 scripts/mkiso.py --make --tui; \
	elif [ -n "$$PROFILE$$ISO_PROFILE$$INCLUDE$$SESSION$$DRY_RUN$$KERNEL_PROFILE" ]; then python3 scripts/mkiso.py --make; \
	elif [ -t 0 ] && [ -t 1 ] && [ "$(GNU_CORE_UTILS_ENABLED)" = "" ]; then python3 scripts/mkiso.py --make --tui; \
	else $(MAKE) --no-print-directory iso-legacy; fi

# A live ISO on a PC with sound and the GPU of the host, through VirGL, and with
# GPU=venus through Vulkan too. GPU=native lets the guest use the driver of an AMD
# GPU itself. The card and the tablet are those of virt-manager.
ISO_RUN_DISPLAY ?= sdl,gl=core
ISO_RUN_SOUND ?= pipewire
ISO_RUN_GPU_venus := $(COMMA)blob=on$(COMMA)venus=on$(COMMA)hostmem=4G
ISO_RUN_GPU_native := $(COMMA)blob=on$(COMMA)drm_native_context=on$(COMMA)hostmem=4G
ISO_RUN_MACHINE = -accel kvm -cpu host -smp 4 -m 4G -vga none \
	-device virtio-vga-gl,xres=1280,yres=720$(ISO_RUN_GPU_$(GPU)) -device qemu-xhci -device usb-tablet \
	-display $(ISO_RUN_DISPLAY) $(DEV_RNG) -audiodev $(ISO_RUN_SOUND),id=snd $(HDA_DEVICES)
.PHONY: iso-run
iso-run:
	ISO_FIRMWARE=$(or $(BOOT),uefi) ISO_MEDIUM=virtio ./scripts/runner-iso.sh $(or $(OUTPUT),$(ISO_IMAGE)) $(ISO_RUN_MACHINE) $(QEMU_ARGS)

.PHONY: live-vulkan
live-vulkan: polaris-vulkan-ports
	SAEOS_CLANG=$(SAEOS_CLANG) bash scripts/polaris-vulkan-image.sh $(VULKAN_DIR) $(C_SDK)

live-polaris: polaris-firmware polaris-gl-sway-ports
	bash scripts/polaris-gl-sway-image.sh $(GL_DESKTOP_DIR) $(GRAPHICS_DIR) $(C_SDK)

iso-legacy: bios uefi $(INITRAMFS_TARGET)
	CMDLINE='$(CMDLINE)' ./scripts/make-iso.sh $(call kernel-file,bios,dev) $(call kernel-file,uefi,dev) $(INITRAMFS_IMAGE) $(ISO_IMAGE)

# Publish PXE files separately from the long-running LAN server.
BOOT_TYPE ?= bios
NETBOOT_ROOT ?= target/saeos-netboot
NETBOOT_HTTP_PORT ?= 8090
NETBOOT_IPXE_ARCHIVE ?= target/downloads/ipxeboot-v2.0.0.tar.gz
NETBOOT_IPXE_EFI ?= ipxe-legacy.efi
ifneq ($(filter netboot netboot-serve netboot-test,$(MAKECMDGOALS)),)
ifneq ($(BOOT_TYPE),bios)
ifneq ($(BOOT_TYPE),uefi)
$(error BOOT_TYPE must be bios or uefi, got '$(BOOT_TYPE)')
endif
endif
endif
NETBOOT_TEST_FEATURES := $(if $(filter uefi,$(BOOT_TYPE)),$(UEFI_TEST_FEATURES),$(BIOS_TEST_FEATURES))
NETBOOT_INITRAMFS_TARGET := $(if $(IS_DEV_ENABLED),$(DEV_INITRAMFS_TARGET),$(INITRAMFS_TARGET))
NETBOOT_INITRAMFS_IMAGE := $(if $(IS_DEV_ENABLED),$(DEV_INITRAMFS_IMAGE),$(INITRAMFS_IMAGE))
NETBOOT_PROFILE := $(if $(IS_DEV_ENABLED),$(DEV_KERNEL_PROFILE),dev)
NETBOOT_KERNEL := $(call kernel-file,$(BOOT_TYPE),$(NETBOOT_PROFILE))
NETBOOT_FEATURES = $(FEATURES)
ifneq ($(IS_DEV_ENABLED),)
NETBOOT_FEATURES += e1000,dhcp,rtc,virtio-rng,virtio-blk,gpt,ext2
endif
ifeq ($(SWAY),y)
ifneq ($(filter netboot netboot-serve netboot-test,$(MAKECMDGOALS)),)
ifneq ($(BOOT_TYPE),uefi)
$(error SWAY=y requires BOOT_TYPE=uefi for netboot)
endif
endif
NETBOOT_BASE := $(NETBOOT_INITRAMFS_IMAGE)
NETBOOT_INITRAMFS_IMAGE := target/desktop/netboot-sway.cpio
NETBOOT_FEATURES += framebuffer,keyboard,usb-keyboard,usb-mouse,rtc,virtio-gpu
.PHONY: netboot-desktop-image
netboot: netboot-desktop-image
netboot-desktop-image: $(NETBOOT_INITRAMFS_TARGET) sway-ports
	$(MKINITRAMFS) build sources/ports/wayland/wayland-initramfs.toml $(if $(or $(IS_DEV_ENABLED),$(GNU_CORE_UTILS_ENABLED)),,--add-manifest sources/ports/wayland/wayland-runtime-base.toml) -o $(DESKTOP_DIR)/graphics.cpio
	cat $(NETBOOT_BASE) $(DESKTOP_DIR)/graphics.cpio > $(DESKTOP_DIR)/netboot-base.cpio
	python3 scripts/desktop-image.py $(DESKTOP_DIR)/netboot-base.cpio $(NETBOOT_INITRAMFS_IMAGE) --sway --preserve-accounts
endif
netboot: private export CMDLINE := $(CMDLINE)
netboot: olddefconfig $(NETBOOT_INITRAMFS_TARGET)
	+$(KERNEL_MAKE) $(BOOT_TYPE) PROFILE=$(NETBOOT_PROFILE) FEATURES='$(strip $(NETBOOT_FEATURES))'
	./scripts/make-netboot.sh $(NETBOOT_KERNEL) $(NETBOOT_INITRAMFS_IMAGE) "$(NETBOOT_ROOT)" "$(BOOT_TYPE)"

netboot-serve: netboot
	NETBOOT_IPXE_ARCHIVE="$(NETBOOT_IPXE_ARCHIVE)" NETBOOT_IPXE_EFI="$(NETBOOT_IPXE_EFI)" ./scripts/serve-netboot.sh "$(NETBOOT_ROOT)" "$(NETBOOT_IFACE)" "$(NETBOOT_NETWORK)" "$(NETBOOT_MAC)" "$(NETBOOT_HTTP_PORT)" "$(BOOT_TYPE)"

# Physical USB keyboard validation image, independent of the saved configuration.
usb-keyboard-iso: initramfs
	+$(USB_KEYBOARD_BUILD) bios FEATURES='$(USB_KEYBOARD_FEATURES),vga-text'
	+$(USB_KEYBOARD_BUILD) uefi FEATURES='$(USB_KEYBOARD_FEATURES),framebuffer'
	CMDLINE='$(CMDLINE)' ./scripts/make-iso.sh $(USB_KEYBOARD_BIOS) $(USB_KEYBOARD_UEFI) $(INITRAMFS_IMAGE) target/saeos-usb-keyboard.iso

# The ISO booted four ways: BIOS and UEFI, each from a CD and a USB stick.
# Its initramfs holds only hello (scripts/iso-test-initramfs.toml), which
# runs as init only if the kernel got both the initramfs and the command
# line.
ISO_TEST_IMAGE := target/saeos-test.iso
ISO_TEST_RUN = QEMU_TEST_EXPECT='hello from userspace \(/bin/hello, pid 1\)' ./scripts/run-qemu-test.sh ./scripts/runner-iso.sh $(ISO_TEST_IMAGE) $(ACCEL_ARGS) -m 2G
iso-test: userspace
	+$(KERNEL_MAKE) bios FEATURES='$(BIOS_TEST_FEATURES),user-test'
	+$(KERNEL_MAKE) uefi FEATURES='$(UEFI_TEST_FEATURES),user-test'
	$(MKINITRAMFS) build scripts/iso-test-initramfs.toml -o target/initramfs-iso-test.cpio
	CMDLINE='init=/bin/hello' ./scripts/make-iso.sh target/$(BIOS_TARGET)/debug/$(KERNEL) target/$(UEFI_TARGET)/debug/$(KERNEL).efi target/initramfs-iso-test.cpio $(ISO_TEST_IMAGE)
	ISO_FIRMWARE=bios ISO_MEDIUM=cdrom $(ISO_TEST_RUN)
	ISO_FIRMWARE=bios ISO_MEDIUM=usb $(ISO_TEST_RUN)
	ISO_FIRMWARE=uefi ISO_MEDIUM=cdrom $(ISO_TEST_RUN)
	ISO_FIRMWARE=uefi ISO_MEDIUM=usb $(ISO_TEST_RUN)

ifeq ($(SWAY),y)
netboot-test: initramfs-sway-test gop-kernel netboot-desktop-image
	@set -eu; work=$$(mktemp -d "$(abspath target)/gop-netboot.XXXXXX"); \
	trap 'rm -rf -- "$$work"' EXIT; \
	export SWAY=y NETBOOT_IPXE_ARCHIVE="$(NETBOOT_IPXE_ARCHIVE)" NETBOOT_IPXE_EFI="$(NETBOOT_IPXE_EFI)"; \
	GOP_SUITE=published ./scripts/test-netboot.sh target/$(UEFI_TARGET)/debug/$(KERNEL).efi $(NETBOOT_INITRAMFS_IMAGE) "$$work" uefi $(ACCEL_ARGS); \
	GOP_SUITE=sessions ./scripts/test-netboot.sh target/$(UEFI_TARGET)/debug/$(KERNEL).efi $(DESKTOP_DIR)/sway.cpio "$$work" uefi $(ACCEL_ARGS)
else
netboot-test: userspace
	+$(KERNEL_MAKE) $(BOOT_TYPE) FEATURES='$(NETBOOT_TEST_FEATURES),user-test'
	@set -eu; \
	work=$$(mktemp -d "$(abspath target)/saeos-netboot-test.XXXXXX"); \
	trap 'rm -rf -- "$$work"' EXIT; \
	$(MKINITRAMFS) build scripts/iso-test-initramfs.toml -o "$$work/initramfs.cpio"; \
	cp target/x86_64-unknown-saeos/release/hello "$$work/hello"; \
	printf '%s\n' '[[file]]' 'source = "hello"' 'target = "/bin/hello-next"' 'mode = 0o755' > "$$work/next.toml"; \
	$(MKINITRAMFS) build "$$work/next.toml" -o "$$work/next.cpio"; \
	NETBOOT_IPXE_ARCHIVE="$(NETBOOT_IPXE_ARCHIVE)" NETBOOT_IPXE_EFI="$(NETBOOT_IPXE_EFI)" ./scripts/test-netboot.sh $(NETBOOT_KERNEL) "$$work/initramfs.cpio" "$$work" "$(BOOT_TYPE)" $(ACCEL_ARGS)

endif

# The interactive shell as init, typed at: "echo typed-ok", "cd /etc",
# "pwd", "exit 5" (the exit status is the verdict).
SHELL_KEYS := e c h o spc t y p e d minus o k ret c d spc slash e t c ret p w d ret e x i t spc 5 ret

# Console input, typed once usertest is reading: "hello tty", Enter,
# "abx", Backspace, "c", Enter, Ctrl-D; on the PS/2 keyboard, then on the
# serial port (CR for Enter, DEL for Backspace, as a terminal sends).
TTY_INPUT := QEMU_TEST_INPUT_AFTER="usertest: tty ready"
TTY_KEYS := h e l l o spc t t y ret a b x backspace c ret ctrl-d
TTY_SERIAL := hello tty\rabx\x7fc\r\x04

# A task executes ud2: the #UD report must name it.
