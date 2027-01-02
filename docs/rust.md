# Rust on SaeOS

Programs in Rust can use the whole standard library: files, threads, panics with
backtraces, child processes and the network. All userspace builds share the
[`x86_64-unknown-saeos` target](../userspace/x86_64-unknown-saeos.json).
The kernel and firmware use their own targets.

## Build a program

```sh
make rust-port     # target/rust/toolchain
target/rust/toolchain/bin/cargo build --release --target x86_64-unknown-saeos
```

The toolchain is the pinned nightly of this workspace with a library for SaeOS
beside it. Nothing in `~/.rustup` changes. To use it as `cargo +saeos`, run
`rustup toolchain link saeos target/rust/toolchain`.

Programs built with `std` link to `libc.so.1` and `libunwind.so.1`. The live
images have both. Cargo uses the toolchain's `libc` crate because the version
on crates.io does not know SaeOS. If a `Cargo.lock` pins an older version, run
`cargo update -p libc` once. A crate that asks for the name of the system may need a
patch.

## Building the base system

The base image does not need `make rust-port`. Make uses the pinned nightly
and the target JSON directly, rebuilding only `core` and `alloc`. The build
flags apply only to the Cargo commands that need them.

- `make userspace` links static executables with `rust-lld` and
  `userspace/user.ld`. They use local-exec TLS, abort on panic and run
  without a dynamic loader. The C SDK uses the same settings for `libc.a`.
- `make dynamic-sdk` builds the self-contained loader and the objects for
  shared libc as position-independent code with initial-exec TLS. They use
  a separate Cargo output directory under `target/runtime-pic`.
- `make rust-port` installs the same target in the toolchain with the SDK
  linker configured for ordinary Rust applications. These programs support
  unwinding and use the shared runtime.

Use `make user-test`, `make ldso-test` and `make rust-test` to exercise
the three configurations on BIOS and UEFI.

## How it works

`sources/ports/rust/std.patch` adds SaeOS to the standard library, and `libc.patch`
to the `libc` crate. `mkheaders --rust` writes the constants, types and functions of
that crate from the C library itself. Few are written by hand, in
`libc-extra.rs`. The build compiles all of them in Rust and in C and stops if a size,
an offset or a value differs.

The library is in the program, but the C library is not. So a program in Rust needs
the version of `libc.so.1` that it was built with, or a later one.

## Tests

```sh
make rust-test     # files, threads, panics, processes and sockets, three boots
make rust-suite    # the tests of core, alloc and std that come with Rust
```

`rust-suite` leaves out the tests in `sources/ports/rust/skip.txt`, which has a
reason for each. SaeOS has no hard links in memory, no time of the last access, no
named pipes, no Unix datagrams, and no keepalive, linger or TTL for sockets. The tests
of the network use IPv4 only, as there is no IPv6. Names of files must be UTF-8.

## ripgrep

[ripgrep](https://github.com/BurntSushi/ripgrep) 14.1.1 is in the live images,
without changes:

```sh
rg -i license /usr/share
make ripgrep-port  # target/rust/ripgrep
```
