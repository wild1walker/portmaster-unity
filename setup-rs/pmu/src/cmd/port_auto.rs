//! `pmu port auto <game> [--name N] [--out DIR] [--donors DIR] [--device g350|muos|knulli] ...`: the
//! whole pipeline of docs/llm-port.md for one game (docs/fast-porting.md, item 3): check -> new ->
//! donors -> package -> rehearsal -> device smoke test (`pmu test`), each step cached by its inputs
//! in <out>/.auto/ and the whole resumable: a step whose inputs are as at its last success is skipped,
//! and the first failure stops the run with one verdict line, the docs/compat/symptoms.toml rows its
//! log matches and the step's last log lines; run it again after a fix and it goes on from there.
//!
//! Known fixes are made on the way: when the rehearsal's or the device's logs match a symptoms.toml row
//! marked `auto` (a port.toml key that keeps the game play identical, changes no picture visibly and asks
//! for no heavier picture), port auto sets that key in port.toml with a comment naming the row, and runs
//! again the steps the key reaches (new and package; the rehearsal too unless only the game's environment
//! changed, whose port.env it then puts into the rehearsal's install), then goes on. A fix is made once:
//! a row still seen with its key in place is reported, not made again.
use super::diagnose::{self, Apply, Row};
use super::devtest;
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
    /// pmu test's --pic (the fixed-frame shots' frames), when set
    pub pic: Option<String>,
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
            "--pic" => o.pic = Some(val()?),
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

// ---- known fixes made on the way

/// The rows marked `auto` that the logs match, with their port.toml change (in the table's order).
pub fn auto_rows(logs: &[(String, String)]) -> Vec<(Row, Apply)> {
    let Ok(rows) = diagnose::parse(diagnose::TABLE) else { return vec![] };
    let Ok(mut m) = diagnose::Matcher::new(rows) else { return vec![] };
    for (name, text) in logs {
        m.scan_text(name, text);
    }
    m.rows
        .iter()
        .zip(&m.hits)
        .filter(|(r, h)| h.count > 0 && r.auto)
        .filter_map(|(r, _)| diagnose::parse_apply(&r.apply).ok().map(|a| (r.clone(), a)))
        .collect()
}

fn is_header(l: &str) -> bool {
    l.trim_start().starts_with('[')
}

/// The table a header line opens (`[convert.settings]` -> convert.settings; `[[x]]`: none).
fn header_name(l: &str) -> Option<String> {
    let t = l.trim();
    if t.starts_with("[[") {
        return None;
    }
    let inner = t.strip_prefix('[')?.split(']').next()?;
    Some(inner.split('.').map(|p| p.trim().trim_matches('"')).collect::<Vec<_>>().join("."))
}

/// The key a line sets (`key = value`, `key=value`), if it sets one.
fn line_key(l: &str) -> Option<&str> {
    let t = l.trim_start();
    if t.starts_with('#') || t.starts_with('[') {
        return None;
    }
    let (k, _) = t.split_once('=')?;
    Some(k.trim().trim_matches('"'))
}

/// The value port.toml gives `<table>.<key>`, as TOML reads it.
fn toml_value(text: &str, table: &str, key: &str) -> Option<port::val::Val> {
    let root = port::toml::loads(text).ok()?;
    let mut d = root.as_dict()?;
    for part in table.split('.') {
        d = d.get(part)?.as_dict()?;
    }
    d.get(key).cloned()
}

/// port.toml with `a`'s key set: the line replaced in its table, else added right after the table's
/// header, else the table added at the end; `note` as a comment line above it. None: it already has that
/// value. Refused when the result does not read back as that value (a key set some other way: inline
/// tables, dotted keys).
pub fn set_toml_key(text: &str, a: &Apply, note: &str) -> Result<Option<String>, String> {
    let want = port::toml::loads(&format!("x = {}", a.value)).map_err(|e| e.to_string())?;
    let want = want.as_dict().and_then(|d| d.get("x").cloned()).ok_or("the value")?;
    if toml_value(text, &a.table, &a.key).is_some_and(|v| v.eq(&want)) {
        return Ok(None);
    }
    let lines: Vec<&str> = text.lines().collect();
    let new_line = format!("{} = {}", a.key, a.value);
    let comment = format!("# {note}");
    let mut out: Vec<String> = Vec::new();
    let head = lines.iter().position(|l| header_name(l).as_deref() == Some(a.table.as_str()));
    match head {
        Some(h) => {
            let end = lines[h + 1..].iter().position(|l| is_header(l)).map(|p| h + 1 + p).unwrap_or(lines.len());
            let at = lines[h + 1..end].iter().position(|l| line_key(l) == Some(a.key.as_str())).map(|p| h + 1 + p);
            for (i, l) in lines.iter().enumerate() {
                if Some(i) == at {
                    out.push(comment.clone());
                    out.push(new_line.clone());
                    continue;
                }
                out.push(l.to_string());
                if i == h && at.is_none() {
                    out.push(comment.clone());
                    out.push(new_line.clone());
                }
            }
        }
        None => {
            // (a table set some other way, inline or by dotted keys: a header of its own would define it twice)
            let (parent, last) = a.table.rsplit_once('.').unwrap_or(("", &a.table));
            let exists = if parent.is_empty() {
                port::toml::loads(text).ok().and_then(|v| v.as_dict().map(|d| d.contains(last))).unwrap_or(false)
            } else {
                toml_value(text, parent, last).is_some()
            };
            if exists {
                return Err(format!("[{}] is set in a way this edit does not reach (an inline table or dotted keys): set {} by hand", a.table, a.key));
            }
            out = lines.iter().map(|l| l.to_string()).collect();
            out.push(String::new());
            out.push(format!("[{}]", a.table));
            out.push(comment);
            out.push(new_line);
        }
    }
    let mut t = out.join("\n");
    if text.ends_with('\n') || head.is_none() {
        t.push('\n');
    }
    match toml_value(&t, &a.table, &a.key) {
        Some(v) if v.eq(&want) => Ok(Some(t)),
        _ => Err(format!("[{}] {} is set in a way this edit does not reach (an inline table or a dotted key): set it by hand", a.table, a.key)),
    }
}

/// What a round of fixes changed: the lines to print, and whether only the game's environment changed.
#[derive(Debug, Default, PartialEq)]
pub struct Applied {
    pub lines: Vec<String>,
    pub changed: usize,
    pub env_only: bool,
}

/// The rows' fixes made in port.toml's text (`today` in each note).
pub fn apply_fixes(text: &str, fixes: &[(Row, Apply)], today: &str) -> (String, Applied) {
    let mut t = text.to_string();
    let mut r = Applied { env_only: true, ..Default::default() };
    for (row, a) in fixes {
        let note = format!("pmu port auto {today}: {} (docs/compat/symptoms.toml; docs/{})", row.id, row.doc);
        match set_toml_key(&t, a, &note) {
            Ok(Some(nt)) => {
                t = nt;
                r.changed += 1;
                r.env_only &= a.env_only();
                r.lines.push(format!("applied {}: [{}] {} = {}", row.id, a.table, a.key, a.value));
            }
            Ok(None) => r.lines.push(format!("{}: still in the log with [{}] {} = {} in port.toml: not made again (diagnose: docs/{})", row.id, a.table, a.key, a.value, row.doc)),
            Err(e) => r.lines.push(format!("{}: not made: {e}", row.id)),
        }
    }
    if r.changed == 0 {
        r.env_only = false;
    }
    (t, r)
}

fn today() -> String {
    let d = std::time::SystemTime::now().duration_since(UNIX_EPOCH).map(|d| d.as_secs() / 86400).unwrap_or(0) as i64;
    // (days since 1970-01-01 -> y-m-d, the civil calendar)
    let z = d + 719468;
    let era = z.div_euclid(146097);
    let doe = z - era * 146097;
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let day = doy - (153 * mp + 2) / 5 + 1;
    let m = if mp < 10 { mp + 3 } else { mp - 9 };
    let y = yoe + era * 400 + if m <= 2 { 1 } else { 0 };
    format!("{y:04}-{m:02}-{day:02}")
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
            "device" => format!("{prev} {} {} {}", o.device.clone().unwrap_or_default(), o.secs, o.pic.clone().unwrap_or_default()),
            _ => String::new(),
        };
        fnv(&format!("{step} {parts}"))
    }

    /// The step run; its result line and the logs it left (the rehearsal's and the device's: scanned for known fixes).
    fn run_step(&mut self, step: &str) -> Result<(String, Vec<(String, String)>), (String, Vec<(String, String)>)> {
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
                Ok((format!("route {}", rep.get("route").map(|v| v.py_str()).unwrap_or_default()), vec![]))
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
                Ok((format!("{}", port_dir.display()), vec![]))
            }
            "donors" => {
                let mut lg = log_to(&lp);
                let build = fs::read_to_string(self.port().join("port.build.json")).map_err(|e| err(format!("port.build.json: {e}")))?;
                let need = donors_of(&build);
                if need.is_empty() {
                    lg("this route needs no donors");
                    return Ok(("none needed".into(), vec![]));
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
                Ok((need.join(", "), vec![]))
            }
            "package" => {
                let mut lg = log_to(&lp);
                let opts = port::package::PackOpts { donors: o.donors.clone(), ..Default::default() };
                let z = port::package::package(&self.repo, &self.port().display().to_string(), &opts, &mut |m| lg(m)).map_err(|e| err(e.to_string()))?;
                Ok((format!("{}", z.display()), vec![]))
            }
            "rehearsal" => {
                // (only the game's environment changed since the last rehearsal: its port.env into the install)
                let refresh = self.dir.join("env-refresh");
                let installed = self.work().join("roms/ports").join(&o.name);
                if refresh.is_file() && installed.join("port.env").is_file() {
                    let src = self.port().join(&o.name).join("port.env");
                    fs::copy(&src, installed.join("port.env")).map_err(|e| err(format!("{}: {e}", src.display())))?;
                    let _ = fs::remove_file(&refresh);
                    let _ = fs::write(&lp, format!("port.env put into {} (an env-only fix: the setup's output is the same)\n", installed.display()));
                    return Ok((format!("port.env refreshed in {} (an env-only fix)", installed.display()), vec![]));
                }
                let _ = fs::remove_file(&refresh);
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
                Ok((format!("installed {}; shots {}", installed.display(), work.join("shots.png").display()), logs))
            }
            "device" => {
                let Some(dev) = &o.device else { return Ok(("no --device: skipped".into(), vec![])) };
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
                let mut a = a;
                if let Some(p) = &o.pic {
                    a.extend(["--pic".to_string(), p.clone()]);
                }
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
                Ok((summary.lines().last().unwrap_or("").to_string(), logs))
            }
            _ => Err(err(format!("no step {step}"))),
        }
    }
}

pub fn run(args: &[String], repo: port::Repo) -> ExitCode {
    let o = match parse_args(args) {
        Ok(o) => o,
        Err(e) => {
            eprintln!("pmu port auto: {e}\nusage: pmu port auto <game> [--name N] [--out DIR] [--donors DIR] [--device g350|muos|knulli] [--who NAME] [--answers \"ID=v ...\"] [--emu-secs 300] [--secs 60] [--pic F,F,...] [--route R] [--from STEP]");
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
    let mut i = 0;
    let mut rounds = 0;
    while i < STEPS.len() {
        let step = STEPS[i];
        i += 1;
        let key = cx.key(step);
        if cx.state.get(step) == Some(key.as_str()) {
            println!("== {step}: as before (cached)");
            continue;
        }
        println!("== {step}");
        match cx.run_step(step) {
            Ok((what, logs)) => {
                println!("   ok: {what}");
                // (the key again after the step: new writes port.toml, package the zip)
                let key = cx.key(step);
                cx.state.pass(step, &key);
                let _ = cx.state.save(&sp);
                // known fixes the step's logs call for, made in port.toml; the steps they reach again
                let fixes = auto_rows(&logs);
                if fixes.is_empty() {
                    continue;
                }
                let tp = cx.port().join("port.toml");
                let text = fs::read_to_string(&tp).unwrap_or_default();
                let (nt, done) = apply_fixes(&text, &fixes, &today());
                for l in &done.lines {
                    println!("   {l}");
                }
                if done.changed == 0 {
                    continue;
                }
                if rounds >= 3 {
                    println!("   (three rounds of fixes already: not made; run port auto again)");
                    continue;
                }
                if let Err(e) = fs::write(&tp, &nt) {
                    println!("   port.toml: {e}: the fixes not made");
                    continue;
                }
                rounds += 1;
                let mut rec = fs::OpenOptions::new().create(true).append(true).open(dir.join("applied.log")).ok();
                for l in done.lines.iter().filter(|l| l.starts_with("applied ")) {
                    if let Some(f) = rec.as_mut() {
                        use std::io::Write;
                        let _ = writeln!(f, "{} after {step}: {l}", today());
                    }
                }
                if done.env_only {
                    let _ = fs::write(dir.join("env-refresh"), "");
                }
                cx.state.forget_from("new");
                let _ = cx.state.save(&sp);
                println!("   port.toml changed ({} fix{}): new, package{} and the device again", done.changed, if done.changed == 1 { "" } else { "es" }, if done.env_only { ", port.env into the rehearsal's install" } else { ", the rehearsal" });
                i = STEPS.iter().position(|s| *s == "new").unwrap_or(0);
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

    const PORT_TOML: &str = "[port]\nname = \"x\"\n\n[convert]\nsteps = [\"shaders\", \"settings\"]\n[convert.settings]\ngraphics_apis = [11]\n\n# comment\n[android_data]\nstreaming_assets = \"obb\" # the default\nname = \"X\"\n\n[runtime]\nUA_PAD_NAME = \"Pad\"\n\n[[questions]]\nid = \"Q\"\n";

    fn ap(s: &str) -> Apply {
        diagnose::parse_apply(s).unwrap()
    }

    #[test]
    fn port_toml_keys_set() {
        // (a key added to its table, right under the header; the rest as it was)
        let a = ap("toml:convert.settings.stack_trace_types = [1, 1, 0, 0, 1, 1]");
        let t = set_toml_key(PORT_TOML, &a, "why").unwrap().unwrap();
        assert!(t.contains("[convert.settings]\n# why\nstack_trace_types = [1, 1, 0, 0, 1, 1]\ngraphics_apis = [11]\n"), "{t}");
        assert_eq!(t.lines().count(), PORT_TOML.lines().count() + 2);
        assert_eq!(set_toml_key(&t, &a, "why").unwrap(), None, "already so: nothing to do");
        // (a key replaced in place, its comment above it)
        let b = ap("toml:android_data.streaming_assets = \"both\"");
        let t2 = set_toml_key(&t, &b, "sa").unwrap().unwrap();
        assert!(t2.contains("[android_data]\n# sa\nstreaming_assets = \"both\"\nname = \"X\"") && !t2.contains("\"obb\""), "{t2}");
        // (a table the file lacks: added at the end; [[questions]] stays an array of tables)
        let c = ap("toml:runtime_lowmem.UA_X = \"1\"");
        let t3 = set_toml_key(PORT_TOML, &c, "low").unwrap().unwrap();
        assert!(t3.ends_with("[runtime_lowmem]\n# low\nUA_X = \"1\"\n"), "{t3}");
        assert!(toml_value(&t3, "questions", "id").is_none());
        let d = ap("toml:runtime.UA_PAD_NAME = \"Other\"");
        let t4 = set_toml_key(PORT_TOML, &d, "pad").unwrap().unwrap();
        assert!(t4.contains("[runtime]\n# pad\nUA_PAD_NAME = \"Other\"\n\n[[questions]]"), "{t4}");
        // (an inline table the edit cannot reach: refused, nothing written)
        let inline = "[convert]\nsettings = { graphics_apis = [11] }\n";
        assert!(set_toml_key(inline, &a, "x").is_err());
    }

    #[test]
    fn known_fixes_from_logs() {
        let logs = vec![("A1.log".to_string(), "I/Unity(1): hello\nUnityEngine.Debug:Log(Object)\n(Filename: ./Runtime/Export/Debug/Debug.bindings.h Line: 35)\nUsed with no null check in 2 methods\nMouse.current: 4 reads, used with no null check in 2 methods (X.Update)\n".to_string())];
        let f = auto_rows(&logs);
        // (only the safe one: UA_POINTER draws a cursor, a picture change the porter decides)
        assert_eq!(f.iter().map(|(r, _)| r.id.as_str()).collect::<Vec<_>>(), vec!["stack-trace-every-log"]);
        let (t, done) = apply_fixes(PORT_TOML, &f, "2026-11-30");
        assert_eq!((done.changed, done.env_only), (1, false));
        assert_eq!(done.lines, vec!["applied stack-trace-every-log: [convert.settings] stack_trace_types = [1, 1, 0, 0, 1, 1]".to_string()]);
        assert!(t.contains("# pmu port auto 2026-11-30: stack-trace-every-log (docs/compat/symptoms.toml; docs/porting.md#small-handhelds-1-gb)\nstack_trace_types"), "{t}");
        // (seen again with the key in place: said, not made again)
        let (t2, again) = apply_fixes(&t, &f, "2026-12-01");
        assert_eq!((t2, again.changed, again.env_only), (t.clone(), 0, false));
        assert!(again.lines[0].contains("still in the log") && again.lines[0].contains("not made again"), "{:?}", again.lines);
        // (an env-only fix: the rehearsal's install takes port.env)
        let env = vec![(f[0].0.clone(), ap("toml:runtime.UA_X = \"1\""))];
        assert!(apply_fixes(PORT_TOML, &env, "d").1.env_only);
        assert!(auto_rows(&[("x".into(), "nothing known\n".into())]).is_empty());
    }

    #[test]
    fn dates() {
        let t = today();
        assert!(t.len() == 10 && t.starts_with("20") && &t[4..5] == "-" && &t[7..8] == "-", "{t}");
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
