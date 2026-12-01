//! `pmu contribute [--repo DIR] [--base REF] [--title T] [--no-test] [--yes-from-user]`: a fix or a
//! new failure found while porting (a docs/compat/symptoms.toml row, a pmu change, a doc line) as a
//! pull request to portmaster-unity (docs/fast-porting.md, item 8; docs/llm-port.md, step 9).
//!
//! Without `--yes-from-user` it only prepares: it collects the checkout's changes against the base
//! (default origin/main, from where the checkout left it; tracked changes and untracked files, nothing outside the checkout), refuses
//! a change that carries game or Unity files or personal data (exit 1, naming each file and line),
//! refuses a new symptoms row that the base's table already matches, runs the tests the change
//! touches, and makes the branch `contrib/<first new row id>` with one commit (the user's own git
//! identity; the working tree, its index and its branch are left as they are). It prints the PR's
//! title, body and files and ends with "not posted". With `--yes-from-user`, which an agent passes
//! only after its user said yes in the chat, it does the same (the tests are not run again when the
//! change is the one prepared) and then pushes the branch (to the user's fork, or to the repository
//! itself when the user owns it) and runs `gh pr create`. Never a force push, never to main.
//! git and gh run on the computer when pmu runs in pmu.sh's container (port::host).
use super::diagnose;
use regex::Regex;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::{Command, ExitCode};

/// Extensions of game, Unity and middleware files (and binaries) that never go into a PR.
const BAD_EXT: &[&str] = &[
    "assets", "ress", "resource", "bundle", "unity3d", "assetbundle", "apk", "obb", "aab", "xapk", "apks", "dll", "so",
    "dylib", "exe", "pck", "bank", "wem", "bnk", "fsb", "pak", "ulf", "pdb", "mdb", "dat", "sav",
];
/// The largest file a PR may add.
const MAX_FILE: usize = 1 << 20;
/// The git config key that holds the tree whose tests passed (a yes after a prepared run skips them).
const TESTED_KEY: &str = "pmu.contributeTested";
/// The git config key that holds that run's test results, for the posted body.
const TESTED_NOTE_KEY: &str = "pmu.contributeTestNote";
/// Names too common to refuse when they are the computer's user or host name.
const COMMON_NAMES: &[&str] = &["root", "user", "admin", "runner", "ubuntu", "localhost", "build", "docker"];

/// Why a file may not be sent (its name and bytes), or None.
pub fn file_refusal(path: &str, bytes: &[u8]) -> Option<String> {
    let lower = path.to_ascii_lowercase();
    let name = lower.rsplit('/').next().unwrap_or(&lower);
    if let Some((_, ext)) = name.rsplit_once('.') {
        if BAD_EXT.contains(&ext) {
            return Some(format!("a .{ext} file (game, Unity or middleware data, or a binary)"));
        }
    }
    if name.starts_with("._") || name == ".ds_store" {
        return Some("a macOS metadata file".into());
    }
    if bytes.len() > MAX_FILE {
        return Some(format!("{} bytes (over 1 MB)", bytes.len()));
    }
    let magic: &[(&[u8], &str)] = &[
        (b"UnityFS", "a Unity bundle (UnityFS)"),
        (b"UnityWeb", "a Unity bundle (UnityWeb)"),
        (b"UnityRaw", "a Unity bundle (UnityRaw)"),
        (b"\x7fELF", "an ELF binary"),
        (b"MZ", "a Windows (PE) binary"),
        (b"PK\x03\x04", "a zip archive (an APK, OBB or zip)"),
        (b"\xcf\xfa\xed\xfe", "a Mach-O binary"),
        (b"\xca\xfe\xba\xbe", "a Mach-O universal binary"),
        (b"RIFF", "a RIFF file (sound banks, wav)"),
        (b"FSB5", "an FMOD sound bank"),
        (b"BKHD", "a Wwise sound bank"),
    ];
    for (m, what) in magic {
        if bytes.starts_with(m) {
            return Some(what.to_string());
        }
    }
    if is_serialized_file(bytes) {
        return Some("a Unity serialized file".into());
    }
    None
}

fn be32(b: &[u8], at: usize) -> u64 {
    b.get(at..at + 4).map(|x| u32::from_be_bytes([x[0], x[1], x[2], x[3]]) as u64).unwrap_or(0)
}

/// A Unity serialized file's header: version 9 - 21 with its file size at 4, or 22+ with the
/// 64-bit size at 24.
pub fn is_serialized_file(b: &[u8]) -> bool {
    if b.len() < 48 {
        return false;
    }
    let v = be32(b, 8);
    let len = b.len() as u64;
    if (9..=21).contains(&v) {
        return be32(b, 4) == len && be32(b, 0) < len;
    }
    if (22..=40).contains(&v) {
        let size = (be32(b, 24) << 32) | be32(b, 28);
        return size == len && be32(b, 0) == 0 && be32(b, 4) == 0;
    }
    false
}

/// The checks on added lines: personal data everywhere, log excerpts outside code and symptoms.toml.
pub struct LineRules {
    personal: Vec<(Regex, &'static str)>,
    names: Vec<String>,
    log: Regex,
    noreply: Regex,
}

impl LineRules {
    /// `names`: the computer's own user and host names (the common ones are not checked).
    pub fn new(names: &[String]) -> LineRules {
        let r = |p: &str| Regex::new(p).unwrap();
        LineRules {
            personal: vec![
                (r(r"/Users/[A-Za-z0-9._-]+"), "a macOS home folder"),
                (r(r"/Volumes/[A-Za-z0-9._-]+"), "a macOS drive"),
                (r(r"/home/[A-Za-z0-9._-]+"), "a Linux home folder"),
                (r(r"(?i)[A-Z]:\\Users\\"), "a Windows home folder"),
                (r(r"\b(?:\d{1,3}\.){3}\d{1,3}\b"), "an IP address"),
                (r(r"(?i)\badb\s+-s\s+[A-Za-z0-9:._-]{6,}"), "an adb serial"),
                (r(r"(?i)\bserial(?:no| number)?[:= ]+[0-9a-f]{8,}"), "a serial number"),
            ],
            names: names
                .iter()
                .map(|n| n.trim().to_string())
                .filter(|n| n.len() >= 3 && !COMMON_NAMES.contains(&n.to_ascii_lowercase().as_str()))
                .collect(),
            log: r(r"^\s*(?:[VDIWEF]/[A-Za-z][\w.-]*\s*(?:\(\s*\d+\))?:|\d{4}-\d\d-\d\d[ T]\d\d:\d\d:\d\d|\d\d-\d\d \d\d:\d\d:\d\d\.\d{3}\s)"),
            noreply: r(r"(?i)^[a-z0-9._%+-]+@users\.noreply\.github\.com$"),
        }
    }

    /// Why an added line of `path` may not be sent, or None.
    pub fn line_refusal(&self, path: &str, line: &str) -> Option<String> {
        for (re, what) in &self.personal {
            if let Some(m) = re.find(line) {
                let s = m.as_str();
                // (loopback and unspecified addresses, and version-like numbers, are not personal)
                if *what == "an IP address" && (s.starts_with("127.") || s == "0.0.0.0" || !is_ip(s)) {
                    continue;
                }
                return Some(format!("{what} ({s})"));
            }
        }
        for m in email_re().find_iter(line) {
            if !self.noreply.is_match(m.as_str()) {
                return Some(format!("an e-mail address ({})", m.as_str()));
            }
        }
        for n in &self.names {
            if Regex::new(&format!(r"(?i)\b{}\b", regex::escape(n))).is_ok_and(|re| re.is_match(line)) {
                return Some(format!("this computer's user or host name ({n})"));
            }
        }
        let code = [".rs", ".c", ".h", ".sh", ".toml", ".json", ".cs", ".py", ".lua"].iter().any(|x| path.ends_with(x));
        if !code && self.log.is_match(line) {
            return Some("a log excerpt (put sample lines in symptoms.toml's example, cut down, paths made up)".into());
        }
        None
    }
}

fn is_ip(s: &str) -> bool {
    s.split('.').all(|p| p.parse::<u16>().is_ok_and(|n| n <= 255))
}

fn email_re() -> &'static Regex {
    static RE: std::sync::OnceLock<Regex> = std::sync::OnceLock::new();
    RE.get_or_init(|| Regex::new(r"[A-Za-z0-9._%+-]+@[A-Za-z0-9-]+(?:\.[A-Za-z0-9-]+)*\.[A-Za-z]{2,}").unwrap())
}

/// The new rows of the working table (ids the base lacks), and for each the base row that already
/// matches all its examples (then the fix is known: nothing to send for it).
pub fn new_rows(base: &str, work: &str) -> Result<Vec<(diagnose::Row, Option<String>)>, String> {
    let base_rows = if base.trim().is_empty() { Vec::new() } else { diagnose::parse(base)? };
    let known: Vec<String> = base_rows.iter().map(|r| r.id.clone()).collect();
    let m = diagnose::Matcher::new(base_rows)?;
    let mut out = Vec::new();
    for r in diagnose::parse(work)? {
        if known.contains(&r.id) {
            continue;
        }
        // (the base rows that match every example of the new row)
        let mut common: Option<Vec<usize>> = None;
        for ex in &r.examples {
            let hits = if r.path_kind { m.path_rows(ex) } else { m.line_rows(ex) };
            common = Some(match common {
                None => hits,
                Some(c) => c.into_iter().filter(|i| hits.contains(i)).collect(),
            });
        }
        let already = common.and_then(|c| c.first().map(|&i| m.rows[i].id.clone()));
        out.push((r, already));
    }
    Ok(out)
}

/// A file the change adds or changes: its path in the checkout and its added lines.
#[derive(Debug, Default)]
pub struct Changed {
    pub path: String,
    pub deleted: bool,
    pub added: Vec<String>,
}

/// `git diff -U0` text -> the files and their added lines.
pub fn parse_diff(diff: &str) -> Vec<Changed> {
    let mut out: Vec<Changed> = Vec::new();
    for l in diff.lines() {
        if let Some(rest) = l.strip_prefix("diff --git a/") {
            let path = rest.rsplit_once(" b/").map(|x| x.1).unwrap_or(rest).to_string();
            out.push(Changed { path, ..Default::default() });
        } else if l == "+++ /dev/null" {
            if let Some(c) = out.last_mut() {
                c.deleted = true;
            }
        } else if l.starts_with("+++ ") {
        } else if let Some(a) = l.strip_prefix('+') {
            if let Some(c) = out.last_mut() {
                c.added.push(a.to_string());
            }
        }
    }
    out
}

/// What the checks found: each refusal as "<path>[:<line>]: <why>".
pub fn check(files: &[(Changed, Option<Vec<u8>>)], rules: &LineRules) -> Vec<String> {
    let mut bad = Vec::new();
    for (c, bytes) in files {
        if c.deleted {
            continue;
        }
        if let Some(b) = bytes {
            if let Some(why) = file_refusal(&c.path, b) {
                bad.push(format!("{}: {why}", c.path));
                continue;
            }
        }
        for (n, l) in c.added.iter().enumerate() {
            if let Some(why) = rules.line_refusal(&c.path, l) {
                bad.push(format!("{}: added line {}: {why}", c.path, n + 1));
            }
        }
    }
    bad
}

/// The test command for the change: pmu's tests and those of each setup-rs crate it touches.
pub fn test_packages(paths: &[String]) -> Vec<String> {
    let mut p: Vec<String> = Vec::new();
    let mut add = |s: String| {
        if !p.contains(&s) {
            p.push(s)
        }
    };
    for f in paths {
        if f.starts_with("setup-rs/") || f.starts_with("docs/") {
            add("pmu".into());
        }
        if let Some(rest) = f.strip_prefix("setup-rs/crates/") {
            if let Some((c, _)) = rest.split_once('/') {
                add(c.to_string());
            }
        }
    }
    p
}

fn git(repo: &Path) -> Command {
    let mut c = Command::new("git");
    c.arg("-C").arg(repo);
    c
}

fn run_out(cmd: &mut Command) -> Result<String, String> {
    let o = port::host::output(cmd).map_err(|e| format!("{:?}: {e}", cmd.get_program()))?;
    if !o.status.success() {
        return Err(format!(
            "{} {}: {}",
            cmd.get_program().to_string_lossy(),
            cmd.get_args().map(|a| a.to_string_lossy().to_string()).collect::<Vec<_>>().join(" "),
            String::from_utf8_lossy(&o.stderr).trim()
        ));
    }
    Ok(String::from_utf8_lossy(&o.stdout).to_string())
}

struct Opts {
    repo: Option<String>,
    base: String,
    title: Option<String>,
    no_test: bool,
    yes: bool,
}

fn parse_args(args: &[String]) -> Result<Opts, String> {
    let mut o = Opts { repo: None, base: "origin/main".into(), title: None, no_test: false, yes: false };
    let mut i = 0;
    while i < args.len() {
        let a = args[i].as_str();
        let mut val = || {
            i += 1;
            args.get(i).cloned().ok_or(format!("{a} needs a value"))
        };
        match a {
            "--repo" => o.repo = Some(val()?),
            "--base" => o.base = val()?,
            "--title" => o.title = Some(val()?),
            "--no-test" => o.no_test = true,
            "--yes-from-user" => o.yes = true,
            _ => return Err(format!("unknown argument {a}")),
        }
        i += 1;
    }
    Ok(o)
}

pub fn run(args: &[String]) -> ExitCode {
    let usage = "usage: pmu contribute [--repo DIR] [--base REF] [--title T] [--no-test] [--yes-from-user]";
    if args.iter().any(|a| a == "-h" || a == "--help") {
        println!("{usage}\na fix as a pull request to portmaster-unity: prepared and shown first; posted only with --yes-from-user (the user's yes)");
        return ExitCode::SUCCESS;
    }
    let o = match parse_args(args) {
        Ok(o) => o,
        Err(e) => {
            eprintln!("pmu contribute: {e}\n{usage}");
            return ExitCode::from(2);
        }
    };
    match contribute(&o) {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("pmu contribute: {e}");
            ExitCode::from(1)
        }
    }
}

fn contribute(o: &Opts) -> Result<(), String> {
    let start = PathBuf::from(o.repo.clone().unwrap_or_else(|| ".".into()));
    let repo = PathBuf::from(run_out(git(&start).args(["rev-parse", "--show-toplevel"]))?.trim());
    let tip = run_out(git(&repo).args(["rev-parse", "--verify", &format!("{}^{{commit}}", o.base)]))?.trim().to_string();
    // (the change is what the checkout has beyond where it left the base: their merge base, so
    // commits the base got since are neither sent back nor taken for the user's)
    let base = run_out(git(&repo).args(["merge-base", &tip, "HEAD"]))?.trim().to_string();

    // the change: tracked files against the base, and the untracked ones (each read in the checkout)
    let mut files: Vec<(Changed, Option<Vec<u8>>)> = Vec::new();
    for c in parse_diff(&run_out(git(&repo).args(["diff", "-U0", "--no-color", "--no-ext-diff", "--binary", &base, "--"]))?) {
        let b = if c.deleted { None } else { fs::read(repo.join(&c.path)).ok() };
        files.push((c, b));
    }
    for p in run_out(git(&repo).args(["ls-files", "--others", "--exclude-standard", "-z"]))?.split('\0').filter(|p| !p.is_empty()) {
        let b = fs::read(repo.join(p)).map_err(|e| format!("{p}: {e}"))?;
        let added = String::from_utf8_lossy(&b).lines().map(String::from).collect();
        files.push((Changed { path: p.to_string(), deleted: false, added }, Some(b)));
    }
    if files.is_empty() {
        return Err(format!("no change against {}: nothing to send", o.base));
    }

    // what may not go out
    let mut names = Vec::new();
    for cmd in [vec!["id", "-un"], vec!["hostname", "-s"]] {
        if let Ok(s) = run_out(Command::new(cmd[0]).args(&cmd[1..])) {
            names.push(s.trim().to_string());
        }
    }
    let rules = LineRules::new(&names);
    let bad = check(&files, &rules);
    if !bad.is_empty() {
        return Err(format!("refused, nothing written: the change carries what a PR may not\n  {}", bad.join("\n  ")));
    }

    // rows the base already knows
    let table = "docs/compat/symptoms.toml";
    let base_table = run_out(git(&repo).args(["show", &format!("{base}:{table}")])).unwrap_or_default();
    let work_table = fs::read_to_string(repo.join(table)).unwrap_or_default();
    let rows = if work_table.is_empty() { Vec::new() } else { new_rows(&base_table, &work_table)? };
    let known: Vec<String> = rows.iter().filter_map(|(r, k)| k.as_ref().map(|k| format!("{} (already matched by {k})", r.id))).collect();
    if !known.is_empty() {
        return Err(format!("known already, remove these rows (diagnose matches their examples on {}): {}", o.base, known.join(", ")));
    }
    let new: Vec<&diagnose::Row> = rows.iter().map(|(r, _)| r).collect();

    // the tree the PR carries: the working files in a scratch index (the checkout's own index untouched)
    let idx = PathBuf::from(run_out(git(&repo).args(["rev-parse", "--git-path", "pmu-contribute.index"]))?.trim());
    let idx = if idx.is_absolute() { idx } else { repo.join(idx) };
    let with_idx = |c: &mut Command| {
        c.env("GIT_INDEX_FILE", &idx);
    };
    let mut c = git(&repo);
    c.args(["read-tree", &base]);
    with_idx(&mut c);
    run_out(&mut c)?;
    let mut c = git(&repo);
    c.args(["add", "-A", "--", "."]);
    with_idx(&mut c);
    run_out(&mut c)?;
    let mut c = git(&repo);
    c.arg("write-tree");
    with_idx(&mut c);
    let tree = run_out(&mut c)?.trim().to_string();
    // (removed where git made it: under pmu.sh a worktree's git folder is outside the checkout, out of
    // the container's sight)
    let _ = run_out(Command::new("rm").arg("-f").arg(&idx));

    // tests (once per tree: a run with the user's yes after a prepared one does not repeat them; the
    // tree that passed is kept in the repository's git config, which git reads and writes wherever it runs)
    let paths: Vec<String> = files.iter().map(|(c, _)| c.path.clone()).collect();
    let tested = run_out(git(&repo).args(["config", "--get", TESTED_KEY])).is_ok_and(|s| s.trim() == tree);
    let pkgs = test_packages(&paths);
    let mut test_note = "no setup-rs or docs change: no tests".to_string();
    if o.no_test {
        test_note = "tests skipped (--no-test)".into();
    } else if !pkgs.is_empty() && !tested {
        let mut c = Command::new(repo.join("setup-rs/tools/rs.sh"));
        c.arg(&repo).args(["cargo", "test"]);
        for p in &pkgs {
            c.args(["-p", p]);
        }
        if std::env::var_os("RS_ROOT").is_none() {
            c.env("RS_ROOT", std::env::temp_dir());
        }
        c.env("RS_JOBS", std::env::var("RS_JOBS").unwrap_or_else(|_| "2".into()));
        println!("== tests: cargo test -p {} (setup-rs/tools/rs.sh)", pkgs.join(" -p "));
        let o2 = port::host::output(&mut c).map_err(|e| format!("rs.sh: {e}"))?;
        let out = String::from_utf8_lossy(&o2.stdout).to_string() + &String::from_utf8_lossy(&o2.stderr);
        let results: Vec<&str> = out.lines().filter(|l| l.starts_with("test result:")).collect();
        if !o2.status.success() {
            let tail: Vec<&str> = out.lines().rev().take(15).collect::<Vec<_>>().into_iter().rev().collect();
            return Err(format!("tests failed: nothing prepared\n{}", tail.join("\n")));
        }
        test_note = format!("cargo test -p {}: {}", pkgs.join(" -p "), results.join("; "));
        let _ = run_out(git(&repo).args(["config", TESTED_KEY, &tree]));
        let _ = run_out(git(&repo).args(["config", TESTED_NOTE_KEY, &test_note]));
    } else if tested {
        // (the posted body keeps the prepared run's results)
        test_note = run_out(git(&repo).args(["config", "--get", TESTED_NOTE_KEY]))
            .map(|s| s.trim().to_string())
            .ok()
            .filter(|s| !s.is_empty())
            .map(|s| format!("{s} (when it was prepared)"))
            .unwrap_or_else(|| "tests passed for this tree when it was prepared".into());
    }

    // the branch and the PR text
    let slug = new.first().map(|r| r.id.clone()).unwrap_or_else(|| format!("fix-{}", &tree[..8]));
    let branch = format!("contrib/{slug}");
    let title = o.title.clone().unwrap_or_else(|| match new.first() {
        Some(r) => format!("symptoms: {} ({})", r.id, clip(&r.cause, 60)),
        None => format!("fix: {}", paths.first().cloned().unwrap_or_default()),
    });
    let mut body = String::new();
    if let Ok(t) = fs::read_to_string(repo.join(".github/pull_request_template.md")) {
        body += &t;
        body += "\n";
    }
    body += "Sent with `pmu contribute` (docs/llm-port.md, step 9).\n\n";
    if !new.is_empty() {
        body += "New rows in docs/compat/symptoms.toml:\n\n";
        for r in &new {
            body += &format!("- `{}`: {} Fix: {} (docs/{}; seen in {})\n", r.id, r.cause, r.fix, r.doc, r.seen_in.join(", "));
        }
        body += "\n";
    }
    body += "Files:\n\n";
    for p in &paths {
        body += &format!("- {p}\n");
    }
    body += &format!("\nTests: {test_note}\n");
    let msg = format!("{title}\n\n{}", body.split("Files:").next().unwrap_or("").trim());
    let commit = run_out(git(&repo).args(["commit-tree", &tree, "-p", &base, "-m", &msg]))?.trim().to_string();
    // (a local branch of this tool's own name only: contrib/..., never main)
    run_out(git(&repo).args(["branch", "-f", &branch, &commit]))?;

    println!("branch: {branch} ({}), on {}", &commit[..12], o.base);
    println!("title: {title}");
    println!("{body}");
    if !o.yes {
        println!("not posted: show this to the user; after their yes, run pmu contribute --yes-from-user");
        return Ok(());
    }

    // posting: the user said yes
    let login = run_out(Command::new("gh").args(["api", "user", "--jq", ".login"]))?.trim().to_string();
    let mut gh = Command::new("gh");
    gh.current_dir(&repo).args(["repo", "view", "--json", "nameWithOwner", "--jq", ".nameWithOwner"]);
    let upstream = run_out(&mut gh)?.trim().to_string();
    let owner = upstream.split('/').next().unwrap_or("").to_string();
    let (remote, head) = if owner.eq_ignore_ascii_case(&login) {
        ("origin".to_string(), branch.clone())
    } else {
        let mut f = Command::new("gh");
        f.current_dir(&repo).args(["repo", "fork", "--remote", "--remote-name", "fork"]);
        run_out(&mut f)?;
        ("fork".to_string(), format!("{login}:{branch}"))
    };
    run_out(git(&repo).args(["push", &remote, &format!("{branch}:refs/heads/{branch}")]))?;
    let mut pr = Command::new("gh");
    // (the body as an argument, not a file: gh runs on the computer, which does not see the container's
    // files, and a worktree's git folder is not seen in the container)
    pr.current_dir(&repo).args(["pr", "create", "--repo", &upstream, "--base", "main", "--head", &head, "--title", &title, "--body", &body]);
    let url = run_out(&mut pr)?;
    println!("posted: {}", url.trim());
    Ok(())
}

fn clip(s: &str, n: usize) -> String {
    let s = s.trim_end_matches('.');
    if s.chars().count() <= n {
        s.to_string()
    } else {
        s.chars().take(n).collect::<String>() + "..."
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    // (personal-looking strings are built at run time, so this file passes its own check)
    fn home(kind: &str, who: &str) -> String {
        format!("/{kind}/{who}/work")
    }

    #[test]
    fn refuses_game_and_unity_files() {
        assert!(file_refusal("x/resources.assets", b"abc").is_some());
        assert!(file_refusal("donors/donor-6000.0.61f1-il2cpp-arm64.apk", b"PK\x03\x04").is_some());
        assert!(file_refusal("data/thing.bin", b"UnityFS\0\0\0\0\x06").unwrap().contains("UnityFS"));
        assert!(file_refusal("lib/x", b"\x7fELF\x02\x01").unwrap().contains("ELF"));
        assert!(file_refusal("gamedata/._level1", b"").is_some());
        assert!(file_refusal("big.md", &vec![b'a'; MAX_FILE + 1]).is_some());
        assert!(file_refusal("docs/compat/symptoms.toml", b"[[symptom]]\n").is_none());
        assert!(file_refusal("setup-rs/pmu/src/cmd/x.rs", b"fn main() {}\n").is_none());
    }

    #[test]
    fn serialized_file_header() {
        // version 17: metadata size, file size, version, data offset
        let mut b = vec![0u8; 64];
        b[0..4].copy_from_slice(&20u32.to_be_bytes());
        b[4..8].copy_from_slice(&64u32.to_be_bytes());
        b[8..12].copy_from_slice(&17u32.to_be_bytes());
        assert!(is_serialized_file(&b));
        assert!(file_refusal("level0", &b).is_some());
        // version 22: zeros, version, then the 64-bit file size at 24
        let mut c = vec![0u8; 64];
        c[8..12].copy_from_slice(&22u32.to_be_bytes());
        c[28..32].copy_from_slice(&64u32.to_be_bytes());
        assert!(is_serialized_file(&c));
        assert!(!is_serialized_file(b"plain text that is long enough to be checked as a header....."));
    }

    #[test]
    fn refuses_personal_data() {
        let r = LineRules::new(&["zed-laptop".to_string(), "root".to_string()]);
        let mac = home("Users", "alice");
        let lin = home("home", "bob");
        assert!(r.line_refusal("docs/x.md", &format!("run it in {mac}")).unwrap().contains("macOS home"));
        assert!(r.line_refusal("setup-rs/x.rs", &format!("let p = \"{lin}\";")).unwrap().contains("Linux home"));
        assert!(r.line_refusal("docs/x.md", &format!("ssh root@{}.{}.0.2", 10, 35)).unwrap().contains("IP address"));
        let mail = format!("{}@{}.com", "carol", "example");
        assert!(r.line_refusal("docs/x.md", &format!("ask {mail}")).unwrap().contains("e-mail"));
        assert!(r.line_refusal("docs/x.md", "built on zed-laptop").unwrap().contains("host name"));
        assert!(r.line_refusal("docs/x.md", &format!("adb -s {} shell", "0123456789ABCDEF")).is_some());
        // allowed: placeholders, noreply, loopback, versions, a common name
        assert!(r.line_refusal("docs/x.md", "the folder /Users/<name> on a Mac").is_none());
        assert!(r.line_refusal("docs/x.md", &format!("/{}/Work/x.sh", "Volumes")).unwrap().contains("drive"));
        assert!(r.line_refusal("docs/x.md", &format!("{}@users.noreply.github.com", "wild1walker")).is_none());
        assert!(r.line_refusal("docs/x.md", "listen on 127.0.0.1:2222").is_none());
        assert!(r.line_refusal("docs/x.md", "Unity 2017.4.40.1 and 6000.0.61.2").is_none());
        assert!(r.line_refusal("docs/x.md", "run as root").is_none());
    }

    #[test]
    fn refuses_log_excerpts_outside_code() {
        let r = LineRules::new(&[]);
        assert!(r.line_refusal("docs/compat/games.md", "I/Unity  ( 1234): Loading level 3").is_some());
        assert!(r.line_refusal("docs/x.md", "2026-11-29 12:01:02 setup started").is_some());
        assert!(r.line_refusal("docs/x.md", "11-29 12:01:02.123  1234 E Unity").is_some());
        // sample lines in code and in the table are allowed (cut down there)
        assert!(r.line_refusal("setup-rs/pmu/src/cmd/diagnose.rs", "\"I/Unity: start\"").is_none());
        assert!(r.line_refusal("docs/compat/symptoms.toml", "example = [\"I/Unity: x\"]").is_none());
        assert!(r.line_refusal("docs/x.md", "the `I/Unity` lines of the log").is_none());
    }

    #[test]
    fn diff_parsing() {
        let d = "diff --git a/docs/a.md b/docs/a.md\nindex 1..2 100644\n--- a/docs/a.md\n+++ b/docs/a.md\n@@ -1,0 +2 @@\n+new line\n-old\n\
                 diff --git a/x.txt b/x.txt\ndeleted file mode 100644\n--- a/x.txt\n+++ /dev/null\n@@ -1 +0,0 @@\n-gone\n";
        let c = parse_diff(d);
        assert_eq!(c.len(), 2);
        assert_eq!((c[0].path.as_str(), c[0].added.clone(), c[0].deleted), ("docs/a.md", vec!["new line".to_string()], false));
        assert!(c[1].deleted && c[1].added.is_empty());
    }

    #[test]
    fn check_names_file_and_line() {
        let r = LineRules::new(&[]);
        let files = vec![
            (Changed { path: "docs/a.md".into(), deleted: false, added: vec!["fine".into(), home("Users", "dana")] }, Some(b"fine\n".to_vec())),
            (Changed { path: "out/game.obb".into(), deleted: false, added: vec![] }, Some(b"PK\x03\x04".to_vec())),
            (Changed { path: "old.apk".into(), deleted: true, added: vec![] }, None),
        ];
        let bad = check(&files, &r);
        assert_eq!(bad.len(), 2, "{bad:?}");
        assert!(bad[0].starts_with("docs/a.md: added line 2: a macOS home folder"));
        assert!(bad[1].starts_with("out/game.obb: "));
    }

    const ROW_A: &str = "[[symptom]]\nid = \"a-known\"\nsignature = '''FMOD failed'''\ncause = \"c\"\nfix = \"f\"\ndoc = \"plugins.md#fmod\"\nseen_in = [\"x\"]\nexample = [\"FMOD failed to start\"]\n";

    #[test]
    fn new_rows_and_known_ones() {
        let new_known = "[[symptom]]\nid = \"b-dup\"\nsignature = '''FMOD failed to'''\ncause = \"c\"\nfix = \"f\"\ndoc = \"plugins.md#fmod\"\nseen_in = [\"y\"]\nexample = [\"FMOD failed to start\"]\n";
        let new_fresh = "[[symptom]]\nid = \"c-new\"\nsignature = '''Something else broke'''\ncause = \"c\"\nfix = \"f\"\ndoc = \"plugins.md#fmod\"\nseen_in = [\"z\"]\nexample = [\"Something else broke here\"]\n";
        let work = format!("{ROW_A}\n{new_known}\n{new_fresh}");
        let rows = new_rows(ROW_A, &work).unwrap();
        let got: Vec<(String, Option<String>)> = rows.into_iter().map(|(r, k)| (r.id, k)).collect();
        assert_eq!(got, vec![("b-dup".to_string(), Some("a-known".to_string())), ("c-new".to_string(), None)]);
        // an empty base: every row is new
        assert_eq!(new_rows("", ROW_A).unwrap().len(), 1);
    }

    #[test]
    fn tests_for_the_paths() {
        let p = |v: &[&str]| test_packages(&v.iter().map(|s| s.to_string()).collect::<Vec<_>>());
        assert_eq!(p(&["docs/compat/symptoms.toml"]), vec!["pmu"]);
        assert_eq!(p(&["setup-rs/crates/convert/src/lib.rs", "setup-rs/pmu/src/main.rs"]), vec!["pmu", "convert"]);
        assert!(p(&["runtime/loader/x.c"]).is_empty());
    }

    #[test]
    fn args() {
        let a: Vec<String> = ["--repo", "/x", "--yes-from-user", "--no-test"].iter().map(|s| s.to_string()).collect();
        let o = parse_args(&a).unwrap();
        assert!(o.yes && o.no_test && o.repo.as_deref() == Some("/x") && o.base == "origin/main");
        assert!(parse_args(&["--force".to_string()]).is_err());
    }
}
