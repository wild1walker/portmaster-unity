//! `pmu port auto <game> [--name N] [--out DIR] [--donors DIR] [--device g350|muos|knulli] ...`: the
//! whole pipeline of docs/llm-port.md for one game (docs/fast-porting.md, item 3): check -> new ->
//! donors -> package -> rehearsal -> device smoke test (`pmu test`), each step cached by its inputs
//! in <out>/.auto/ and the whole resumable: a step whose inputs are as at its last success is skipped,
//! and the first failure stops the run with one verdict line, the docs/compat/symptoms.toml rows its
//! log matches and the step's last log lines; run it again after a fix and it goes on from there.
use super::{devtest, diagnose};
use std::fs;
use std::path::{Path, PathBuf};
use std::process::{Command, ExitCode};
use std::time::UNIX_EPOCH;

pub const STEPS: &[&str] = &["check", "new", "donors", "package", "rehearsal", "device"];

#[derive(Debug, Clone, Default)]
pub struct Opts {
    pub game: String,
    pub name: String,
    pub out: PathBuf,
    pub donors: Option<String>,
    pub device: Option<String>,
    pub who: String,
    pub answers: String,
    pub emu_secs: u64,
    pub secs: u64,
    pub from: Option<String>,
    pub route: Option<String>,
}

/// A port's name from the game's folder: lower case letters and digits (`Hollow Knight` -> hollowknight).
pub fn name_from(game: &str) -> String {
    let base = Path::new(game.trim_end_matches('/')).file_name().map(|n| n.to_string_lossy().to_string()).unwrap_or_default();
    let base = base.trim_end_matches(".app").trim_end_matches("_Data");
    base.chars().filter(|c| c.is_ascii_alphanumeric()).collect::<String>().to_ascii_lowercase()
}

pub fn parse_args(args: &[String]) -> Result<Opts, String> {
    let mut o = Opts { who: std::env::var("PMU_TEST_WHO").unwrap_or_else(|_| "pmuauto".into()), emu_secs: 300, secs: 60, ..Default::default() };
    let mut out = None;
    let mut i = 0;
    while i < args.len() {
        let a = args[i].clone();
        let mut val = || {
            i += 1;
            args.get(i).cloned().ok_or(format!("{a} needs a value"))
        };
        match a.as_str() {
            "--name" => o.name = val()?,
            "--out" => out = Some(PathBuf::from(val()?)),
            "--donors" => o.donors = Some(val()?),
            "--device" => o.device = Some(val()?),
            "--who" => o.who = val()?,
            "--answers" => o.answers = val()?,
            "--emu-secs" => o.emu_secs = val()?.parse().map_err(|_| "--emu-secs: seconds")?,
            "--secs" => o.secs = val()?.parse().map_err(|_| "--secs: seconds")?,
            "--from" => o.from = Some(val()?),
            "--route" => o.route = Some(val()?),
            s if s.starts_with('-') => return Err(format!("unknown option {s}")),
            _ if o.game.is_empty() => o.game = a.clone(),
            _ => return Err(format!("one game only ({a})")),
        }
        i += 1;
    }
    if o.game.is_empty() {
        return Err("a game (folder, .app or installer folder) is needed".into());
    }
    if o.name.is_empty() {
        o.name = name_from(&o.game);
    }
    if o.name.is_empty() || !o.name.chars().all(|c| c.is_ascii_lowercase() || c.is_ascii_digit() || c == '-' || c == '_') {
        return Err(format!("--name {:?}: lower case letters, digits, - and _", o.name));
    }
    if let Some(f) = &o.from {
        if !STEPS.contains(&f.as_str()) {
            return Err(format!("--from {f}: one of {}", STEPS.join(", ")));
        }
    }
    if let Some(d) = &o.device {
        if !["g350", "muos", "knulli"].contains(&d.as_str()) {
            return Err(format!("--device {d}: g350, muos or knulli"));
        }
    }
    o.out = out.unwrap_or_else(|| PathBuf::from(&o.name));
    Ok(o)
}

// ---- the cache: each step's key is a hash of its inputs

/// FNV-1a 64 of the text.
pub fn fnv(s: &str) -> String {
    let mut h: u64 = 0xcbf29ce484222325;
    for b in s.bytes() {
        h ^= b as u64;
        h = h.wrapping_mul(0x100000001b3);
    }
    format!("{h:016x}")
}

/// A tree's fingerprint: every file's relative path, size and modification time (no contents read),
/// leaving out the folders named in `skip` (at any depth) and macOS's ._ files.
pub fn tree_key(root: &Path, skip: &[&str]) -> String {
    let mut lines = Vec::new();
    fn walk(root: &Path, p: &Path, skip: &[&str], out: &mut Vec<String>) {
        let Ok(rd) = fs::read_dir(p) else { return };
        for e in rd.flatten() {
            let n = e.file_name().to_string_lossy().to_string();
            if n.starts_with("._") || n == ".DS_Store" {
                continue;
            }
            let path = e.path();
            let Ok(m) = fs::symlink_metadata(&path) else { continue };
            if m.is_dir() {
                if !skip.contains(&n.as_str()) {
                    walk(root, &path, skip, out);
                }
            } else {
                let t = m.modified().ok().and_then(|t| t.duration_since(UNIX_EPOCH).ok()).map(|d| d.as_secs()).unwrap_or(0);
                out.push(format!("{} {} {t}", path.strip_prefix(root).unwrap_or(&path).display(), m.len()));
            }
        }
    }
    if root.is_file() {
        let m = fs::metadata(root).ok();
        return fnv(&format!("{} {} {}", root.display(), m.as_ref().map(|m| m.len()).unwrap_or(0), m.and_then(|m| m.modified().ok()).and_then(|t| t.duration_since(UNIX_EPOCH).ok()).map(|d| d.as_secs()).unwrap_or(0)));
    }
    walk(root, root, skip, &mut lines);
    lines.sort();
    fnv(&lines.join("\n"))
}

#[derive(Debug, Default, Clone, PartialEq)]
pub struct State(pub Vec<(String, String)>);

impl State {
    pub fn load(p: &Path) -> State {
        let t = fs::read_to_string(p).unwrap_or_default();
        State(t.lines().filter_map(|l| l.split_once(' ').map(|(a, b)| (a.to_string(), b.to_string()))).collect())
    }
    pub fn save(&self, p: &Path) -> std::io::Result<()> {
        let tmp = p.with_extension("tmp");
        fs::write(&tmp, self.0.iter().map(|(a, b)| format!("{a} {b}\n")).collect::<String>())?;
        fs::rename(tmp, p)
    }
    pub fn get(&self, step: &str) -> Option<&str> {
        self.0.iter().find(|(s, _)| s == step).map(|(_, k)| k.as_str())
    }
    /// A step passed with `key`; the steps after it are forgotten (their inputs follow from it).
    pub fn pass(&mut self, step: &str, key: &str) {
        let i = STEPS.iter().position(|s| *s == step).unwrap_or(0);
        self.0.retain(|(s, _)| STEPS.iter().position(|x| x == s).is_some_and(|j| j < i));
        self.0.push((step.to_string(), key.to_string()));
    }
    pub fn forget_from(&mut self, step: &str) {
        let i = STEPS.iter().position(|s| *s == step).unwrap_or(0);
        self.0.retain(|(s, _)| STEPS.iter().position(|x| x == s).is_some_and(|j| j < i));
    }
}

/// The donor files port.build.json names (config.player.donors).
pub fn donors_of(build_json: &str) -> Vec<String> {
    let v: serde_json::Value = serde_json::from_str(build_json).unwrap_or(serde_json::Value::Null);
    v.pointer("/config/player/donors").and_then(|d| d.as_array()).map(|a| a.iter().filter_map(|x| x.as_str().map(String::from)).collect()).unwrap_or_default()
}

/// The stop report: the verdict line, the known failures the logs show, the step log's last lines,
/// and the command that goes on.
pub fn failure_report(step: &str, why: &str, logs: &[(String, String)], tail_of: &str, again: &str) -> String {
    let mut o = format!("port auto: {step} failed: {why}\n");
    if let (Ok(rows), true) = (diagnose::parse(diagnose::TABLE), !logs.is_empty()) {
        if let Ok(mut m) = diagnose::Matcher::new(rows) {
            for (name, text) in logs {
                m.scan_text(name, text);
            }
            let rep = m.report();
            if rep.is_empty() {
                o += "known failures: none match (a new one: once fixed, a docs/compat/symptoms.toml row)\n";
            } else {
                o += "known failures (docs/compat/symptoms.toml):\n";
                o += &rep;
            }
        }
    }
    let lines: Vec<&str> = tail_of.lines().filter(|l| !l.trim().is_empty()).collect();
    if !lines.is_empty() {
        o += "the step's last lines:\n";
        for l in &lines[lines.len().saturating_sub(12)..] {
            o += &format!("  {}\n", l.chars().take(200).collect::<String>());
        }
    }
    o += &format!("then: {again}\n");
    o
}

// ---- the run

struct Ctx<'a> {
    o: &'a Opts,
    repo: port::Repo,
    dir: PathBuf,
    state: State,
}

fn log_to(path: &Path) -> impl FnMut(&str) {
    let p = path.to_path_buf();
    let _ = fs::write(&p, "");
    move |m: &str| {
        use std::io::Write;
        if let Ok(mut f) = fs::OpenOptions::new().append(true).open(&p) {
            let _ = writeln!(f, "{m}");
        }
    }
}

fn abs(p: &Path) -> PathBuf {
    std::path::absolute(p).unwrap_or_else(|_| p.to_path_buf())
}

impl Ctx<'_> {
    fn log(&self, step: &str) -> PathBuf {
        self.dir.join(format!("{step}.log"))
    }
    fn port(&self) -> PathBuf {
        abs(&self.o.out)
    }
    fn work(&self) -> PathBuf {
        self.dir.join("rehearsal")
    }
    fn zip(&self) -> PathBuf {
        self.port().join("out").join(format!("{}.zip", self.o.name))
    }

    /// The step's key, its inputs written out (in step order each key takes the one before).
    fn key(&self, step: &str) -> String {
        let prev = STEPS.iter().position(|s| *s == step).and_then(|i| i.checked_sub(1)).and_then(|i| self.state.get(STEPS[i])).unwrap_or("").to_string();
        let o = self.o;
        let parts = match step {
            // (the game's files and pmu's version: an edit of symptoms.toml or the docs keeps the cache)
            "check" => format!("{} {}", tree_key(Path::new(&o.game), &[]), env!("CARGO_PKG_VERSION")),
            "new" => format!("{prev} {} {}", fs::read_to_string(self.port().join("port.toml")).map(|t| fnv(&t)).unwrap_or_default(), o.route.clone().unwrap_or_default()),
            "donors" => format!("{prev} {}", o.donors.as_ref().map(|d| tree_key(Path::new(d), &[])).unwrap_or_default()),
            "package" => format!("{prev} {} {}", tree_key(&self.port(), &["out", ".auto", ".git"]), tree_key(&self.repo.root.join("runtime/host/out/arm64"), &[])),
            "rehearsal" => format!("{prev} {} {} {}", tree_key(&self.zip(), &[]), o.answers, o.emu_secs),
            "device" => format!("{prev} {} {}", o.device.clone().unwrap_or_default(), o.secs),
            _ => String::new(),
        };
        fnv(&format!("{step} {parts}"))
    }

    fn run_step(&mut self, step: &str) -> Result<String, (String, Vec<(String, String)>)> {
        let lp = self.log(step);
        let o = self.o.clone();
        let err = |e: String| (e, vec![]);
        match step {
            "check" => {
                let mut lg = log_to(&lp);
                let rep = check::check(&self.repo, &o.game, None, true, &mut |m| lg(m)).map_err(|e| err(e.to_string()))?;
                lg(&check::report_text(&rep));
                fs::write(self.dir.join("check.json"), check::report_json(&rep)).map_err(|e| err(e.to_string()))?;
                if !rep.truthy("route") {
                    return Err(err("no route fits this game (the report says why)".into()));
                }
                Ok(format!("route {}", rep.get("route").map(|v| v.py_str()).unwrap_or_default()))
            }
            "new" => {
                let mut lg = log_to(&lp);
                let port_dir = self.port();
                let args = port::new::NewArgs {
                    name: o.name.clone(),
                    data: Some(o.game.clone()),
                    out: Some(port_dir.display().to_string()),
                    route: o.route.clone(),
                    // (written again over its own earlier output, from the port.toml it keeps; a folder
                    // with anything else in it is refused by port new as usual)
                    force: port_dir.join("port.build.json").is_file()
                        || fs::read_dir(&port_dir).map(|rd| rd.flatten().all(|e| e.file_name() == ".auto")).unwrap_or(true),
                    ..Default::default()
                };
                let repo = port::Repo::new(self.repo.root.clone());
                let mut checker = |data: &str| check::check(&repo, data, None, true, &mut |_| {});
                port::new::new_with(&self.repo, &args, Some(&mut checker), &mut |m| lg(m)).map_err(|e| err(e.to_string()))?;
                Ok(format!("{}", port_dir.display()))
            }
            "donors" => {
                let mut lg = log_to(&lp);
                let build = fs::read_to_string(self.port().join("port.build.json")).map_err(|e| err(format!("port.build.json: {e}")))?;
                let need = donors_of(&build);
                if need.is_empty() {
                    lg("this route needs no donors");
                    return Ok("none needed".into());
                }
                let Some(d) = &o.donors else {
                    lg(&format!("this port's setup takes Unity's player from donors, and no donor folder was given: --donors DIR with {}", need.join(", ")));
                    return Err(err(format!("no --donors folder: build {} with tools/donor/build.sh (docs/porting.md, \"Donors\")", need.join(", "))));
                };
                let missing: Vec<&String> = need.iter().filter(|n| !Path::new(d).join(n).is_file()).collect();
                for n in &need {
                    lg(&format!("{n}: {}", if missing.contains(&n) { "missing" } else { "there" }));
                }
                if !missing.is_empty() {
                    lg(&format!("{d} has no {}: the release would ship no player for them", missing.iter().map(|s| s.as_str()).collect::<Vec<_>>().join(", ")));
                    return Err(err(format!("{d} lacks {}: tools/donor/build.sh <editor> MonoArmv7|Il2cppArm64 {d}", missing.iter().map(|s| s.as_str()).collect::<Vec<_>>().join(", "))));
                }
                Ok(need.join(", "))
            }
            "package" => {
                let mut lg = log_to(&lp);
                let opts = port::package::PackOpts { donors: o.donors.clone(), ..Default::default() };
                let z = port::package::package(&self.repo, &self.port().display().to_string(), &opts, &mut |m| lg(m)).map_err(|e| err(e.to_string()))?;
                Ok(format!("{}", z.display()))
            }
            "rehearsal" => {
                let Ok(z7) = std::env::var("PM_7ZZ") else {
                    return Err(err("PM_7ZZ is not set: PortMaster's 7zzs.aarch64 (from PortMaster-GUI's release zip)".into()));
                };
                let work = self.work();
                let mut c = Command::new("bash");
                c.arg(self.repo.root.join("tools/port/rehearse.sh")).arg(self.zip()).arg(abs(Path::new(&o.game))).arg(&work).arg(o.emu_secs.to_string());
                c.env("PM_7ZZ", z7).env("REHEARSE_AARCH64_ONLY", "1").env("REHEARSE_NET", "none").env("REHEARSE_NAME", format!("pmuauto-{}", o.name));
                if !o.answers.is_empty() {
                    c.env("ANSWERS", &o.answers);
                }
                let out = port::host::output(&mut c).map_err(|e| err(format!("rehearse.sh: {e}")))?;
                let text = String::from_utf8_lossy(&out.stdout).to_string() + &String::from_utf8_lossy(&out.stderr);
                let _ = fs::write(&lp, &text);
                let installed = work.join("roms/ports").join(&o.name);
                let mut logs = vec![("rehearsal.log".to_string(), text.clone())];
                for (n, p) in [("patchlog.txt", installed.join("patchlog.txt")), ("run.log", work.join("emuroot/run.log"))] {
                    if let Ok(t) = fs::read_to_string(&p) {
                        logs.push((n.to_string(), t));
                    }
                }
                if !out.status.success() {
                    return Err((format!("rehearse.sh exited {}", out.status.code().unwrap_or(-1)), logs));
                }
                if o.emu_secs > 0 && !work.join("shots.png").is_file() {
                    return Err(("the emulated run left no shots.png".into(), logs));
                }
                Ok(format!("installed {}; shots {}", installed.display(), work.join("shots.png").display()))
            }
            "device" => {
                let Some(dev) = &o.device else { return Ok("no --device: skipped".into()) };
                let installed = self.work().join("roms/ports").join(&o.name);
                // (a folder of its own per handheld: smoke tests of the same port on two handhelds at once)
                let dd = self.dir.join(format!("device-{dev}"));
                let a: Vec<String> = [
                    installed.display().to_string(),
                    "--device".into(),
                    dev.clone(),
                    "--who".into(),
                    o.who.clone(),
                    "--secs".into(),
                    o.secs.to_string(),
                    "--out".into(),
                    dd.display().to_string(),
                ]
                .to_vec();
                let t = devtest::parse_args(&a).map_err(err)?;
                let ok = devtest::hold(&t).map_err(err)?;
                let summary = fs::read_to_string(dd.join("summary.txt")).unwrap_or_default();
                let _ = fs::write(&lp, &summary);
                let mut logs = vec![];
                if let Ok(rd) = fs::read_dir(dd.join("res/out")) {
                    for e in rd.flatten().filter(|e| e.file_name().to_string_lossy().ends_with(".log")) {
                        logs.push((e.file_name().to_string_lossy().to_string(), fs::read_to_string(e.path()).unwrap_or_default()));
                    }
                }
                if !ok {
                    return Err((format!("a device run did not count ({})", dd.join("summary.txt").display()), logs));
                }
                Ok(summary.lines().last().unwrap_or("").to_string())
            }
            _ => Err(err(format!("no step {step}"))),
        }
    }
}

pub fn run(args: &[String], repo: port::Repo) -> ExitCode {
    let o = match parse_args(args) {
        Ok(o) => o,
        Err(e) => {
            eprintln!("pmu port auto: {e}\nusage: pmu port auto <game> [--name N] [--out DIR] [--donors DIR] [--device g350|muos|knulli] [--who NAME] [--answers \"ID=v ...\"] [--emu-secs 300] [--secs 60] [--route R] [--from STEP]");
            return ExitCode::from(2);
        }
    };
    let dir = abs(&o.out).join(".auto");
    if let Err(e) = fs::create_dir_all(&dir) {
        eprintln!("pmu port auto: {}: {e}", dir.display());
        return ExitCode::from(1);
    }
    let sp = dir.join("state");
    let mut cx = Ctx { o: &o, repo, dir: dir.clone(), state: State::load(&sp) };
    if let Some(f) = &o.from {
        cx.state.forget_from(f);
    }
    let again = format!("pmu port auto {}{} (goes on from the step that failed)", o.game, if o.out != PathBuf::from(&o.name) { format!(" --out {}", o.out.display()) } else { String::new() });
    for step in STEPS {
        let key = cx.key(step);
        if cx.state.get(step) == Some(key.as_str()) {
            println!("== {step}: as before (cached)");
            continue;
        }
        println!("== {step}");
        match cx.run_step(step) {
            Ok(what) => {
                println!("   ok: {what}");
                // (the key again after the step: new writes port.toml, package the zip)
                let key = cx.key(step);
                cx.state.pass(step, &key);
                let _ = cx.state.save(&sp);
            }
            Err((why, mut logs)) => {
                let tail = fs::read_to_string(cx.log(step)).unwrap_or_default();
                logs.push((format!("{step}.log"), tail.clone()));
                cx.state.forget_from(step);
                let _ = cx.state.save(&sp);
                print!("{}", failure_report(step, &why, &logs, &tail, &again));
                println!("log: {}", cx.log(step).display());
                return ExitCode::from(1);
            }
        }
    }
    println!("port auto: {} done: {} (logs in {})", o.name, cx.zip().display(), dir.display());
    ExitCode::SUCCESS
}

#[cfg(test)]
mod tests {
    use super::*;

    fn args(s: &str) -> Vec<String> {
        s.split_whitespace().map(String::from).collect()
    }

    #[test]
    fn options_and_names() {
        assert_eq!(name_from("/x/Hollow Knight.app"), "hollowknight");
        assert_eq!(name_from("/x/Shiver_Data/"), "shiver");
        let o = parse_args(&args("/g/My-Game --device g350 --donors /d")).unwrap();
        assert_eq!((o.name.as_str(), o.out.clone(), o.device.as_deref(), o.emu_secs, o.secs), ("mygame", PathBuf::from("mygame"), Some("g350"), 300, 60));
        assert!(parse_args(&args("/g/x --device rg35")).is_err());
        assert!(parse_args(&args("/g/x --from build")).is_err());
        assert!(parse_args(&args("/g/x --name Bad")).is_err());
        assert!(parse_args(&args("")).is_err());
    }

    #[test]
    fn keys_follow_the_files() {
        let d = std::env::temp_dir().join(format!("pmu-auto-key-{}", std::process::id()));
        let _ = fs::remove_dir_all(&d);
        fs::create_dir_all(d.join("out")).unwrap();
        fs::write(d.join("a.txt"), "1").unwrap();
        fs::write(d.join("out/big.zip"), "z").unwrap();
        fs::write(d.join("._a.txt"), "mac").unwrap();
        let k1 = tree_key(&d, &["out"]);
        fs::write(d.join("out/big.zip"), "zz").unwrap(); // (a skipped folder)
        fs::write(d.join("._b"), "mac").unwrap();
        assert_eq!(tree_key(&d, &["out"]), k1);
        fs::write(d.join("a.txt"), "22").unwrap(); // (a size change)
        assert_ne!(tree_key(&d, &["out"]), k1);
        assert_ne!(tree_key(&d.join("a.txt"), &[]), tree_key(&d.join("out/big.zip"), &[]));
        let _ = fs::remove_dir_all(&d);
        assert_eq!(fnv(""), "cbf29ce484222325");
    }

    #[test]
    fn state_resumes_at_the_failed_step() {
        let mut s = State::default();
        s.pass("check", "k1");
        s.pass("new", "k2");
        s.pass("donors", "k3");
        s.pass("package", "k4");
        assert_eq!(s.get("package"), Some("k4"));
        // (a step passed again forgets those after it; a failure forgets itself and after)
        s.pass("new", "k2b");
        assert_eq!((s.get("new"), s.get("donors"), s.get("package")), (Some("k2b"), None, None));
        s.pass("donors", "k3");
        s.forget_from("donors");
        assert_eq!((s.get("check"), s.get("donors")), (Some("k1"), None));
        let p = std::env::temp_dir().join(format!("pmu-auto-state-{}", std::process::id()));
        s.save(&p).unwrap();
        assert_eq!(State::load(&p), s);
        let _ = fs::remove_file(&p);
        assert_eq!(State::load(Path::new("/nonexistent/x")), State::default());
    }

    #[test]
    fn donors_from_the_build_file() {
        let j = r#"{"made_by": "pmu port new", "config": {"player": {"donors": ["donor-2017.4.40f1-il2cpp-arm64.apk", "donor-2017.4.40f1-mono-armv7.apk"]}}}"#;
        assert_eq!(donors_of(j), vec!["donor-2017.4.40f1-il2cpp-arm64.apk", "donor-2017.4.40f1-mono-armv7.apk"]);
        assert!(donors_of(r#"{"config": {"player": {}}}"#).is_empty());
        assert!(donors_of("not json").is_empty());
    }

    #[test]
    fn the_stop_report() {
        let logs = vec![("patchlog.txt".to_string(), "x\nERROR: not enough free space to convert level1: 1 MB free, 9 MB needed\n".to_string())];
        let tail: String = (1..=20).map(|i| format!("line {i}\n")).collect();
        let r = failure_report("rehearsal", "rehearse.sh exited 1", &logs, &tail, "pmu port auto /g/x");
        let lines: Vec<&str> = r.lines().collect();
        assert_eq!(lines[0], "port auto: rehearsal failed: rehearse.sh exited 1");
        assert!(r.contains("card-full: ") && r.contains("at patchlog.txt:2:"), "{r}");
        assert!(r.contains("  line 20") && r.contains("  line 9") && !r.contains("  line 8\n"), "{r}");
        assert!(r.ends_with("then: pmu port auto /g/x\n"));
        let r2 = failure_report("check", "no route", &[("check.log".into(), "nothing known here".into())], "", "again");
        assert!(r2.contains("none match"));
    }
}
