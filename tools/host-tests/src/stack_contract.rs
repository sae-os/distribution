use crate::user_startinfo::{AT_ENTRY, AT_PAGESZ, AT_SYSINFO_EHDR, StartInfo, c_string, entry};
#[test]
fn start_info_reads_what_the_kernel_builds() {
    // Build a real initial stack, at a real host address, with the kernel's
    // builder, then parse it the way a program's _start does.
    let mut memory = vec![0u64; 1024];
    // The stack holds plain addresses into this buffer, as the kernel's
    // does; expose its provenance so they can be followed.
    let top = memory.as_mut_ptr().expose_provenance() as u64 + 1024 * 8;
    let built = crate::exec_stack::build(
        top,
        &["prog", "-v"],
        &["HOME=/", "PATH=/bin"],
        &[
            (AT_PAGESZ, 4096),
            (AT_ENTRY, 0x401000),
            (AT_SYSINFO_EHDR, 0x7fff_ffff_c000),
        ],
        [9; 16],
        8192,
    )
    .unwrap();
    let start =
        std::ptr::with_exposed_provenance_mut::<u8>((top - built.bytes.len() as u64) as usize);
    unsafe {
        std::ptr::copy_nonoverlapping(built.bytes.as_ptr(), start, built.bytes.len());
        let stack = std::ptr::with_exposed_provenance::<u64>(built.stack_pointer as usize);
        let info = StartInfo::from_stack(stack);
        assert_eq!(info.argc, 2);
        assert_eq!(c_string(entry(info.argv, 0)), b"prog");
        assert_eq!(c_string(entry(info.argv, 1)), b"-v");
        assert!(entry(info.argv, 2).is_null());
        assert_eq!(c_string(entry(info.envp, 1)), b"PATH=/bin");
        assert_eq!(info.aux(AT_ENTRY), Some(0x401000));
        assert_eq!(info.aux(AT_PAGESZ), Some(4096));
        assert_eq!(info.aux(AT_SYSINFO_EHDR), Some(0x7fff_ffff_c000));
        assert_eq!(info.aux(12345), None);
    }
    drop(memory);
}
