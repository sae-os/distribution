//! The kernel log from ring 3: `/dev/kmsg`, `/proc/kmsg`, `syslog(2)`, who
//! may use them, and `/bin/dmesg`.
use alloc::string::String;
use libsaeos::descriptor::{PollFd, pipe, poll};
use libsaeos::io::File;
use libsaeos::process::{self, Fork};
use libsaeos::{Errno, Result, fs, klog, raw, sysctl, time};

const RESTRICT: &str = "kernel.dmesg_restrict";
const POLLIN: i16 = 1;

fn syslog(action: u64, buffer: &mut [u8]) -> i64 {
    unsafe {
        raw::syscall3(
            raw::nr::SYSLOG,
            action,
            buffer.as_mut_ptr() as u64,
            buffer.len() as u64,
        )
    }
}

fn contains(mut reader: klog::Reader, text: &str) -> Result<bool> {
    while let Some(record) = reader.next_record()? {
        if record.text == text {
            return Ok(true);
        }
    }
    Ok(false)
}

/// Run `child` in a new process; its exit code must be 0.
fn in_child(child: impl FnOnce() -> Result<()>) -> Result<()> {
    match process::fork()? {
        Fork::Child => {
            child().unwrap();
            process::exit(0)
        }
        Fork::Parent(pid) => {
            assert!(process::wait(Some(pid))?.1.success());
            Ok(())
        }
    }
}

/// What uid 1000 may do. Files it cannot open at all give EACCES.
fn unprivileged(restricted: bool) -> Result<()> {
    process::set_uid(1000)?;
    let mut buffer = [0; 256];
    for action in 0..=10 {
        let allowed = !restricted && matches!(action, 3 | 10);
        assert_eq!(syslog(action, &mut buffer) >= 0, allowed, "action {action}");
    }
    let reader = klog::Reader::open(false);
    if restricted {
        assert!(matches!(reader, Err(Errno::EPERM)));
    } else {
        assert!(contains(reader?, "usertest: hello")?);
    }
    assert!(matches!(
        File::open_read_write("/dev/kmsg"),
        Err(Errno::EACCES)
    ));
    assert!(matches!(File::open("/proc/kmsg"), Err(Errno::EACCES)));
    assert!(klog::clear().is_err() && klog::set_console_level(1).is_err());
    Ok(())
}

fn permissions() -> Result<()> {
    in_child(|| unprivileged(false))?;
    let value = match sysctl::read(RESTRICT) {
        // This kernel is built without sysctl.
        Err(Errno::ENOENT) => return Ok(()),
        value => value?,
    };
    assert_eq!(value, "0\n");
    // Opened before the restriction: stays readable, as in Linux.
    let mut early = klog::Reader::open(false)?;
    sysctl::write(RESTRICT, "1")?;
    in_child(|| unprivileged(true))?;
    in_child(|| {
        process::set_uid(1000)?;
        assert!(early.next_record()?.is_some());
        assert_eq!(sysctl::write(RESTRICT, "0"), Err(Errno::EACCES));
        Ok(())
    })?;
    assert!(contains(klog::Reader::open(false)?, "usertest: hello")?);
    assert_eq!(sysctl::write(RESTRICT, "2"), Err(Errno::EINVAL));
    sysctl::write(RESTRICT, "0")?;

    assert_eq!(sysctl::read("kernel.printk")?, "7\t4\t1\t7\n");
    klog::set_console_level(5)?;
    assert_eq!(sysctl::read("kernel.printk")?, "5\t4\t1\t7\n");
    sysctl::write("kernel.printk", "7 4 1 7")?;
    for bad in ["7 9", "7 4 0 7", "7 4 1 7 1", "x"] {
        assert_eq!(sysctl::write("kernel.printk", bad), Err(Errno::EINVAL));
    }
    Ok(())
}

/// A blocked reader and a blocked poll both see a message written later.
fn waiting() -> Result<()> {
    let mut log = File::open_nonblocking("/dev/kmsg")?;
    log.seek(libsaeos::io::SeekFrom::End(0))?;
    let mut entries = [PollFd {
        fd: log.fd() as i32,
        events: POLLIN,
        revents: 0,
    }];
    assert_eq!(poll(&mut entries, 0)?, 0);
    let [ready, signal] = pipe(0)?;
    let child = match process::fork()? {
        Fork::Child => {
            let mut follow = klog::Reader::open(true).unwrap();
            raw::write(signal, b"x");
            while follow.next_record().unwrap().unwrap().text != "usertest: wake up" {}
            process::exit(0)
        }
        Fork::Parent(pid) => pid,
    };
    raw::read(ready, &mut [0]);
    let writer = match process::fork()? {
        Fork::Child => {
            time::sleep(50_000_000);
            fs::write("/dev/kmsg", b"<6>usertest: wake up\n").unwrap();
            process::exit(0)
        }
        Fork::Parent(pid) => pid,
    };
    assert_eq!(poll(&mut entries, 5_000)?, 1);
    assert_eq!(entries[0].revents, POLLIN);
    for pid in [writer, child] {
        assert!(process::wait(Some(pid))?.1.success());
    }
    raw::close(ready);
    raw::close(signal);
    Ok(())
}

fn syslog_calls() -> Result<()> {
    let mut buffer = [0; 4096];
    assert_eq!(syslog(10, &mut []), 128 * 1024);
    assert_eq!(syslog(11, &mut buffer), -22);
    let bad = unsafe { raw::syscall3(raw::nr::SYSLOG, 3, 0x7000_0000_0000, 100) };
    assert_eq!(bad, -14);
    // Empty the queue; then only a new message is left.
    let mut queue = File::open_nonblocking("/proc/kmsg")?;
    while queue.read(&mut buffer).is_ok() {}
    assert_eq!(syslog(9, &mut []), 0);
    fs::write("/dev/kmsg", b"usertest: queued\n")?;
    assert!(syslog(9, &mut []) > 0);
    let count = syslog(2, &mut buffer) as usize;
    let text = String::from_utf8_lossy(&buffer[..count]);
    assert!(text.starts_with("<12>[") && text.ends_with("] usertest: queued\n"));
    assert_eq!(queue.read(&mut buffer), Err(Errno::EAGAIN));
    Ok(())
}

fn dmesg(arguments: &[&str]) -> Result<(String, Option<i32>)> {
    let [read, write] = pipe(0)?;
    match process::fork()? {
        Fork::Child => {
            raw::dup2(write, 1);
            raw::close(read);
            raw::close(write);
            process::exec_inherit("/bin/dmesg", arguments);
            process::exit(99)
        }
        Fork::Parent(pid) => {
            raw::close(write);
            let mut output = String::new();
            let mut buffer = [0; 1024];
            loop {
                let count = raw::read(read, &mut buffer);
                if count <= 0 {
                    break;
                }
                output.push_str(&String::from_utf8_lossy(&buffer[..count as usize]));
            }
            raw::close(read);
            Ok((output, process::wait(Some(pid))?.1.code()))
        }
    }
}

fn program() -> Result<()> {
    let (output, code) = dmesg(&["dmesg"])?;
    assert_eq!(code, Some(0));
    let line = output
        .lines()
        .find(|line| line.ends_with("] usertest: hello"))
        .unwrap();
    // [    5.140900] [      T1] text
    assert_eq!((&line[..1], &line[6..7], &line[13..16]), ("[", ".", "] ["));
    assert_eq!(&line[24..], "] usertest: hello");
    assert_eq!(dmesg(&["dmesg", "-n", "9"])?.1, Some(1));
    assert_eq!(dmesg(&["dmesg", "-n", "7"])?.1, Some(0));
    assert_eq!(dmesg(&["dmesg", "-C"])?, (String::new(), Some(0)));
    assert!(!dmesg(&["dmesg"])?.0.contains("usertest: hello"));
    Ok(())
}

pub fn run() {
    fs::write("/dev/kmsg", b"<5>usertest: hello\n").expect("write to /dev/kmsg");
    permissions().expect("kernel log permissions");
    waiting().expect("waiting for kernel messages");
    syslog_calls().expect("syslog");
    program().expect("dmesg");
    libsaeos::println!("usertest: kernel log PASS");
}
