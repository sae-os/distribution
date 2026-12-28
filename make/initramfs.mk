# The normal image must never carry the test fixtures.
initramfs: userspace
	$(MKINITRAMFS) build initramfs.toml -o $(INITRAMFS_BASE_IMAGE)
	@if $(MKINITRAMFS) list $(INITRAMFS_BASE_IMAGE) | grep -q ' /test/'; then \
		echo "initramfs: $(INITRAMFS_BASE_IMAGE) contains /test" >&2; exit 1; fi

initramfs-test: userspace
	./scripts/make-test-tone.py target/test-tone.wav
	./scripts/make-test-clip.py target
	$(MKINITRAMFS) build initramfs.toml -o $(INITRAMFS_TEST_IMAGE) --test-fixtures

ssh-dev-image: $(INITRAMFS_TARGET)
	python3 ./scripts/ssh_image.py "$(INITRAMFS_IMAGE)" "$(SSH_DEV_DIR)"

prep-sshd: $(INITRAMFS_TARGET)
	python3 ./scripts/ssh_image.py --set-password "$(INITRAMFS_IMAGE)" "$(SSH_DEV_DIR)"

initramfs-dev: userspace dynamic-sdk native-toolchain dev-tools make-port openssl-userspace openssl-ca bash-port bash-build-tools coreutils-source gnu-utils-source doas-port
	python3 scripts/openssl-image.py --dev
	$(MKINITRAMFS) build target/dev-image.toml -o $(DEV_INITRAMFS_BASE_IMAGE)

initramfs-gnu: userspace dynamic-sdk coreutils-port gnu-utils-port doas-port procps-port
	python3 scripts/gnu-coreutils-image.py -o target/initramfs-gnu.toml
	$(MKINITRAMFS) build target/initramfs-gnu.toml -o $(INITRAMFS_GNU_IMAGE)
	@if $(MKINITRAMFS) list $(INITRAMFS_GNU_IMAGE) | grep -q ' /test/'; then \
		echo "initramfs: $(INITRAMFS_GNU_IMAGE) contains /test" >&2; exit 1; fi

initramfs-dev-gnu: initramfs-dev coreutils-port gnu-utils-port doas-port procps-port
	python3 scripts/gnu-coreutils-image.py --dev -o target/dev-gnu-image.toml
	$(MKINITRAMFS) build target/dev-gnu-image.toml -o $(DEV_INITRAMFS_GNU_IMAGE)

.PHONY: polaris-firmware polaris-initramfs polaris-iso
polaris-firmware:
	python3 scripts/polaris-firmware.py

.PHONY: polaris-shaders
polaris-shaders:
	python3 scripts/polaris-shaders.py target/polaris/draw

POLARIS_DRAW_MODES := rt-copy triangle triangle-rgb triangle-texture triangle-irq hdmi-render hdmi-hotplug
ifneq ($(filter $(addprefix saeos.amdgpu=,$(POLARIS_DRAW_MODES)),$(CMDLINE)),)
polaris-initramfs: polaris-shaders
POLARIS_DRAW = --add-manifest target/polaris/draw/assets.toml
endif

polaris-initramfs: polaris-firmware userspace
	$(MKINITRAMFS) build initramfs.toml --add-manifest target/polaris/overlay.toml $(POLARIS_DRAW) -o target/polaris/initramfs.cpio

polaris-iso: bios uefi polaris-initramfs
	CMDLINE='$(CMDLINE)' ./scripts/make-iso.sh $(call kernel-file,bios,dev) $(call kernel-file,uefi,dev) target/polaris/initramfs.cpio target/polaris/saeos.iso
