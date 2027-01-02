# Use the same target as std, but bootstrap the runtime with only core and
# alloc. Scope the flags to these commands so std keeps its own linker.
RUST_TARGET := x86_64-unknown-saeos
USER_TARGET := userspace/$(RUST_TARGET).json
BOOTSTRAP_FLAGS := -Cpanic=abort -Cforce-unwind-tables=no -Clinker=rust-lld -Clinker-flavor=gnu-lld
STATIC_FLAGS := $(BOOTSTRAP_FLAGS) -Crelocation-model=static -Ztls-model=local-exec \
	-Crelro-level=off -Clink-arg=-static -Clink-arg=--no-pie \
	-Clink-arg=--no-dynamic-linker -Clink-arg=-Tuserspace/user.ld
USER_CARGO = RUSTFLAGS="$(STATIC_FLAGS)" cargo
BOOTSTRAP_BUILD = --release -Zjson-target-spec -Zbuild-std=core,alloc \
	-Zbuild-std-features=compiler-builtins-mem --target $(USER_TARGET)

USER_PROGRAMS := hello usertest init getty login sh sshd coreutils
# The executables they produce (checked, and installed by initramfs.toml).
USER_BINARIES := sysctl dmesg ps hello usertest init getty login sh sshd ls cat echo mkdir rm mv ln mount umount sync stat id true false clear reset chvt chsh su lspci sleep play fbinfo fbtest modetest badapple ping ip curl
USER_BUILD = $(USER_CARGO) build $(BOOTSTRAP_BUILD)
userspace:
	$(USER_BUILD) $(addprefix -p ,$(USER_PROGRAMS))
	@for program in $(USER_BINARIES); do \
		./scripts/check-user-elf.sh target/$(RUST_TARGET)/release/$$program || exit 1; \
	done
