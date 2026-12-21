clean:
ifneq ($(wildcard sources/kernel/Makefile),)
	+$(KERNEL_MAKE) clean
else
	cargo clean
endif

distclean: clean
	rm -f .config .config.cargo.toml defconfig.toml

mrproper: distclean
