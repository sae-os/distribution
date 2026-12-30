# Aquamarine, the backend library of Hyprland, with a native SaeOS backend.
HYPR_SRC := sources/ports/hypr
HYPR_DIR := target/hypr
HYPR_QEMU := -m 2G -smp 4 -vga std -nic none $(MULTI_GPU_A_DEVICE)
HYPR_TEST = INITRAMFS=$(HYPR_DIR)/test/image.cpio ./scripts/run-qemu-test.sh

.PHONY: hypr-ports hypr-test-image hypr-test
hypr-ports: cxx-port polaris-gl-sway-ports
	SAEOS_CLANG=$(SAEOS_CLANG) bash $(HYPR_SRC)/build.sh $(C_SDK) $(C_PORTS)/distfiles $(CXX_DIR)/stage $(GL_DESKTOP_DIR)/sysroot $(HYPR_DIR)

hypr-test-image: hypr-ports
	SAEOS_CLANG=$(SAEOS_CLANG) bash $(HYPR_SRC)/test/build.sh $(C_SDK) $(CXX_DIR)/stage $(HYPR_DIR) $(HYPR_DIR)/test
	$(MKINITRAMFS) build $(HYPR_DIR)/test/image.toml -o $(HYPR_DIR)/test/image.cpio

# The last run changes the outputs from the host, for which QEMU needs its
# D-Bus display.
hypr-test: hypr-test-image
	+$(KERNEL_MAKE) bios FEATURES='$(BIOS_TEST_FEATURES),$(DESKTOP_FEATURES),user-test'
	+$(KERNEL_MAKE) uefi FEATURES='$(UEFI_TEST_FEATURES),$(DESKTOP_FEATURES),user-test'
	CMDLINE='init=/test/run -- library direct frames rounds switches revoked' \
	QEMU_TEST_EXPECT='aq-test: all PASS' $(HYPR_TEST) $(BIOS_TEST_IMAGE) $(HYPR_QEMU)
	CMDLINE='init=/test/run -- frames switches' \
	QEMU_TEST_EXPECT='aq-test: all PASS' $(HYPR_TEST) $(UEFI_TEST_IMAGE) $(HYPR_QEMU)
	CMDLINE='init=/test/run -- input' \
	QEMU_TEST_KEY_STEPS="$$(printf '%s\n' 'aq-demo: first frame|a mouse_move:10:20 mouse_button:1 mouse_button:0 ctrl-alt-f2' 'aq-demo: inactive|ctrl-alt-f1' 'aq-demo: active|c esc')" \
	QEMU_TEST_EXPECT="$$(printf '%s\n' 'aq-demo: key 30 up' 'button 0x110 down at 522,404' 'aq-demo: key 29 up' 'aq-demo: key 46 down' 'aq-test: all PASS')" \
		$(HYPR_TEST) $(BIOS_TEST_IMAGE) $(HYPR_QEMU)
	CMDLINE='init=/test/run -- changes' QEMU_TEST_DISPLAY=dbus \
	QEMU_TEST_DBUS_RESIZE="$$(printf '%s\n' 'aq-demo: first frame|1 1152 864' 'SAEOS-1 is 1152x864|2 800 600' 'SAEOS-2 is|2 0 0')" \
	QEMU_TEST_SCREENDUMPS='aq-demo: 300 frames|$(abspath $(HYPR_DIR)/test/screen.ppm)|saeos-gpu-a|0' \
	QEMU_TEST_POSTCHECK='head -c 15 $(HYPR_DIR)/test/screen.ppm | grep -qa "1152 864"' \
	QEMU_TEST_EXPECT="$$(printf '%s\n' 'aq-demo: SAEOS-2 is gone' 'aq-test: all PASS')" \
	INITRAMFS=$(HYPR_DIR)/test/image.cpio dbus-run-session -- ./scripts/run-qemu-test.sh $(BIOS_TEST_IMAGE) $(HYPR_QEMU),max_outputs=2

# Lab only: aq-demo next to Sway and the Vulkan tools.
.PHONY: polaris-hypr-iso
polaris-hypr-iso: polaris-vulkan-sway-iso hypr-test-image
	cat $(DESKTOP_DIR)/sway.cpio $(GL_DESKTOP_DIR)/gl-overlay.cpio $(VULKAN_DIR)/vk.cpio $(HYPR_DIR)/test/image.cpio | gzip -6 > $(HYPR_DIR)/hypr.gz
	CMDLINE='loglevel=info saeos.amdgpu=desktop' ./scripts/make-iso.sh $(call kernel-file,bios,dev) $(call kernel-file,uefi,dev) $(HYPR_DIR)/hypr.gz $(HYPR_DIR)/hypr.iso
