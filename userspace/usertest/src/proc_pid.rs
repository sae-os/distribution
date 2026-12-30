//! Process and thread numbers, and `/proc/<pid>`, from ring 3.
use alloc::format;
use alloc::string::String;
use alloc::sync::Arc;
use alloc::vec::Vec;
use core::sync::atomic::{AtomicU32, Ordering};
use libsaeos::descriptor::pipe;
use libsaeos::io::{File, SeekFrom};
use libsaeos::process::{self, Fork};
use libsaeos::{Args, Errno, Result, fs, sysctl, thread, time};

const PID_MAX: &str = "kernel.pid_max";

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

/// `usertest check-pid N`: this process and its only thread are both N.
pub fn check_pid(args: &Args) -> i32 {
    let expected = args
        .get(2)
        .and_then(|text| core::str::from_utf8(text).ok()?.parse().ok());
    let same = expected == Some(process::id()) && expected == Some(thread::current_tid());
    i32::from(!same)
}

/// The first thread has the number of its process, also after `fork` and
/// after `execve` in another thread, whether the first thread still runs or
/// has already exited.
fn first_thread_has_the_pid() -> Result<()> {
    assert_eq!(process::id(), thread::current_tid());
    in_child(|| {
        assert_eq!(process::id(), thread::current_tid());
        Ok(())
    })?;
    for first_exits in [false, true] {
        in_child(|| {
            let never = Arc::new(AtomicU32::new(0));
            thread::spawn(|| {
                let pid = process::id();
                assert_ne!(pid, thread::current_tid());
                let pid = alloc::format!("{pid}");
                let path = "/test/bin/usertest";
                process::exec_inherit(path, &["usertest", "check-pid", &pid]);
                process::exit(1)
            })?;
            if first_exits {
                libsaeos::raw::exit_thread(0);
            }
            loop {
                let _ = libsaeos::futex_wait(&never, never.load(Ordering::Relaxed), None);
            }
        })?;
    }
    Ok(())
}

/// With only the numbers 300 to 309: they wrap around, are never handed out
/// twice at once, and `fork` fails once all are taken.
fn few_numbers() -> Result<()> {
    let old = match sysctl::read(PID_MAX) {
        // This kernel is built without sysctl.
        Err(Errno::ENOENT) => return Ok(()),
        value => value?,
    };
    assert_eq!(sysctl::write(PID_MAX, "300"), Err(Errno::EINVAL));
    sysctl::write(PID_MAX, "310")?;

    // The first pass still uses the numbers below 300.
    let mut last = 0;
    while last < 300 {
        last = match process::fork()? {
            Fork::Child => process::exit(0),
            Fork::Parent(pid) => process::wait(Some(pid))?.0,
        };
    }
    for _ in 0..25 {
        in_child(|| {
            assert!((300..310).contains(&process::id()));
            Ok(())
        })?;
    }

    let [wait, release] = pipe(0)?;
    let mut children = Vec::new();
    let error = loop {
        match process::fork() {
            Ok(Fork::Child) => {
                libsaeos::close(release);
                libsaeos::read(wait, &mut [0]);
                process::exit(0)
            }
            Ok(Fork::Parent(pid)) => {
                assert!((300..310).contains(&pid) && !children.contains(&pid));
                children.push(pid);
            }
            Err(error) => break error,
        }
    };
    assert_eq!((error, children.len()), (Errno::EAGAIN, 10));
    assert!(thread::spawn(|| ()).is_err());
    libsaeos::close(release);
    libsaeos::close(wait);
    for pid in children {
        assert!(process::wait(Some(pid))?.1.success());
    }
    reused_number()?;
    sysctl::write(PID_MAX, old.trim())
}

/// The fields of a `stat` file from the state on, so that index 0 is field 3
/// of proc(5).
fn stat_fields(path: &str) -> Result<Vec<String>> {
    let text = fs::read_to_string(path)?;
    let (_, fields) = text.rsplit_once(") ").ok_or(Errno::EINVAL)?;
    Ok(fields.split_whitespace().map(String::from).collect())
}

fn status_field(path: &str, name: &str) -> Result<String> {
    let text = fs::read_to_string(path)?;
    let value = text
        .lines()
        .find_map(|line| line.strip_prefix(name)?.strip_prefix(":\t"))
        .ok_or(Errno::ENOENT)?;
    Ok(String::from(value.trim()))
}

fn listed(path: &str) -> Result<Vec<String>> {
    Ok(fs::read_dir(path)?
        .into_iter()
        .map(|entry| entry.name)
        .collect())
}

/// What a process can read about itself.
fn own_files() -> Result<()> {
    let pid = process::id();
    assert_eq!(fs::readlink("/proc/self")?, format!("{pid}"));
    assert_eq!(
        fs::readlink("/proc/thread-self")?,
        format!("{pid}/task/{pid}")
    );
    let directory = format!("/proc/{pid}");
    let cmdline = fs::read(&format!("{directory}/cmdline"))?;
    assert!(cmdline.starts_with(b"/test/bin/usertest\0"));
    assert_eq!(fs::read_to_string("/proc/self/comm")?, "usertest\n");

    let text = fs::read_to_string("/proc/self/stat")?;
    assert!(text.starts_with(&format!("{pid} (usertest) R ")), "{text}");
    let stat = stat_fields("/proc/self/stat")?;
    assert_eq!(stat.len(), 50);
    assert_eq!(stat[1], format!("{}", process::parent_id()));
    assert_eq!(stat[2], format!("{}", process::getpgid(0)?));
    assert_eq!(stat[3], format!("{}", process::getsid(0)?));
    assert_eq!(stat[17], "1", "threads");
    let (bytes, resident): (u64, u64) = (stat[20].parse().unwrap(), stat[21].parse().unwrap());
    assert!(resident > 0 && bytes / 4096 > resident);
    let statm = fs::read_to_string("/proc/self/statm")?;
    assert!(statm.starts_with(&format!("{} ", bytes / 4096)), "{statm}");

    let status = "/proc/self/status";
    assert_eq!(status_field(status, "Name")?, "usertest");
    assert_eq!(status_field(status, "Pid")?, format!("{pid}"));
    assert_eq!(status_field(status, "Uid")?, "0\t0\t0\t0");
    assert_eq!(status_field(status, "Kthread")?, "0");

    // A small buffer still gets one consistent text.
    let mut file = File::open(status)?;
    let (mut pieces, mut byte) = (Vec::new(), [0]);
    while file.read(&mut byte)? == 1 {
        pieces.push(byte[0]);
    }
    assert!(pieces.ends_with(b"\n") && pieces.starts_with(b"Name:\tusertest\n"));
    file.seek(SeekFrom::Start(0))?;
    assert_eq!(file.read(&mut byte)?, 1);

    for missing in ["0", "01", "+1", "-1", "999999999", "x"] {
        assert_eq!(
            fs::read_dir(&format!("/proc/{missing}")).err(),
            Some(Errno::ENOENT)
        );
    }
    let mut writable = File::open_read_write("/proc/self/stat")?;
    assert_eq!(writable.write(b"1"), Err(Errno::EINVAL));
    Ok(())
}

/// The listing has every process once, in order, with its real parent.
fn listing() -> Result<()> {
    let names = listed("/proc")?;
    assert!(names.iter().any(|name| name == "self") && names.iter().any(|name| name == "meminfo"));
    let numbers: Vec<u64> = names.iter().filter_map(|name| name.parse().ok()).collect();
    assert!(numbers.is_sorted() && numbers.contains(&1) && numbers.contains(&process::id()));
    let mut kernel_tasks = 0;
    for number in numbers {
        if status_field(&format!("/proc/{number}/status"), "Kthread")? == "1" {
            kernel_tasks += 1;
            assert!(fs::read(&format!("/proc/{number}/cmdline"))?.is_empty());
            assert_eq!(stat_fields(&format!("/proc/{number}/stat"))?[20], "0");
        }
    }
    assert!(kernel_tasks > 0);
    Ok(())
}

fn threads() -> Result<()> {
    let pid = process::id();
    let stop = Arc::new(AtomicU32::new(0));
    let seen = stop.clone();
    let handle = thread::spawn(move || {
        let tid = thread::current_tid();
        let link = fs::readlink("/proc/thread-self").unwrap();
        assert_eq!(link, format!("{}/task/{tid}", process::id()));
        while seen.load(Ordering::Acquire) == 0 {
            let _ = libsaeos::futex_wait(&seen, 0, None);
        }
    })?;
    let tid = handle.tid();
    assert_eq!(
        listed("/proc/self/task")?,
        [format!("{pid}"), format!("{tid}")]
    );
    assert_eq!(status_field("/proc/self/status", "Threads")?, "2");
    // A thread can be named in /proc, but is not listed there.
    let by_number = format!("/proc/{tid}/status");
    assert_eq!(status_field(&by_number, "Tgid")?, format!("{pid}"));
    assert_eq!(status_field(&by_number, "Pid")?, format!("{tid}"));
    assert!(!listed("/proc")?.contains(&format!("{tid}")));
    let mut held = File::open(&format!("/proc/self/task/{tid}/stat"))?;
    assert!(held.read(&mut [0; 8])? > 0);

    stop.store(1, Ordering::Release);
    libsaeos::futex_wake(&stop, 1);
    handle.join();
    // The kernel removes the thread a moment after the join.
    held.seek(SeekFrom::Start(0))?;
    while held.read(&mut [0; 8]) != Err(Errno::ESRCH) {
        time::sleep(time::NANOS_PER_MILLISECOND);
        held.seek(SeekFrom::Start(0))?;
    }
    assert_eq!(listed("/proc/self/task")?, [format!("{pid}")]);
    Ok(())
}

/// A child that sleeps, stops, burns CPU time and becomes a zombie.
fn states() -> Result<()> {
    let [wait, release] = pipe(0)?;
    let Fork::Parent(pid) = process::fork()? else {
        libsaeos::close(release);
        libsaeos::read(wait, &mut [0]);
        // The parent's polling can take most of a single CPU meanwhile.
        let start = time::now();
        while time::now() - start < 200_000_000 {
            core::hint::spin_loop();
        }
        process::exit(3)
    };
    libsaeos::close(wait);
    let path = format!("/proc/{pid}/stat");
    let wait_for = |state: &str| -> Result<Vec<String>> {
        loop {
            let fields = stat_fields(&path)?;
            if fields[0] == state {
                return Ok(fields);
            }
            time::sleep(time::NANOS_PER_MILLISECOND);
        }
    };
    wait_for("S")?;
    process::kill(pid as i64, 19)?;
    wait_for("T")?;
    process::kill(pid as i64, 18)?;
    libsaeos::close(release);
    let mut held = File::open(&path)?;
    let zombie = wait_for("Z")?;
    let ticks = |field: usize| zombie[field].parse::<u64>().unwrap();
    assert!((3..100).contains(&(ticks(11) + ticks(12))), "{zombie:?}");
    assert_eq!((ticks(20), ticks(21)), (0, 0), "a zombie has no memory");
    assert!(fs::read(&format!("/proc/{pid}/cmdline"))?.is_empty());
    assert_eq!(
        fs::read_to_string(&format!("/proc/{pid}/comm"))?,
        "usertest\n"
    );
    assert_eq!(process::wait(Some(pid))?.1.code(), Some(3));

    // Gone: the open file knows, and a new process does not revive it.
    assert_eq!(held.read(&mut [0; 8]), Err(Errno::ESRCH));
    assert_eq!(fs::read(&path).err(), Some(Errno::ENOENT));
    Ok(())
}

/// `usertest wait-for-input`: exits once standard input is at its end.
pub fn wait_for_input() -> i32 {
    libsaeos::write(1, b"!");
    libsaeos::read(0, &mut [0]);
    0
}

/// `cwd`, `exe` and `fd/` lead to the objects themselves.
fn links() -> Result<()> {
    const FILE: &str = "/proc-pid-link";
    assert_eq!(fs::readlink("/proc/self/exe")?, "/test/bin/usertest");
    assert_eq!(
        fs::metadata("/proc/self/exe")?.inode,
        fs::metadata("/test/bin/usertest")?.inode
    );
    assert!(fs::readlink("/proc/self/cwd")?.starts_with('/'));
    assert_eq!(fs::readlink("/proc/1/fd/999").err(), Some(Errno::ENOENT));

    fs::write(FILE, b"kept")?;
    let mut file = File::open(FILE)?;
    let link = format!("/proc/self/fd/{}", file.fd());
    assert_eq!(fs::readlink(&link)?, FILE);
    assert!(listed("/proc/self/fd")?.contains(&format!("{}", file.fd())));
    // Another open file: with its own offset, and by itself writable.
    assert_eq!(file.read(&mut [0; 2])?, 2);
    assert_eq!(fs::read(&link)?, b"kept");
    fs::write(&link, b"changed")?;
    assert_eq!(fs::read(FILE)?, b"changed");
    fs::remove_file(FILE)?;
    assert_eq!(fs::readlink(&link)?, format!("{FILE} (deleted)"));
    assert_eq!(fs::read(&link)?, b"changed");
    // A new file with the old name is a different one.
    fs::write(FILE, b"new")?;
    assert_eq!(fs::readlink(&link)?, format!("{FILE} (deleted)"));
    assert_eq!(fs::read(&link)?, b"changed");
    fs::remove_file(FILE)?;
    drop(file);
    assert_eq!(fs::read(&link).err(), Some(Errno::ENOENT));

    // Pipes have a name, and both ends the same one.
    let [read, write] = pipe(0)?;
    let ends = [read, write].map(|fd| format!("/proc/self/fd/{fd}"));
    let name = fs::readlink(&ends[0])?;
    assert!(name.starts_with("pipe:[") && name.ends_with(']'), "{name}");
    assert_eq!(fs::readlink(&ends[1])?, name);
    assert_eq!(File::open(&ends[0]).err(), Some(Errno::ENXIO));
    libsaeos::close(read);
    libsaeos::close(write);

    // Through a directory, also upwards.
    fs::create_dir("/proc-pid")?;
    fs::symlink("../proc-pid/file", "/proc-pid/up")?;
    fs::write("/proc-pid/file", b"up")?;
    let directory = File::open("/proc-pid")?;
    let up = format!("/proc/self/fd/{}/up", directory.fd());
    assert_eq!(fs::read(&up)?, b"up");
    fs::remove_file("/proc-pid/up")?;
    fs::remove_file("/proc-pid/file")?;
    // Replaced by a link to itself: an error, not an endless loop.
    fs::remove_dir("/proc-pid")?;
    fs::symlink(&format!("/proc/self/fd/{}/x", directory.fd()), "/proc-pid")?;
    assert!(fs::read(&up).is_err());
    fs::remove_file("/proc-pid")
}

fn maps() -> Result<()> {
    let text = fs::read_to_string("/proc/self/maps")?;
    let here = maps as *const () as usize as u64;
    let local = 0u8;
    let find = |address: u64| {
        text.lines()
            .find(|line| {
                let (start, rest) = line.split_once('-').unwrap();
                let (end, _) = rest.split_once(' ').unwrap();
                let number = |text| u64::from_str_radix(text, 16).unwrap();
                (number(start)..number(end)).contains(&address)
            })
            .unwrap()
    };
    let code = find(here);
    assert!(
        code.contains(" r-xp ") && code.ends_with(" /test/bin/usertest"),
        "{code}"
    );
    let inode = fs::metadata("/test/bin/usertest")?.inode;
    assert_eq!(code.split_whitespace().nth(4), Some(&*format!("{inode}")));
    let stack = find(&raw const local as u64);
    assert!(
        stack.contains(" rw-p ") && stack.ends_with(" [stack]"),
        "{stack}"
    );
    Ok(())
}

/// Everyone may see that a process exists, but only its user and root what it
/// uses, and only root if it changed its user.
fn other_users() -> Result<()> {
    const FILES: [&str; 4] = ["cwd", "exe", "fd", "maps"];
    /// The results of looking at `pid` as `uid`.
    fn look(pid: u64, uid: u32) -> Result<bool> {
        let as_user = |uid| -> Result<bool> {
            process::set_groups(&[])?;
            process::set_gid(uid)?;
            process::set_uid(uid)?;
            for open in ["stat", "status", "statm", "cmdline", "comm"] {
                fs::read(&format!("/proc/{pid}/{open}"))?;
            }
            let results = FILES.map(|name| {
                let path = format!("/proc/{pid}/{name}");
                match name {
                    "fd" => fs::read_dir(&path).map(|_| ()),
                    "maps" => fs::read(&path).map(|_| ()),
                    _ => fs::readlink(&path).map(|_| ()),
                }
            });
            assert!(
                results.iter().all(|result| *result == results[0]),
                "{results:?}"
            );
            match results[0] {
                Ok(()) => Ok(true),
                Err(Errno::EACCES) => Ok(false),
                Err(error) => Err(error),
            }
        };
        match process::fork()? {
            Fork::Child => process::exit(if as_user(uid).unwrap() { 1 } else { 2 }),
            Fork::Parent(child) => match process::wait(Some(child))?.1.code() {
                Some(1) => Ok(true),
                Some(2) => Ok(false),
                _ => Err(Errno::EINVAL),
            },
        }
    }

    for executes in [true, false] {
        let [input, release] = pipe(0)?;
        let [ready, output] = pipe(0)?;
        let Fork::Parent(pid) = process::fork()? else {
            libsaeos::close(release);
            process::set_groups(&[])?;
            process::set_gid(1000)?;
            process::set_uid(1000)?;
            libsaeos::raw::dup2(input, 0);
            libsaeos::raw::dup2(output, 1);
            if executes {
                process::exec_inherit("/test/bin/usertest", &["usertest", "wait-for-input"]);
                process::exit(1);
            }
            // Still sees itself.
            for name in ["cwd", "exe", "fd/0"] {
                fs::readlink(&format!("/proc/self/{name}")).unwrap();
            }
            process::exit(wait_for_input())
        };
        libsaeos::close(input);
        libsaeos::close(output);
        assert_eq!(libsaeos::read(ready, &mut [0]), 1);
        assert!(look(pid, 0)?);
        assert_eq!(look(pid, 1000)?, executes);
        assert!(!look(pid, 1001)?);
        libsaeos::close(release);
        libsaeos::close(ready);
        assert!(process::wait(Some(pid))?.1.success());
    }
    Ok(())
}

/// `/proc/uptime`, `/proc/stat` and `/proc/loadavg`.
fn system() -> Result<()> {
    let seconds = |text: &str| text.parse::<f64>().unwrap();
    let text = fs::read_to_string("/proc/uptime")?;
    let (up, idle) = text.trim_end().split_once(' ').unwrap();
    let own = stat_fields("/proc/self/stat")?[19].parse::<u64>().unwrap() as f64 / 100.0;
    assert!(own <= seconds(up) && seconds(idle) >= 0.0, "{own} {text}");

    let before = fs::read_to_string("/proc/stat")?;
    let start = time::now();
    while time::now() - start < 50 * time::NANOS_PER_MILLISECOND {
        core::hint::spin_loop();
    }
    let after = fs::read_to_string("/proc/stat")?;
    let user = |text: &str| -> u64 {
        let line = text.lines().next().unwrap();
        assert!(line.starts_with("cpu  ") && line.split_whitespace().count() == 11);
        line.split_whitespace().nth(1).unwrap().parse().unwrap()
    };
    assert!(user(&after) >= user(&before) + 2, "{before}{after}");
    for name in ["cpu0 ", "ctxt ", "btime ", "processes ", "procs_running "] {
        assert!(after.lines().any(|line| line.starts_with(name)), "{name}");
    }

    let load = fs::read_to_string("/proc/loadavg")?;
    let fields: Vec<&str> = load.split_whitespace().collect();
    assert_eq!(fields.len(), 5);
    assert!(fields[..3].iter().all(|average| seconds(average) >= 0.0));
    let (runnable, all) = fields[3].split_once('/').unwrap();
    let count = |text: &str| text.parse::<u64>().unwrap();
    assert!(count(runnable) >= 1 && count(all) > count(runnable));
    assert!(count(fields[4]) >= process::id());
    Ok(())
}

/// Forks, threads, `execve` and exits on several CPUs while everything in
/// `/proc` is read; afterwards all memory is free again.
fn busy() -> Result<()> {
    let churn = |rounds: u32| -> Result<()> {
        for round in 0..rounds {
            let Fork::Parent(pid) = process::fork()? else {
                if round % 4 == 0 {
                    let never = Arc::new(AtomicU32::new(0));
                    thread::spawn(move || {
                        let _ = libsaeos::futex_wait(&never, 0, None);
                    })
                    .unwrap();
                }
                if round % 8 == 1 {
                    process::exec_inherit("/test/bin/usertest", &["usertest", "check-pid", "0"]);
                }
                process::exit(1)
            };
            process::wait(Some(pid))?;
        }
        Ok(())
    };
    let read_all = || -> Result<usize> {
        let mut found = 0;
        for name in listed("/proc")? {
            if name.parse::<u64>().is_err() {
                continue;
            }
            for file in ["stat", "statm", "status", "cmdline", "comm", "maps"] {
                match fs::read(&format!("/proc/{name}/{file}")) {
                    Ok(_) => found += 1,
                    Err(Errno::ENOENT | Errno::ESRCH) => {}
                    Err(error) => return Err(error),
                }
            }
            for link in ["cwd", "exe"] {
                let _ = fs::readlink(&format!("/proc/{name}/{link}"));
            }
            for directory in ["fd", "task"] {
                for entry in listed(&format!("/proc/{name}/{directory}")).unwrap_or_default() {
                    let path = format!("/proc/{name}/{directory}/{entry}");
                    if directory == "fd" {
                        let _ = fs::readlink(&path);
                    } else {
                        let _ = fs::read(&format!("{path}/stat"));
                    }
                }
            }
        }
        Ok(found)
    };
    let free = || -> Result<i64> {
        let text = fs::read_to_string("/proc/meminfo")?;
        let line = text
            .lines()
            .find(|line| line.starts_with("MemFree"))
            .unwrap();
        Ok(line.split_whitespace().nth(1).unwrap().parse().unwrap())
    };
    let round = || -> Result<()> {
        let mut children = Vec::new();
        for _ in 0..3 {
            match process::fork()? {
                Fork::Child => {
                    churn(100).unwrap();
                    process::exit(0)
                }
                Fork::Parent(pid) => children.push(pid),
            }
        }
        for pid in children {
            loop {
                assert!(read_all()? > 0);
                if fs::read_to_string(&format!("/proc/{pid}/stat"))?.contains(") Z ") {
                    break;
                }
            }
            assert!(process::wait(Some(pid))?.1.success());
        }
        Ok(())
    };
    // The first round fills caches and grows tables.
    round()?;
    let before = free()?;
    for _ in 0..3 {
        round()?;
    }
    let lost = before - free()?;
    assert!(lost < 1024, "{lost} KiB lost in 900 processes");
    Ok(())
}

/// Files of processes that had number `n` say `ESRCH` when `n` is in use
/// again. Expects few numbers, see [`few_numbers`].
fn reused_number() -> Result<()> {
    let [wait, release] = pipe(0)?;
    let child = |release| -> Result<u64> {
        match process::fork()? {
            Fork::Child => {
                libsaeos::close(release);
                libsaeos::read(wait, &mut [0]);
                process::exit(0)
            }
            Fork::Parent(pid) => Ok(pid),
        }
    };
    let old = child(release)?;
    let mut held = File::open(&format!("/proc/{old}/stat"))?;
    assert!(held.read(&mut [0; 8])? > 0);
    process::kill(old as i64, 9)?;
    process::wait(Some(old))?;
    let mut others = Vec::new();
    while others.last() != Some(&old) {
        others.push(child(release)?);
        if others.len() == 10 {
            break;
        }
    }
    assert_eq!(others.last(), Some(&old));
    assert!(fs::read(&format!("/proc/{old}/stat")).is_ok());
    held.seek(SeekFrom::Start(0))?;
    assert_eq!(held.read(&mut [0; 8]), Err(Errno::ESRCH));
    libsaeos::close(release);
    libsaeos::close(wait);
    for pid in others {
        process::wait(Some(pid))?;
    }
    Ok(())
}

pub fn run() -> Result<()> {
    first_thread_has_the_pid()?;
    if fs::metadata("/proc").is_ok() {
        own_files()?;
        listing()?;
        threads()?;
        states()?;
        links()?;
        maps()?;
        other_users()?;
        system()?;
        busy()?;
    }
    few_numbers()
}
