.PHONY: kernel-check kernel-clippy
kernel-check kernel-clippy: olddefconfig
	+$(KERNEL_MAKE) $(@:kernel-%=%) FEATURES='$(FEATURES)'

check: kernel-check check-std-lock sources/ratconf/Cargo.toml
	cargo check -p ratconf
	$(RATCONF) check
	cargo check -p mkinitramfs -p saeos-dev-tools
	cargo check -p saeos-c-api-core -p saeos-c-api-macros -p mkheaders
	$(USER_CARGO) check -Zjson-target-spec -Zbuild-std=core,alloc --target $(USER_TARGET) -p libsaeos $(addprefix -p ,$(USER_PROGRAMS))
	$(USER_CARGO) check -Zjson-target-spec -Zbuild-std=core,alloc --target $(USER_TARGET) -p libsaeos --features c-sdk

# The Nix build vendors the standard library's dependencies from this copy;
# refresh it with the toolchain: cp "$$(rustc --print sysroot)/lib/rustlib/src/rust/library/Cargo.lock" std-library.Cargo.lock
check-std-lock:
	@cmp -s std-library.Cargo.lock "$$(rustc --print sysroot)/lib/rustlib/src/rust/library/Cargo.lock" \
		|| { echo "std-library.Cargo.lock is stale for this toolchain" >&2; exit 1; }

# Kernel and userspace code built for the host and tested there
# (tools/host-tests), plus mkinitramfs, saeos-c-api-core, and mkheaders. `mm-test` is the old name.
fmt-check:
	cd sources/kernel && cargo fmt --all -- --check
	cargo fmt --all -- --check

clippy: kernel-clippy
	# The test builds compile code the configured build does not.
	+$(KERNEL_MAKE) clippy-bios FEATURES='$(BIOS_TEST_FEATURES),boot-test'
	+$(KERNEL_MAKE) clippy-uefi FEATURES='$(UEFI_TEST_FEATURES),user-test'
	# And what they leave out: the code behind every optional feature off.
	+$(KERNEL_MAKE) clippy-bios FEATURES='$(TINY_FEATURES)'
	+$(KERNEL_MAKE) clippy-uefi FEATURES='$(TINY_FEATURES)'
	cargo clippy -p ratconf -- -D warnings
	cargo clippy -p mkinitramfs -p saeos-dev-tools --all-targets -- -D warnings
	cargo clippy -p saeos-c-api-core -p saeos-c-api-macros -p mkheaders --all-targets -- -D warnings
	$(USER_CARGO) clippy -Zjson-target-spec -Zbuild-std=core,alloc --target $(USER_TARGET) -p libsaeos $(addprefix -p ,$(USER_PROGRAMS)) -- -D warnings
	$(USER_CARGO) clippy -Zjson-target-spec -Zbuild-std=core,alloc --target $(USER_TARGET) -p libsaeos --features c-sdk -- -D warnings

authors:
	@set -eu; \
	authors=$$(git log --no-merges --format='%aN' HEAD); \
	printf '%s\n' "$$authors" | LC_ALL=C sort -u -o AUTHORS AUTHORS -

.PHONY: nix-sources check-nix-sources
nix-sources:
	python3 scripts/nix-sources.py
check-nix-sources:
	python3 scripts/nix-sources.py --check
