//! `pmu diagnose <log file | folder>...`: the known failures of docs/compat/symptoms.toml (embedded
//! at build time) matched against a log, or against every log in a folder (a port folder, a
//! rehearsal's work dir) and its file names. Prints each matching row in 1-3 lines (the cause, the
//! fix, the doc anchor and the first line that matched); exit 0 whether anything matched or not
//! (2 for a usage error or a path that does not exist). docs/llm-port.md, step 0.
use port::val::{Dict, Val};
use regex::{Regex, RegexSet};
use std::fs;
use std::io::Read;
use std::path::{Path, PathBuf};
use std::process::ExitCode;

/// The table, as the repository has it when pmu is built.
pub const TABLE: &str = include_str!("../../../../docs/compat/symptoms.toml");

/// Files of a folder read as logs (by extension), and the most of each that is read.
const LOG_EXT: &[&str] = &["log", "txt", "out"];
const MAX_READ: u64 = 64 << 20;
/// Folders a walk does not go into (big trees with no logs of the port's).
const SKIP_DIRS: &[&str] = &[".git", "node_modules"];
/// The most paths a walk looks at.
const MAX_PATHS: usize = 200_000;

#[derive(Debug, Clone)]
pub struct Row {
    pub id: String,
    pub path_kind: bool,
    pub signature: String,
    pub cause: String,
    pub fix: String,
    pub doc: String,
    pub seen_in: Vec<String>,
    pub commit: String,
    pub examples: Vec<String>,
    /// a machine-applicable form of the fix (`toml:<table>.<key> = <value>`: a key of port.toml), or empty
    pub apply: String,
    /// `apply` is safe to make without asking: game play identical, no visible picture change, no heavier
    /// picture (`pmu port auto` makes it when a step's log shows the row)
    pub auto: bool,
}

/// A fix `pmu port auto` can make itself: one key of port.toml (`toml:convert.settings.stack_trace_types = [1, 1]`).
#[derive(Debug, Clone, PartialEq)]
pub struct Apply {
    /// the table, dotted (`convert.settings`)
    pub table: String,
    pub key: String,
    /// the value as TOML writes it (`[1, 1, 0, 0, 1, 1]`, `"both"`)
    pub value: String,
}

impl Apply {
    /// Whether the change reaches only the game's environment (port.env), not the setup's output.
    pub fn env_only(&self) -> bool {
        matches!(self.table.as_str(), "runtime" | "runtime_low" | "runtime_lowmem")
    }
}

/// `toml:<table>.<key> = <TOML value>`; the value must parse as TOML.
pub fn parse_apply(s: &str) -> Result<Apply, String> {
    let rest = s.strip_prefix("toml:").ok_or(format!("apply {s:?}: toml:<table>.<key> = <value>"))?;
    let (path, value) = rest.split_once('=').ok_or(format!("apply {s:?}: no = <value>"))?;
    let (path, value) = (path.trim(), value.trim());
    let (table, key) = path.rsplit_once('.').ok_or(format!("apply {s:?}: <table>.<key>"))?;
    let ok = |x: &str| !x.is_empty() && x.chars().all(|c| c.is_ascii_alphanumeric() || c == '_');
    if !table.split('.').all(ok) || !ok(key) {
        return Err(format!("apply {s:?}: a table and key of letters, digits and _"));
    }
    port::toml::loads(&format!("x = {value}")).map_err(|e| format!("apply {s:?}: the value: {e}"))?;
    if port::config::test_only_env(key) {
        return Err(format!("apply {s:?}: {key} is a check's switch (pmu test sets it for a run), never a port's"));
    }
    Ok(Apply { table: table.into(), key: key.into(), value: value.into() })
}

fn strs(d: &Dict, k: &str) -> Vec<String> {
    d.list(k).iter().filter_map(Val::as_str).map(String::from).collect()
}

/// The rows of a symptoms table (its `[[symptom]]` tables), checked: every field there, kinds known.
pub fn parse(text: &str) -> Result<Vec<Row>, String> {
    let root = port::toml::loads(text).map_err(|e| format!("symptoms.toml: {e}"))?;
    let root = root.as_dict().ok_or("symptoms.toml: not a table")?;
    let mut rows = Vec::new();
    for (i, v) in root.list("symptom").iter().enumerate() {
        let d = v.as_dict().ok_or_else(|| format!("symptoms.toml: symptom {i} is not a table"))?;
        let kind = match d.str("kind") {
            "" | "log" => false,
            "path" => true,
            k => return Err(format!("symptoms.toml: {}: kind {k:?} (log or path)", d.str("id"))),
        };
        let row = Row {
            id: d.str("id").to_string(),
            path_kind: kind,
            signature: d.str("signature").to_string(),
            cause: d.str("cause").to_string(),
            fix: d.str("fix").to_string(),
            doc: d.str("doc").to_string(),
            seen_in: strs(d, "seen_in"),
            commit: d.str("ref").to_string(),
            examples: strs(d, "example"),
            apply: d.str("apply").to_string(),
            auto: d.truthy("auto"),
        };
        for (k, x) in [("id", &row.id), ("signature", &row.signature), ("cause", &row.cause), ("fix", &row.fix), ("doc", &row.doc)] {
            if x.is_empty() {
                return Err(format!("symptoms.toml: symptom {i} ({}) has no {k}", row.id));
            }
        }
        if !row.apply.is_empty() {
            parse_apply(&row.apply).map_err(|e| format!("symptoms.toml: {}: {e}", row.id))?;
        }
        if row.auto && row.apply.is_empty() {
            return Err(format!("symptoms.toml: {}: auto = true needs an apply", row.id));
        }
        rows.push(row);
    }
    Ok(rows)
}

/// One row's first match and how many lines (or paths) matched.
#[derive(Debug, Default, Clone)]
pub struct Hit {
    pub count: usize,
    pub first: String,
}

pub struct Matcher {
    pub rows: Vec<Row>,
    logs: RegexSet,
    log_idx: Vec<usize>,
    paths: Vec<(usize, Regex)>,
    pub hits: Vec<Hit>,
    pub files: usize,
    pub lines: usize,
}

impl Matcher {
    pub fn new(rows: Vec<Row>) -> Result<Matcher, String> {
        let mut pats = Vec::new();
        let mut log_idx = Vec::new();
        let mut paths = Vec::new();
        for (i, r) in rows.iter().enumerate() {
            let re = Regex::new(&r.signature).map_err(|e| format!("symptoms.toml: {}: {e}", r.id))?;
            if r.path_kind {
                paths.push((i, re));
            } else {
                pats.push(r.signature.clone());
                log_idx.push(i);
            }
        }
        let logs = RegexSet::new(&pats).map_err(|e| format!("symptoms.toml: {e}"))?;
        let hits = vec![Hit::default(); rows.len()];
        Ok(Matcher { rows, logs, log_idx, paths, hits, files: 0, lines: 0 })
    }

    fn hit(&mut self, i: usize, at: impl FnOnce() -> String) {
        let h = &mut self.hits[i];
        if h.count == 0 {
            h.first = at();
        }
        h.count += 1;
    }

    /// The rows one log line matches (indices into rows).
    pub fn line_rows(&self, line: &str) -> Vec<usize> {
        self.logs.matches(line).into_iter().map(|k| self.log_idx[k]).collect()
    }

    /// The path rows one relative path matches.
    pub fn path_rows(&self, rel: &str) -> Vec<usize> {
        self.paths.iter().filter(|(_, re)| re.is_match(rel)).map(|(i, _)| *i).collect()
    }

    /// A log's text: each line (a trailing \r dropped: adb's) against the log rows.
    pub fn scan_text(&mut self, name: &str, text: &str) {
        self.files += 1;
        for (n, line) in text.split('\n').enumerate() {
            let line = line.strip_suffix('\r').unwrap_or(line);
            if line.is_empty() {
                continue;
            }
            self.lines += 1;
            for i in self.line_rows(line) {
                self.hit(i, || format!("{name}:{}: {}", n + 1, clip(line, 140)));
            }
        }
    }

    pub fn scan_path(&mut self, rel: &str) {
        for i in self.path_rows(rel) {
            self.hit(i, || rel.to_string());
        }
    }

    fn scan_file(&mut self, p: &Path, name: &str) -> std::io::Result<()> {
        let mut buf = Vec::new();
        fs::File::open(p)?.take(MAX_READ).read_to_end(&mut buf)?;
        self.scan_text(name, &String::from_utf8_lossy(&buf));
        Ok(())
    }

    /// A folder: every path against the path rows, every log file's lines against the log rows.
    pub fn scan_dir(&mut self, root: &Path) {
        let mut stack: Vec<PathBuf> = vec![root.to_path_buf()];
        let mut seen = 0usize;
        while let Some(dir) = stack.pop() {
            let Ok(rd) = fs::read_dir(&dir) else { continue };
            let mut ents: Vec<_> = rd.flatten().collect();
            ents.sort_by_key(|e| e.file_name());
            for e in ents {
                seen += 1;
                if seen > MAX_PATHS {
                    return;
                }
                let p = e.path();
                let rel = p.strip_prefix(root).unwrap_or(&p).to_string_lossy().replace('\\', "/");
                let Ok(ft) = e.file_type() else { continue };
                self.scan_path(&rel);
                if ft.is_dir() {
                    if !SKIP_DIRS.contains(&e.file_name().to_string_lossy().as_ref()) {
                        stack.push(p);
                    }
                } else if ft.is_file() && is_log(&p) {
                    let _ = self.scan_file(&p, &rel);
                }
            }
        }
    }

    /// The report: a block of 1-3 lines per matching row, in the table's order.
    pub fn report(&self) -> String {
        let mut o = String::new();
        for (r, h) in self.rows.iter().zip(&self.hits) {
            if h.count == 0 {
                continue;
            }
            o += &format!("{}: {}\n", r.id, r.cause);
            o += &format!("  fix: {}{}\n", r.fix, if r.auto { " (pmu port auto makes it)" } else { "" });
            let more = if h.count > 1 { format!(" (+{} more)", h.count - 1) } else { String::new() };
            let fixed = if r.commit.is_empty() { String::new() } else { format!(" (fixed in {})", r.commit) };
            o += &format!("  doc: docs/{}{fixed}  at {}{more}\n", r.doc, h.first);
        }
        o
    }

    pub fn matched(&self) -> usize {
        self.hits.iter().filter(|h| h.count > 0).count()
    }
}

fn is_log(p: &Path) -> bool {
    let name = p.file_name().map(|n| n.to_string_lossy().to_string()).unwrap_or_default();
    if name.starts_with("._") {
        return false;
    }
    p.extension().map(|x| x.to_string_lossy().to_ascii_lowercase()).is_some_and(|x| LOG_EXT.contains(&x.as_str()))
}

fn clip(s: &str, n: usize) -> String {
    if s.chars().count() <= n {
        s.to_string()
    } else {
        s.chars().take(n).collect::<String>() + "..."
    }
}

pub fn run(args: &[String]) -> ExitCode {
    let usage = "usage: pmu diagnose <log file | port folder>...";
    if args.is_empty() || args.iter().any(|a| a == "-h" || a == "--help") {
        println!("{usage}\nthe known failures of docs/compat/symptoms.toml that a log (or a folder's logs and file names) shows");
        return if args.is_empty() { ExitCode::from(2) } else { ExitCode::SUCCESS };
    }
    let rows = match parse(TABLE) {
        Ok(r) => r,
        Err(e) => {
            eprintln!("pmu diagnose: {e}");
            return ExitCode::from(1);
        }
    };
    let mut m = match Matcher::new(rows) {
        Ok(m) => m,
        Err(e) => {
            eprintln!("pmu diagnose: {e}");
            return ExitCode::from(1);
        }
    };
    for a in args {
        let p = Path::new(a);
        if p.is_dir() {
            m.scan_dir(p);
        } else if p.is_file() {
            if let Err(e) = m.scan_file(p, a) {
                eprintln!("pmu diagnose: {a}: {e}");
            }
        } else {
            eprintln!("pmu diagnose: {a}: no such file or folder");
            return ExitCode::from(2);
        }
    }
    print!("{}", m.report());
    if m.matched() == 0 {
        println!(
            "pmu diagnose: no known symptom in {} files ({} lines): a new failure; once fixed, add its row to docs/compat/symptoms.toml",
            m.files, m.lines
        );
    } else {
        println!("pmu diagnose: {} known symptom(s) in {} files ({} lines)", m.matched(), m.files, m.lines);
    }
    ExitCode::SUCCESS
}

#[cfg(test)]
mod tests {
    use super::*;

    fn table() -> Vec<Row> {
        parse(TABLE).unwrap()
    }

    #[test]
    fn table_parses_with_enough_rows_and_unique_ids() {
        let rows = table();
        assert!(rows.len() >= 40, "{} rows", rows.len());
        let mut ids: Vec<&str> = rows.iter().map(|r| r.id.as_str()).collect();
        ids.sort();
        let n = ids.len();
        ids.dedup();
        assert_eq!(ids.len(), n, "duplicate ids");
        for r in &rows {
            assert!(r.id.chars().all(|c| c.is_ascii_lowercase() || c.is_ascii_digit() || c == '-'), "{}", r.id);
            assert!(!r.seen_in.is_empty(), "{}: no seen_in", r.id);
            assert!(!r.examples.is_empty(), "{}: no example", r.id);
            assert!(r.doc.contains(".md"), "{}: doc {}", r.id, r.doc);
        }
    }

    /// Every row's sample lines (or paths) match the row.
    #[test]
    fn every_example_matches_its_row() {
        let m = Matcher::new(table()).unwrap();
        for (i, r) in m.rows.iter().enumerate() {
            for ex in &r.examples {
                let got = if r.path_kind { m.path_rows(ex) } else { m.line_rows(ex) };
                assert!(got.contains(&i), "{}: example does not match: {ex:?}", r.id);
            }
        }
    }

    /// The shell's notice for PortMaster's own gptokeyb (its patcher screen ends it so) is no kill for memory.
    #[test]
    fn a_stopped_gptokeyb_is_no_memory_kill() {
        let m = Matcher::new(table()).unwrap();
        let ids = |l: &str| m.line_rows(l).into_iter().map(|i| m.rows[i].id.clone()).collect::<Vec<_>>();
        for l in ["/ports/A Game.sh: line 113: 15621 Killed                  $GPTOKEYB \"$LOVE_GPTK\"",
                  "/ports/A Game.sh: line 167: 15621 Killed                  $GPTOKEYB2 \"ua_host\" -c \"$GAMEDIR/a.ini\""] {
            assert!(ids(l).is_empty(), "{l}: {:?}", ids(l));
        }
        for l in ["/ports/A Game.sh: line 170: 15621 Killed                  ./ua_host \"$GAMEDIR\"",
                  "./setup/patchscript: line 212:  4321 Killed                  \"$PMU\" convert"] {
            assert_eq!(ids(l), ["setup-oom-killed"], "{l}");
        }
    }

    /// The samples of one row do not set off unrelated rows (a row whose signature is too broad).
    #[test]
    fn examples_do_not_match_other_rows() {
        let m = Matcher::new(table()).unwrap();
        // (rows whose lines legitimately carry another row's text)
        let allowed: &[(&str, &str)] = &[("patch-fail", "could-not-unpack")];
        for (i, r) in m.rows.iter().enumerate() {
            for ex in r.examples.iter().filter(|_| !r.path_kind) {
                for j in m.line_rows(ex) {
                    let other = &m.rows[j].id;
                    if j != i && !allowed.contains(&(r.id.as_str(), other.as_str())) {
                        panic!("{}'s example {ex:?} also matches {other}", r.id);
                    }
                }
            }
        }
    }

    fn slug(h: &str) -> String {
        h.trim()
            .to_lowercase()
            .chars()
            .filter(|c| c.is_alphanumeric() || *c == '-' || *c == '_' || *c == ' ')
            .map(|c| if c == ' ' { '-' } else { c })
            .collect()
    }

    /// GitHub's heading anchors of a Markdown file (code blocks skipped, repeats numbered).
    fn anchors(text: &str) -> Vec<String> {
        let mut out: Vec<String> = Vec::new();
        let mut seen = std::collections::HashMap::<String, usize>::new();
        let mut code = false;
        for l in text.lines() {
            if l.starts_with("```") {
                code = !code;
            }
            if code {
                continue;
            }
            let t = l.trim_start_matches('#');
            if t.len() < l.len() && l.len() - t.len() <= 6 && t.starts_with(' ') {
                let s = slug(t);
                let n = seen.entry(s.clone()).or_insert(0);
                out.push(if *n == 0 { s } else { format!("{s}-{n}") });
                *n += 1;
            }
        }
        out
    }

    /// Every row's doc names a file of docs/ and, after #, one of its headings.
    #[test]
    fn doc_anchors_exist() {
        let docs = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../docs");
        if !docs.join("porting.md").is_file() {
            eprintln!("(no docs/ beside setup-rs: anchors not checked)");
            return;
        }
        for r in table() {
            let (file, anchor) = r.doc.split_once('#').unwrap_or((&r.doc, ""));
            let text = fs::read_to_string(docs.join(file)).unwrap_or_else(|e| panic!("{}: docs/{file}: {e}", r.id));
            if !anchor.is_empty() {
                assert!(anchors(&text).iter().any(|a| a == anchor), "{}: docs/{file} has no #{anchor}", r.id);
            }
        }
    }

    /// The rows `pmu port auto` may change a port for: each apply parses and names a key port new knows.
    #[test]
    fn auto_rows_apply_parse() {
        let rows = table();
        let auto: Vec<&str> = rows.iter().filter(|r| r.auto).map(|r| r.id.as_str()).collect();
        assert!(auto.contains(&"stack-trace-every-log") && auto.contains(&"streaming-assets-system-io"), "{auto:?}");
        // (a cursor drawn is a picture change: never made without the porter)
        assert!(!auto.contains(&"mouse-current-null"));
        let st = rows.iter().find(|r| r.id == "stack-trace-every-log").unwrap();
        assert_eq!(parse_apply(&st.apply).unwrap(), Apply { table: "convert.settings".into(), key: "stack_trace_types".into(), value: "[1, 1, 0, 0, 1, 1]".into() });
        for r in rows.iter().filter(|r| !r.apply.is_empty()) {
            let a = parse_apply(&r.apply).unwrap();
            assert!(["convert.settings", "android_data", "runtime", "runtime_low", "runtime_lowmem"].contains(&a.table.as_str()), "{}: {}", r.id, a.table);
        }
        assert!(parse_apply("toml:runtime.UA_X = \"1\"").unwrap().env_only());
        assert!(parse_apply("toml:a.b = [1,").is_err() && parse_apply("env:X=1").is_err() && parse_apply("toml:x = 1").is_err());
        // (a check's switches never become a port's: UA_PIC fixes the game's clock and seeds its Random)
        for k in ["UA_PIC", "UA_PIC_TEST_PIXEL", "UA_LOCKSTEP", "UA_FRAME_HASH_SHOTS"] {
            assert!(parse_apply(&format!("toml:runtime.{k} = \"1\"")).is_err(), "{k}");
        }
        assert!(parse_apply("toml:runtime.UA_PICTURE = \"high\"").is_ok());
        assert!(parse("[[symptom]]\nid=\"a\"\nsignature=\"x\"\ncause=\"c\"\nfix=\"f\"\ndoc=\"d.md\"\nauto=true\n").is_err());
    }

    #[test]
    fn slug_as_github() {
        assert_eq!(slug(" 4. Unity versions (5.6 - 6000.6)"), "4-unity-versions-56---60006");
        assert_eq!(slug(" The Input System's `Mouse.current`"), "the-input-systems-mousecurrent");
        assert_eq!(slug(" UA_PROF: the sampling profiler"), "ua_prof-the-sampling-profiler");
    }

    #[test]
    fn scan_text_counts_and_reports() {
        let mut m = Matcher::new(table()).unwrap();
        let log = "I/Unity: start\r\nDllNotFoundException: fmodstudio\r\nDllNotFoundException: fmodstudio\nPATCH_FAIL_MSG: x\n";
        m.scan_text("log.txt", log);
        assert_eq!(m.lines, 4);
        let rep = m.report();
        assert!(rep.contains("fmod-dll-not-found: "), "{rep}");
        assert!(rep.contains("  doc: docs/plugins.md#fmod  at log.txt:2: DllNotFoundException: fmodstudio (+1 more)"), "{rep}");
        assert!(rep.contains("patch-fail: "), "{rep}");
        assert_eq!(m.matched(), 2);
        for block in rep.split_inclusive('\n').collect::<Vec<_>>().chunks(3) {
            assert!(block.len() <= 3);
        }
    }

    #[test]
    fn nothing_known_matches_nothing() {
        let mut m = Matcher::new(table()).unwrap();
        // (a clean run's lines, the G350's pong of 2026-11-29 among them: a normal quit is no crash)
        m.scan_text(
            "run.log",
            "I/Unity: Loading scene 1\n[host] UA_FPS: 60.0 fps p50 16.6 p90 16.9\n[fj 4097675] up: UnityMain thread exits after 2771 frames\n[host] Unity stopped\nexit 0\n\
             W/Unity(51): The referenced script on this Behaviour is missing!\n(Filename:  Line: 1515)\n[media] codec: OMX.google.vp8.decoder for video/x-vnd.on2.vp8\n\
             [fj 456947] up: getSystemService(\"location\") -> null\nnote: this(1)\n",
        );
        assert_eq!(m.matched(), 0);
        assert!(m.report().is_empty());
    }

    #[test]
    fn scan_dir_reads_logs_and_paths() {
        let d = std::env::temp_dir().join(format!("pmu-diagnose-{}", std::process::id()));
        let _ = fs::remove_dir_all(&d);
        fs::create_dir_all(d.join("gamedata/Game_Data")).unwrap();
        fs::write(d.join("patchlog.txt"), "convert\nERROR: not enough free space to convert level1: 1 MB free, 9 MB needed\n").unwrap();
        fs::write(d.join("gamedata/Game_Data/._level1"), b"\0\x05\x16\x07").unwrap();
        // (a binary file with a log's words but no log extension is not read)
        fs::write(d.join("gamedata/Game_Data/level1"), "Failed to load Il2CPP.").unwrap();
        let mut m = Matcher::new(table()).unwrap();
        m.scan_dir(&d);
        let rep = m.report();
        let _ = fs::remove_dir_all(&d);
        assert!(rep.contains("card-full: ") && rep.contains("at patchlog.txt:2: ERROR: not enough"), "{rep}");
        assert!(rep.contains("appledouble-files: ") && rep.contains("at gamedata/Game_Data/._level1"), "{rep}");
        assert!(!rep.contains("libil2cpp-missing"), "{rep}");
        assert_eq!(m.files, 1);
    }
}
