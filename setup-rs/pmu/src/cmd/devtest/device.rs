//! The handhelds `pmu test` knows, and how a command or a copy reaches each: ssh (the G350, muOS; the
//! address, port and key from the porter's environment or ssh config, none built in) or adb (Knulli). Every command is run with a
//! timeout and decided on a marker it echoes (adb on Knulli returns no exit status: `echo
//! __PMU_RC=$?` is appended and read back); copies are rate-limited (USB network load once hung the
//! G350). On the porter's computer through pmu.sh, ssh and adb run there (port::host).
//! Over ssh a hold's commands and copies share one connection (ControlMaster, a socket of the hold's own:
//! PMU_TEST_MUX=0 for none): every ssh login on dArkOS starts systemd --user, a session D-Bus and
//! mpris-proxy, about 0.75 CPU-seconds in a burst (the coordinator's /proc/stat, 2026-11-30).
use std::path::Path;
use std::process::Command;

#[derive(Debug, Clone, PartialEq)]
pub enum Link {
    Ssh { target: String, port: Option<u16>, key: Option<String> },
    Adb { serial: Option<String> },
}

/// How a run starts on the handheld.
#[derive(Debug, Clone, Copy, PartialEq)]
pub enum Launch {
    /// through EmulationStation's own launch (dArkOS: perfmax / perfnorm), es.sh
    EsMenu,
    /// detached over adb, EmulationStation stopped for the run and started again (Knulli)
    AdbStopEs,
    /// detached over ssh inside muOS's game mode (/mnt/mmc/uatest/muos-game.sh start / stop)
    MuosGameMode,
}

#[derive(Debug, Clone)]
pub struct Device {
    /// ssh's ControlPath for the hold's one connection (None: a login a command)
    pub mux: Option<String>,
    pub name: &'static str,
    /// the devlock name (DEVLOCK_DEVICE)
    pub lock: &'static str,
    pub link: Link,
    /// the folder that holds every agent's test folder
    pub uatest: &'static str,
    pub launch: Launch,
}

/// The three handhelds (2026-11-29), each from the porter's environment (pmu.sh passes these on):
/// PMU_TEST_G350, PMU_TEST_MUOS (user@host[:port]; unset: ssh's own config for the host `g350` / `muos`),
/// PMU_TEST_KEY (an ssh key; unset: ssh's own config and agent), PMU_TEST_ADB_SERIAL. No address or key
/// is built in.
pub fn device(name: &str) -> Option<Device> {
    device_with(name, &|v| std::env::var(v).ok().filter(|s| !s.is_empty()))
}

fn device_with(name: &str, env: &dyn Fn(&str) -> Option<String>) -> Option<Device> {
    // (`~/` stays for the shell that runs ssh to expand: the porter's computer's home under pmu.sh)
    let key = env("PMU_TEST_KEY");
    let ssh = |v: &str, alias: &str| {
        let t = env(v).unwrap_or_else(|| alias.to_string());
        let (target, port) = match t.rsplit_once(':') {
            Some((h, p)) if p.parse::<u16>().is_ok() => (h.to_string(), p.parse().ok()),
            _ => (t, None),
        };
        Link::Ssh { target, port, key: key.clone() }
    };
    // (a socket of this pmu's own: another hold never shares or closes it, though under pmu.sh every pmu is a container's
    // pid 7 or so, hence the start time too; %C hashes host, port and user)
    static TOKEN: std::sync::OnceLock<u32> = std::sync::OnceLock::new();
    let token = TOKEN.get_or_init(|| std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.subsec_nanos() ^ d.as_secs() as u32).unwrap_or(0) % 1_000_000);
    let mux = match env("PMU_TEST_MUX").as_deref() {
        Some("0") => None,
        _ => Some(format!("~/.ssh/pmu-{}-{token}-%C", std::process::id())),
    };
    Some(match name {
        "g350" => Device { mux: mux.clone(), name: "g350", lock: "g350", link: ssh("PMU_TEST_G350", "g350"), uatest: "/roms/uatest", launch: Launch::EsMenu },
        "muos" => Device {
            mux: mux.clone(),
            name: "muos",
            lock: "muos",
            link: ssh("PMU_TEST_MUOS", "muos"),
            uatest: "/mnt/mmc/uatest",
            launch: Launch::MuosGameMode,
        },
        "knulli" => Device {
            mux: None,
            name: "knulli",
            lock: "knulli",
            link: Link::Adb { serial: env("PMU_TEST_ADB_SERIAL") },
            uatest: "/userdata/roms/uatest",
            launch: Launch::AdbStopEs,
        },
        _ => return None,
    })
}

/// A command line that ends the program after `secs` (POSIX sh: no `timeout` on macOS).
pub fn with_timeout(argv: &[String], secs: u64) -> Command {
    let q: Vec<String> = argv.iter().map(|a| sh_quote(a)).collect();
    let script = format!(
        "{} & p=$!; ( trap 'kill $s 2>/dev/null; exit 0' TERM; sleep {secs} & s=$!; wait $s; kill -9 $p 2>/dev/null ) >/dev/null 2>&1 & w=$!; wait $p; rc=$?; kill $w 2>/dev/null; exit $rc",
        q.join(" ")
    );
    let mut c = Command::new("/bin/sh");
    c.arg("-c").arg(script).stdin(std::process::Stdio::null());
    c
}

pub fn sh_quote(s: &str) -> String {
    let safe = |t: &str| t.bytes().all(|b| b.is_ascii_alphanumeric() || b"@%+=:,./_-".contains(&b));
    if let Some(rest) = s.strip_prefix("~/") {
        if safe(rest) {
            return s.to_string(); // (a home-relative path: the shell expands it)
        }
    }
    if !s.is_empty() && s.bytes().all(|b| b.is_ascii_alphanumeric() || b"@%+=:,./_-".contains(&b)) {
        s.to_string()
    } else {
        format!("'{}'", s.replace('\'', "'\"'\"'"))
    }
}

pub const RC_MARK: &str = "__PMU_RC=";

/// The output of a marked command: its text without the marker line, and the status the marker
/// carries (None: the marker never came back, the command did not finish there).
pub fn read_marked(out: &str) -> (String, Option<i32>) {
    let mut rc = None;
    let mut text = Vec::new();
    for l in out.split('\n') {
        let l = l.strip_suffix('\r').unwrap_or(l);
        if let Some(v) = l.strip_prefix(RC_MARK) {
            rc = v.trim().parse().ok();
        } else {
            text.push(l);
        }
    }
    while text.last() == Some(&"") {
        text.pop();
    }
    (text.join("\n"), rc)
}

impl Device {
    fn ssh_base(&self, scp: bool) -> Vec<String> {
        let Link::Ssh { port, key, .. } = &self.link else { unreachable!() };
        let mut v: Vec<String> = vec![if scp { "scp" } else { "ssh" }.into()];
        if scp {
            v.push("-q".into());
        }
        if let Some(k) = key {
            for o in ["-i", k, "-o", "IdentitiesOnly=yes"] {
                v.push(o.to_string());
            }
        }
        for o in ["-o", "ConnectTimeout=10", "-o", "ServerAliveInterval=10", "-o", "ServerAliveCountMax=3", "-o", "BatchMode=yes"] {
            v.push(o.to_string());
        }
        if let Some(cp) = &self.mux {
            // (the first command opens it, the rest ride on it; it ends with close() or after an idle hour)
            for o in ["-o".to_string(), "ControlMaster=auto".into(), "-o".into(), format!("ControlPath={cp}"), "-o".into(), "ControlPersist=3600".into()] {
                v.push(o);
            }
        }
        if let Some(p) = port {
            v.push(if scp { "-P" } else { "-p" }.into());
            v.push(p.to_string());
        }
        v
    }

    /// The argv that runs one shell line there, its status echoed as a marker.
    pub fn shell_argv(&self, line: &str) -> Vec<String> {
        let marked = format!("{line}\necho {RC_MARK}$?");
        match &self.link {
            Link::Ssh { target, .. } => {
                let mut v = self.ssh_base(false);
                v.push(target.clone());
                v.push(marked);
                v
            }
            Link::Adb { serial } => {
                let mut v = vec!["adb".to_string()];
                if let Some(s) = serial {
                    v.push("-s".into());
                    v.push(s.clone());
                }
                v.push("shell".into());
                v.push(marked);
                v
            }
        }
    }

    /// The argv that copies local files into a folder there, at most `kbit` kbit/s over ssh (adb
    /// pushes one file at a time, its own pace).
    pub fn copy_argv(&self, srcs: &[String], dst: &str, kbit: u32) -> Vec<String> {
        match &self.link {
            Link::Ssh { target, .. } => {
                let mut v = self.ssh_base(true);
                v.extend(["-r".to_string(), "-l".into(), kbit.to_string()]);
                v.extend(srcs.iter().cloned());
                v.push(format!("{target}:{dst}/"));
                v
            }
            Link::Adb { serial } => {
                let mut v = vec!["adb".to_string()];
                if let Some(s) = serial {
                    v.extend(["-s".to_string(), s.clone()]);
                }
                v.push("push".into());
                v.extend(srcs.iter().cloned());
                v.push(format!("{dst}/"));
                v
            }
        }
    }

    /// The argv that copies files from there into a local folder.
    pub fn fetch_argv(&self, src: &str, dst: &Path) -> Vec<String> {
        match &self.link {
            Link::Ssh { target, .. } => {
                let mut v = self.ssh_base(true);
                v.push(format!("{target}:{src}"));
                v.push(dst.display().to_string());
                v
            }
            Link::Adb { serial } => {
                let mut v = vec!["adb".to_string()];
                if let Some(s) = serial {
                    v.extend(["-s".to_string(), s.clone()]);
                }
                v.extend(["pull".to_string(), src.to_string(), dst.display().to_string()]);
                v
            }
        }
    }

    /// Runs one shell line there: (its output, its status), within `secs`.
    pub fn sh(&self, line: &str, secs: u64) -> Result<(String, i32), String> {
        let o = port::host::output(&mut with_timeout(&self.shell_argv(line), secs)).map_err(|e| format!("{}: {e}", self.name))?;
        let (text, rc) = read_marked(&String::from_utf8_lossy(&o.stdout));
        match rc {
            Some(rc) => Ok((text, rc)),
            None => Err(format!(
                "{}: no answer within {secs} s ({}){}",
                self.name,
                clip(line, 60),
                String::from_utf8_lossy(&o.stderr).lines().last().map(|l| format!(": {l}")).unwrap_or_default()
            )),
        }
    }

    /// `sh` that must succeed.
    pub fn ok(&self, line: &str, secs: u64) -> Result<String, String> {
        match self.sh(line, secs)? {
            (t, 0) => Ok(t),
            (t, rc) => Err(format!("{}: `{}` exited {rc}: {}", self.name, clip(line, 60), clip(&t, 300))),
        }
    }

    /// The argv that ends the hold's shared ssh connection (None: there is none).
    pub fn close_argv(&self) -> Option<Vec<String>> {
        let (Link::Ssh { target, .. }, Some(cp)) = (&self.link, &self.mux) else { return None };
        Some(vec!["ssh".into(), "-o".into(), format!("ControlPath={cp}"), "-O".into(), "exit".into(), target.clone()])
    }

    /// Ends the shared connection, if any (at the end of a hold).
    pub fn close(&self) {
        if let Some(a) = self.close_argv() {
            let _ = port::host::output(&mut with_timeout(&a, 20));
        }
    }

    pub fn run_local(&self, argv: &[String], secs: u64) -> Result<(), String> {
        let o = port::host::output(&mut with_timeout(argv, secs)).map_err(|e| format!("{}: {e}", argv[0]))?;
        if o.status.success() {
            Ok(())
        } else {
            Err(format!("{} failed ({}): {}", argv[0], o.status, String::from_utf8_lossy(&o.stderr).trim()))
        }
    }
}

pub fn clip(s: &str, n: usize) -> String {
    let s = s.replace('\n', " | ");
    if s.chars().count() <= n {
        s
    } else {
        s.chars().take(n).collect::<String>() + "..."
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A device under a made-up environment (the real one never decides a test).
    fn dev(name: &str) -> Device {
        device_with(name, &|v| match v {
            "PMU_TEST_G350" => Some("me@handheld:22".into()),
            "PMU_TEST_MUOS" => Some("root@localhost:2222".into()),
            "PMU_TEST_KEY" => Some("~/.ssh/k".into()),
            _ => None,
        })
        .unwrap()
    }

    #[test]
    fn devices_and_their_links() {
        let g = dev("g350");
        assert_eq!(g.launch, Launch::EsMenu);
        assert!(matches!(&g.link, Link::Ssh { target, port: Some(22), .. } if target == "me@handheld"));
        let m = dev("muos");
        assert!(matches!(&m.link, Link::Ssh { target, port: Some(2222), key: Some(key) } if target == "root@localhost" && key == "~/.ssh/k"));
        assert_eq!(dev("knulli").link, Link::Adb { serial: None });
        assert!(device("rg35xx").is_none());
        // (nothing set: ssh's own config names the host, port and key)
        let bare = device_with("g350", &|_| None).unwrap();
        assert_eq!(bare.link, Link::Ssh { target: "g350".into(), port: None, key: None });
        let a = bare.shell_argv("true");
        assert!(!a.contains(&"-i".to_string()) && !a.contains(&"-p".to_string()) && a.contains(&"g350".to_string()), "{a:?}");
    }

    #[test]
    fn marked_commands() {
        let k = dev("knulli");
        let a = k.shell_argv("ls /x");
        assert_eq!(a[..2], ["adb".to_string(), "shell".to_string()]);
        assert!(a[2].ends_with("\necho __PMU_RC=$?"));
        // (Knulli's adb: \r\n, and the exit status of adb itself means nothing)
        assert_eq!(read_marked("a\r\nb\r\n__PMU_RC=3\r\n"), ("a\nb".to_string(), Some(3)));
        assert_eq!(read_marked("half the output"), ("half the output".to_string(), None));
        let m = dev("muos");
        let a = m.shell_argv("true");
        assert!(a.contains(&"-p".to_string()) && a.contains(&"2222".to_string()) && a.contains(&"BatchMode=yes".to_string()));
    }

    /// One ssh connection a hold (a login on dArkOS costs ~0.75 CPU-seconds): commands and copies share it; adb has none.
    #[test]
    fn one_connection_a_hold() {
        let g = dev("g350");
        let cp = g.mux.clone().unwrap();
        assert!(cp.starts_with("~/.ssh/pmu-") && cp.ends_with("-%C") && cp.contains(&std::process::id().to_string()), "{cp}");
        assert_eq!(dev("muos").mux.unwrap(), cp, "one socket name a pmu");
        assert!(cp.len() < 40, "a socket path within the limit once expanded: {cp}");
        for a in [g.shell_argv("true"), g.copy_argv(&["/x".into()], "/roms/uatest/me", 1), g.fetch_argv("/r/out", Path::new("/o"))] {
            assert!(a.contains(&"ControlMaster=auto".to_string()) && a.contains(&format!("ControlPath={cp}")) && a.contains(&"ControlPersist=3600".to_string()), "{a:?}");
        }
        assert_eq!(g.close_argv().unwrap(), vec!["ssh".to_string(), "-o".into(), format!("ControlPath={cp}"), "-O".into(), "exit".into(), "me@handheld".into()]);
        let k = dev("knulli");
        assert!(k.mux.is_none() && k.close_argv().is_none());
    }

    #[test]
    fn copies_are_rate_limited() {
        let g = dev("g350");
        let a = g.copy_argv(&["/x/game".into()], "/roms/uatest/me", 32000);
        assert_eq!(a[0], "scp");
        let l = a.iter().position(|x| x == "-l").unwrap();
        assert_eq!(a[l + 1], "32000");
        assert_eq!(a.last().unwrap(), "me@handheld:/roms/uatest/me/");
        assert!(a.contains(&"-P".to_string()));
        let k = dev("knulli").copy_argv(&["/x/a".into()], "/userdata/roms/uatest/me", 1);
        assert_eq!(k, vec!["adb", "push", "/x/a", "/userdata/roms/uatest/me/"]);
    }

    #[test]
    fn timeouts_end_a_command() {
        let mut c = with_timeout(&["sleep".into(), "5".into()], 1);
        let t = std::time::Instant::now();
        let o = c.output().unwrap();
        assert!(!o.status.success());
        assert!(t.elapsed().as_secs() < 4);
        let t = std::time::Instant::now();
        let o = with_timeout(&["sh".into(), "-c".into(), "echo \"it's a b\"; exit 0".into()], 5).output().unwrap();
        assert!(o.status.success(), "{o:?}");
        assert!(t.elapsed().as_secs() < 3, "the watchdog kept the output open");
        assert_eq!(String::from_utf8_lossy(&o.stdout), "it's a b\n");
    }

    #[test]
    fn quoting() {
        assert_eq!(sh_quote("a/b-c.d"), "a/b-c.d");
        assert_eq!(sh_quote("a b"), "'a b'");
        assert_eq!(sh_quote("it's"), "'it'\"'\"'s'");
        assert_eq!(sh_quote(""), "''");
        assert_eq!(sh_quote("~/.ssh/k"), "~/.ssh/k");
        assert_eq!(sh_quote("~/a b"), "'~/a b'");
    }
}
