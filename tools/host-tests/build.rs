// The kernel's task and memory modules are compiled into this host crate via
// `#[path]`. `host_model` tells them they are running in the model rather
// than the kernel, independent of the target triple.
fn main() {
    println!("cargo::rustc-check-cfg=cfg(host_model)");
    println!("cargo::rustc-check-cfg=cfg(kani)");
    println!(r#"cargo::rustc-check-cfg=cfg(feature, values("firmware-test"))"#);
    println!(r#"cargo::rustc-check-cfg=cfg(feature, values("net"))"#);
    for feature in [
        "exfat",
        "ext2",
        "initramfs-gzip",
        "iso9660",
        "kmsg",
        "squashfs",
        "sysfs",
        "vfio",
        "dhcp",
        "usb-mouse",
        "procfs",
        "c-runtime",
    ] {
        println!("cargo::rustc-check-cfg=cfg(feature, values({feature:?}))");
    }
    println!("cargo::rustc-cfg=host_model");
}
