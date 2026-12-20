menuconfig: sources/ratconf/Cargo.toml
	$(RATCONF) menuconfig

defconfig: sources/ratconf/Cargo.toml
	$(RATCONF) defconfig

tinyconfig: sources/ratconf/Cargo.toml
	$(RATCONF) tinyconfig

olddefconfig: sources/ratconf/Cargo.toml
	$(RATCONF) olddefconfig

savedefconfig: sources/ratconf/Cargo.toml
	$(RATCONF) savedefconfig

.PHONY: randconfig
randconfig: sources/ratconf/Cargo.toml
	$(RATCONF) randconfig
