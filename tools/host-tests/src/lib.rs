#![feature(allocator_api)]
#![allow(dead_code)]
extern crate alloc;
#[cfg(test)]
mod boot {
    pub use crate::boot_info;
}
#[cfg(test)]
mod wav_tests;
#[cfg(test)]
mod futex_tests;
#[cfg(test)]
mod net_tests;
#[cfg(test)]
mod c_abi_tests;
#[cfg(all(test, feature = "crypto-user-api"))]
mod crypto_tests;
#[cfg(test)]
mod stack_contract;

include!("../../../sources/kernel/host-tests/model.rs");
include!("../../../sources/userland/host-tests/model.rs");
include!("../../../sources/runtime/libsaeos/host-tests/model.rs");
