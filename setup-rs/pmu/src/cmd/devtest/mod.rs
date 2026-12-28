//! `pmu test <game folder> --device g350|muos|knulli [options]`: one device harness for every port
//! (docs/fast-porting.md, item 4). One devlock hold (Terraria's agents first) runs every queued variant
//! in the order A B B A from a cool handheld, each run silent and recorded at once: the picture
//! (against the first A run's: a differing picture drops the run's numbers), the [fps] windows (fps,
//! p50 / p90, frames over 50 ms, each with its cause: GC, scene load, shader compile, file I/O, log writes,
//! main or render thread work, a wait), each thread's CPU, memory, temperatures and the log's scan against
//! docs/compat/symptoms.toml. The picture: for any game without its own replay (no --shots / --shots-glob),
//! UA_PIC's fixed-frame shots (the game's clock fixed until frames 300, 600 and 900 are shown, then let go
//! for the timed part), compared outside the spots the A runs themselves differ in. The game is copied (rate-limited) into the device's uatest/<who>/ and
//! deleted at the end, with everything the hold changed put back. Output: one summary table (--full:
//! every run); the files stay in --out.
//!
//! <game folder> is what ua_host runs: lib/ with the player's libraries, the APK, OBBs and
//! android_package.json (a rehearsal's installed port folder, roms/ports/<name>, has them), and
//! ua_host unless --ua-host names one.
//!
//! The G350 runs through EmulationStation's own launch (es.sh: a test entry, one A, dArkOS's perfmax);
//! muOS over ssh -p 2222 inside its game mode (muos-game.sh); Knulli over adb with EmulationStation
//! stopped for each run. Every wait has a timeout; every command's status comes back as an echoed
//! marker. The lock is a shared devlock.py the porter names in PMU_DEVLOCK (none built in), which every script on that computer uses.
mod device;
mod metrics;
mod picture;
mod plan;

use device::{sh_quote, Device, Launch};
use plan::{Run, Variant};
use std::fs;
use std::path::{Path, PathBuf};
use std::process::{Command, ExitCode};
use std::time::{Duration, Instant};

const RUN_SH: &str = include_str!("run.sh");
/// UA_PIC's frames when the game has no pictures of its own: 5, 10 and 15 s of its clock
pub const DEFAULT_PIC: &[u64] = &[300, 600, 900];
const ES_SH: &str = include_str!("es.sh");

#[derive(Debug, Clone)]
pub struct Opts {
    pub game: String,
    pub device: String,
    pub who: String,
    pub out: PathBuf,
    pub secs: u64,
    pub warmup: u64,
    pub variants: Vec<Variant>,
    pub rounds: usize,
    pub env: Vec<(String, String)>,
    pub ua_host: Option<String>,
    pub shot_secs: Vec<u64>,
    pub shots_glob: Vec<String>,
    pub masks: Vec<picture::Mask>,
    /// UA_PIC's fixed-frame shots (the game's frames); empty: none
    pub pic: Vec<u64>,
    /// UA_INPUT_MONKEY's seed (and press interval): seeded presses into play, for soaks
    pub monkey: Option<String>,
    /// UA_PIC_INPUT: record every run's input (<run>-input.rec), or replay this record
    pub record: bool,
    pub replay: Option<String>,
    pub kbit: u32,
    pub full: bool,
    pub lock_wait: u64,
}

pub fn parse_args(args: &[String]) -> Result<Opts, String> {
    let mut o = Opts {
        game: String::new(),
        device: String::new(),
        who: std::env::var("PMU_TEST_WHO").unwrap_or_else(|_| "pmutest".into()),
        out: PathBuf::new(),
        secs: 120,
        warmup: 20,
        variants: vec![Variant { name: "A".into(), env: vec![] }],
        rounds: 1,
        env: vec![],
        ua_host: None,
        shot_secs: vec![],
        shots_glob: vec![],
        masks: vec![],
        pic: vec![],
        monkey: None,
        record: false,
        replay: None,
        kbit: 32000,
        full: false,
        lock_wait: 4 * 3600,
    };
    let mut pic: Option<Vec<u64>> = None;
    let mut i = 0;
    while i < args.len() {
        let a = args[i].clone();
        let mut val = || {
            i += 1;
            args.get(i).cloned().ok_or(format!("{a} needs a value"))
        };
        match a.as_str() {
            "--pic" => {
                let v = val()?;
                pic = Some(if v == "none" { vec![] } else { v.split(',').map(|x| x.trim().parse::<u64>().map_err(|_| format!("--pic: {x}"))).collect::<Result<_, _>>()? });
            }
            "--monkey" => {
                let v = val()?;
                let (seed, every) = v.split_once(':').unwrap_or((&v, ""));
                if seed.parse::<u32>().is_err() || (!every.is_empty() && every.parse::<f64>().map_or(true, |e| e < 0.05)) {
                    return Err(format!("--monkey {v}: SEED[:SECONDS] (a number, and a press interval over 0.05 s)"));
                }
                o.monkey = Some(v);
            }
            "--record" => o.record = true,
            "--replay" => o.replay = Some(val()?),
            "--device" => o.device = val()?,
            "--who" => o.who = val()?,
            "--out" => o.out = PathBuf::from(val()?),
            "--secs" => o.secs = val()?.parse().map_err(|_| "--secs: seconds")?,
            "--warmup" => o.warmup = val()?.parse().map_err(|_| "--warmup: seconds")?,
            "--variant" => {
                let v = plan::parse_variant(&val()?)?;
                if o.variants.iter().any(|x| x.name == v.name) {
                    return Err(format!("variant {} twice (A is the baseline)", v.name));
                }
                o.variants.push(v);
            }
            "--rounds" => o.rounds = val()?.parse().map_err(|_| "--rounds: a number")?,
            "--env" => {
                let v = plan::parse_variant(&format!("X:{}", val()?))?;
                o.env.extend(v.env);
            }
            "--ua-host" => o.ua_host = Some(val()?),
            "--shots" => {
                o.shot_secs = val()?.split(',').map(|s| s.trim().parse::<u64>().map_err(|_| format!("--shots: {s}"))).collect::<Result<_, _>>()?
            }
            "--shots-glob" => o.shots_glob.push(val()?),
            "--mask" => o.masks.push(picture::parse_mask(&val()?)?),
            "--kbit" => o.kbit = val()?.parse().map_err(|_| "--kbit: a number")?,
            "--lock-wait" => o.lock_wait = val()?.parse().map_err(|_| "--lock-wait: seconds")?,
            "--full" => o.full = true,
            "--brief" => o.full = false,
            s if s.starts_with('-') => return Err(format!("unknown option {s}")),
            _ if o.game.is_empty() => o.game = a.clone(),
            _ => return Err(format!("one game folder only ({a})")),
        }
        i += 1;
    }
    if o.game.is_empty() || o.device.is_empty() {
        return Err("a game folder and --device are needed".into());
    }
    if device::device(&o.device).is_none() {
        return Err(format!("--device {}: g350, muos or knulli", o.device));
    }
    if !o.who.chars().all(|c| c.is_ascii_alphanumeric() || c == '-' || c == '_') || o.who.is_empty() || o.who.contains('~') {
        return Err(format!("--who {}: letters, digits, - and _", o.who));
    }
    if o.secs < o.warmup + 10 {
        return Err("--secs must be at least --warmup + 10".into());
    }
    // (a screenshot's readback is a hitch of its own: 0.3 s on the G350; shots come in the warm-up)
    if let Some(s) = o.shot_secs.iter().find(|&&s| s >= o.warmup) {
        return Err(format!("--shots {s}: within the warm-up only (before --warmup {} s): a shot is a hitch of its own", o.warmup));
    }
    // (the game's own replay or pictures: theirs; else the fixed-frame shots any Unity game has)
    o.pic = pic.unwrap_or_else(|| if o.shot_secs.is_empty() && o.shots_glob.is_empty() { DEFAULT_PIC.to_vec() } else { vec![] });
    if (o.record || o.replay.is_some()) && o.pic.is_empty() {
        return Err("--record / --replay stamp the input with the game's frames under UA_PIC: not with --pic none, --shots or --shots-glob".into());
    }
    if o.record && o.replay.is_some() {
        return Err("--record or --replay, not both".into());
    }
    if o.out.as_os_str().is_empty() {
        o.out = PathBuf::from(format!("pmutest-{}-{}", o.device, Path::new(&o.game).file_name().map(|n| n.to_string_lossy().to_string()).unwrap_or_default()));
    }
    Ok(o)
}

/// The env file of one run: the common variables, then the variant's (each `K=V` on its own line).
pub fn env_file(o: &Opts, v: &Variant) -> String {
    let mut s = String::new();
    for (k, val) in o.env.iter().chain(&v.env) {
        s += &format!("{k}={val}\n");
    }
    if !o.shot_secs.is_empty() {
        s += &format!("PMU_SHOT_SECS={}\n", o.shot_secs.iter().map(|x| x.to_string()).collect::<Vec<_>>().join(" "));
    }
    if !o.shots_glob.is_empty() {
        s += &format!("PMU_SHOTS_GLOB={}\n", o.shots_glob.join(" "));
    }
    if !o.pic.is_empty() {
        s += &format!("PMU_PIC={}\n", o.pic.iter().map(|x| x.to_string()).collect::<Vec<_>>().join(","));
    }
    if let Some(m) = &o.monkey {
        s += &format!("UA_INPUT_MONKEY={m}\nUA_INPUT_CLOCK=frames:60\n");
    }
    if o.record {
        s += "PMU_RECORD=1\n";
    }
    if o.replay.is_some() {
        s += "PMU_REPLAY=replay.rec\n";
    }
    s
}

/// Shell test: true when a game (ua_host / ua_host64) runs on the handheld, by /proc/*/comm, which works
/// the same on busybox (muOS, Knulli) and procps (dArkOS).
pub const GAME_RUNS: &str = "(for d in /proc/[0-9]*; do read -r c < $d/comm 2>/dev/null || continue; case $c in ua_host|ua_host64) exit 0;; esac; done; exit 1)";

/// The launcher a run starts with (go.sh in the test root): `go.sh <name> <secs> <window>`, or with
/// no arguments the run named in <root>/next (the G350's ES entry runs it so).
pub fn go_sh(d: &Device, root: &str) -> String {
    let r = sh_quote(root);
    let mut s = format!("#!/bin/bash\n# pmu test's run launcher ({}): one run of run.sh\nR={r}\n[ $# -gt 0 ] || set -- $(cat \"$R/next\")\n", d.name);
    match d.launch {
        Launch::AdbStopEs => {
            // (EmulationStation stopped for the run, started again with the boot's environment: tools/device/uatest.sh)
            s += "ES=/etc/init.d/S31emulationstation\n\
es_start() { local p kv env=(); p=$(pidof dbus-daemon 2>/dev/null); p=${p%% *}\n\
  if [ -n \"$p\" ] && [ -r \"/proc/$p/environ\" ]; then while IFS= read -r -d '' kv; do env+=(\"$kv\"); done < \"/proc/$p/environ\"; fi\n\
  [ ${#env[@]} -gt 0 ] || env=(HOME=/ TERM=linux SHELL=/bin/sh PATH=/sbin:/usr/sbin:/bin:/usr/bin)\n\
  (cd / && exec env -i \"${env[@]}\" \"$ES\" start) >/dev/null 2>&1; }\n\
[ -x $ES ] && { $ES stop >/dev/null 2>&1; sleep 2; trap es_start EXIT; }\n\
bash \"$R/run.sh\" \"$R\" \"$@\" > \"$R/out/go.log\" 2>&1 < /dev/null\n";
        }
        _ => s += "exec bash \"$R/run.sh\" \"$R\" \"$@\" > \"$R/out/go.log\" 2>&1 < /dev/null\n",
    }
    s
}

/// The shell line that starts one run there, detached, ending in an echoed STARTED.
pub fn start_line(d: &Device, root: &str, name: &str, secs: u64, warm: u64) -> String {
    let r = sh_quote(root);
    match d.launch {
        Launch::EsMenu => format!("echo {name} {secs} {warm} > {r}/next && echo {r}/go.sh > {r}/target && bash {r}/es.sh {r} launch"),
        // (util-linux's setsid -f leaves the adb session at once; a command after it keeps adbd from ending it early)
        Launch::AdbStopEs => format!("cd {r} && setsid -f nohup bash go.sh {name} {secs} {warm} >/dev/null 2>&1 </dev/null; sleep 1; echo STARTED"),
        Launch::MuosGameMode => format!("cd {r} && (setsid nohup bash go.sh {name} {secs} {warm} >/dev/null 2>&1 </dev/null &) ; echo STARTED"),
    }
}

pub fn started(d: &Device, out: &str) -> Result<(), String> {
    let ok = match d.launch {
        Launch::EsMenu => out.contains("LAUNCH-OK"),
        _ => out.contains("STARTED"),
    };
    if ok {
        Ok(())
    } else {
        Err(format!("the run did not start: {}", device::clip(out, 200)))
    }
}

fn devlock() -> Result<String, String> {
    std::env::var("PMU_DEVLOCK")
        .ok()
        .filter(|p| !p.is_empty())
        .ok_or_else(|| "set PMU_DEVLOCK to the device lock script (devlock.py) every test on this computer shares".to_string())
}

fn devlock_cmd(d: &Device, lock: &str, args: &[&str]) -> Command {
    let mut c = Command::new("python3");
    c.arg("-I").arg(lock).args(args).env("DEVLOCK_DEVICE", d.lock);
    c
}

/// devlock.py status mentions a Terraria agent (holding or waiting): it goes first.
pub fn terraria_queued(status: &str, who: &str) -> bool {
    !who.starts_with("terraria") && status.lines().any(|l| (l.starts_with("held by: terraria") || l.trim_start().split(". ").nth(1).is_some_and(|r| r.starts_with("terraria"))))
}

/// The hold: devlock.py, started detached, runs a waiter that writes <out>/.held and stays until
/// <out>/.release (or until pmu.sh's request folder is gone: pmu ended), so the hold ends with pmu.
struct Hold {
    rel: PathBuf,
}

/// The shell line that starts devlock.py's hold in the background (its log in `log`).
pub fn hold_line(devlock: &str, lock: &str, who: &str, held: &str, rel: &str, log: &str, max_s: u64, alive_dir: Option<&str>) -> String {
    let alive = alive_dir.map(|d| format!(" && [ -d {} ]", sh_quote(d))).unwrap_or_default();
    let waiter = format!(
        "echo held > {h}; n=0; while [ ! -e {r} ] && [ $n -lt {max_s} ]{alive}; do sleep 1; n=$((n+1)); done; rm -f {r}",
        h = sh_quote(held),
        r = sh_quote(rel)
    );
    format!(
        "DEVLOCK_DEVICE={} nohup python3 -I {} {} -- sh -c {} > {} 2>&1 < /dev/null &",
        sh_quote(lock),
        sh_quote(devlock),
        sh_quote(who),
        sh_quote(&waiter),
        sh_quote(log)
    )
}

impl Hold {
    fn take(d: &Device, o: &Opts) -> Result<Hold, String> {
        let lock = devlock()?;
        let t0 = Instant::now();
        loop {
            let st = port::host::output(&mut devlock_cmd(d, &lock, &["status"])).map_err(|e| format!("devlock.py status: {e}"))?;
            let text = String::from_utf8_lossy(&st.stdout).to_string();
            if !st.status.success() {
                return Err(format!("devlock.py ({lock}) status failed: {}", String::from_utf8_lossy(&st.stderr).trim()));
            }
            if !terraria_queued(&text, &o.who) {
                break;
            }
            if t0.elapsed().as_secs() > o.lock_wait {
                return Err("Terraria still holds or waits for the handheld: not queued".into());
            }
            eprintln!("[pmu test] Terraria first: waiting ({} s)", t0.elapsed().as_secs());
            std::thread::sleep(Duration::from_secs(60));
        }
        let (held, rel, log) = (o.out.join(".held"), o.out.join(".release"), o.out.join("devlock.log"));
        for f in [&held, &rel, &log] {
            let _ = fs::remove_file(f);
        }
        let x = std::env::var("PMU_HOST_EXEC").ok();
        let line = hold_line(&lock, d.lock, &o.who, &abs(&held), &abs(&rel), &abs(&log), o.lock_wait + 6 * 3600, x.as_deref());
        let mut c = Command::new("/bin/sh");
        c.arg("-c").arg(line);
        port::host::status(&mut c).map_err(|e| format!("devlock.py: {e}"))?;
        let mut last = 0;
        while !held.exists() {
            let l = fs::read_to_string(&log).unwrap_or_default();
            // (devlock.py's own refusal; its waiting lines quote the holder's command, which may say anything)
            if l.lines().any(|x| x.starts_with("[devlock] ") && x.ends_with("not started, try again later")) || l.starts_with("Traceback") {
                return Err(format!("devlock.py: {}", device::clip(l.trim(), 200)));
            }
            if t0.elapsed().as_secs() > o.lock_wait {
                let _ = fs::write(&rel, "");
                return Err(format!("no hold of {} within {} s", d.lock, o.lock_wait));
            }
            if t0.elapsed().as_secs() / 120 > last {
                last = t0.elapsed().as_secs() / 120;
                eprintln!("[pmu test] waiting for the {} lock ({} s): {}", d.lock, t0.elapsed().as_secs(), l.lines().last().unwrap_or(""));
            }
            std::thread::sleep(Duration::from_secs(2));
        }
        Ok(Hold { rel })
    }
}

impl Drop for Hold {
    fn drop(&mut self) {
        let _ = fs::write(&self.rel, "");
    }
}

fn abs(p: &Path) -> String {
    std::path::absolute(p).unwrap_or_else(|_| p.to_path_buf()).display().to_string()
}

fn dir_mb(p: &Path) -> u64 {
    fn walk(p: &Path) -> u64 {
        match fs::symlink_metadata(p) {
            Ok(m) if m.is_dir() => fs::read_dir(p).map(|rd| rd.flatten().map(|e| walk(&e.path())).sum()).unwrap_or(0),
            Ok(m) => m.len(),
            Err(_) => 0,
        }
    }
    walk(p) >> 20
}

pub fn run(args: &[String]) -> ExitCode {
    let usage = "usage: pmu test <game folder> --device g350|muos|knulli [--variant NAME:VAR=v,...]... [--env VAR=v,...]\n\
                 [--secs 120] [--warmup 20] [--rounds 1] [--who NAME] [--out DIR] [--ua-host FILE] [--shots S,S] [--shots-glob GLOB]\n\
                 [--mask NAME:x0,y0,x1,y1,maxdiff,maxpixels] [--pic F,F,...|none] [--monkey SEED[:S]] [--record | --replay FILE]\n\
                 [--kbit 32000] [--lock-wait S] [--brief|--full]";
    if args.iter().any(|a| a == "-h" || a == "--help") {
        println!("{usage}");
        return ExitCode::SUCCESS;
    }
    let o = match parse_args(args) {
        Ok(o) => o,
        Err(e) => {
            eprintln!("pmu test: {e}\n{usage}");
            return ExitCode::from(2);
        }
    };
    match hold(&o) {
        Ok(true) => ExitCode::SUCCESS,
        Ok(false) => ExitCode::from(1),
        Err(e) => {
            eprintln!("pmu test: {e}");
            ExitCode::from(1)
        }
    }
}

pub fn hold(o: &Opts) -> Result<bool, String> {
    let d = device::device(&o.device).unwrap();
    let game = PathBuf::from(&o.game);
    let has_host = game.join("ua_host").is_file() || o.ua_host.is_some();
    if !game.join("lib").is_dir() || !has_host || !fs::read_dir(&game).map_err(|e| format!("{}: {e}", o.game))?.flatten().any(|e| e.path().extension().is_some_and(|x| x == "apk")) {
        return Err(format!("{}: needs lib/, an APK and ua_host (or --ua-host): a rehearsal's roms/ports/<name>", o.game));
    }
    fs::create_dir_all(o.out.join("env")).map_err(|e| format!("{}: {e}", o.out.display()))?;
    let root = format!("{}/{}", d.uatest, o.who);
    let rq = sh_quote(&root);
    let size = dir_mb(&game);
    let runs_planned = plan::order(&o.variants, o.rounds);
    let total_s = runs_planned.len() as u64 * (o.secs + 60) + size / 3 + 120;
    println!("== pmu test {} on {}: {} runs ({}), {} MB to copy, about {} min", o.game, d.name, runs_planned.len(), runs_planned.iter().map(|r| r.1.clone()).collect::<Vec<_>>().join(" "), size, total_s / 60 + 1);

    // the scripts and the env files, written here first
    let w = |n: &str, t: &str| fs::write(o.out.join(n), t).map_err(|e| format!("{n}: {e}"));
    w("run.sh", RUN_SH)?;
    w("es.sh", ES_SH)?;
    w("go.sh", &go_sh(&d, &root))?;
    for v in &o.variants {
        for (_, name) in runs_planned.iter().filter(|(i, _)| o.variants[*i].name == v.name) {
            w(&format!("env/{name}.env"), &env_file(o, v))?;
        }
    }

    // (a handheld that does not answer is said so before its lock is queued for)
    if let Err(e) = d.sh("true", 30) {
        return Err(format!("the handheld does not answer: {e} (off, asleep, its USB link down, or adb lists no device)"));
    }
    let _hold = Hold::take(&d, o)?;
    println!("== {} held by {}", d.lock, o.who);
    let result = (|| -> Result<Vec<Run>, String> {
        let free = d.ok(&format!("mkdir -p {rq}/out && df -m {} | tail -1 | awk '{{print $4}}'", sh_quote(d.uatest)), 30)?;
        let free: u64 = free.trim().lines().last().unwrap_or("0").trim().parse().unwrap_or(0);
        if free < size + 300 {
            return Err(format!("{} MB free on the card, {} MB needed (and 300 to spare)", free, size));
        }
        println!("== copy ({size} MB at {} kbit/s)", o.kbit);
        d.run_local(&d.copy_argv(&[abs(&game)], &root, o.kbit), 3600 + size * 2)?;
        let base = game.file_name().unwrap().to_string_lossy().to_string();
        if base != "game" {
            d.ok(&format!("rm -rf {rq}/game && mv {rq}/{} {rq}/game", sh_quote(&base)), 60)?;
        }
        let mut files = vec![abs(&o.out.join("run.sh")), abs(&o.out.join("es.sh")), abs(&o.out.join("go.sh")), abs(&o.out.join("env"))];
        if let Some(r) = &o.replay {
            let tmp = o.out.join("replay.rec");
            fs::copy(r, &tmp).map_err(|e| format!("--replay {r}: {e}"))?;
            files.push(abs(&tmp));
        }
        if let Some(h) = &o.ua_host {
            let tmp = o.out.join("ua_host");
            fs::copy(h, &tmp).map_err(|e| format!("{h}: {e}"))?;
            files.push(abs(&tmp));
        }
        d.run_local(&d.copy_argv(&files, &root, o.kbit), 600)?;
        if o.ua_host.is_some() {
            d.ok(&format!("mv {rq}/ua_host {rq}/game/ua_host"), 30)?;
        }
        d.ok(&format!("chmod +x {rq}/game/ua_host {rq}/run.sh {rq}/go.sh {rq}/es.sh"), 30)?;
        match d.launch {
            Launch::EsMenu => {
                let t = d.ok(&format!("bash {rq}/es.sh {rq} prep"), 120)?;
                if !t.contains("PREP-DONE") {
                    return Err(format!("es.sh prep: {t}"));
                }
                // (ES restarted once for the hold; every run is then one A in the same ES)
                let t = d.ok(&format!("bash {rq}/es.sh {rq} start"), 90)?;
                if !t.contains("ES-UP") {
                    return Err(format!("es.sh start: {t}"));
                }
            }
            Launch::MuosGameMode => {
                d.ok("/mnt/mmc/uatest/muos-game.sh start", 120)?;
            }
            Launch::AdbStopEs => {}
        }
        let mut es_idle_since = Instant::now();
        let up0 = uptime(&d);
        if let Some(u) = up0 {
            println!("== {} up {} min{}", d.name, u / 60, if u < 1800 { " (restarted lately: a hang or a restart before this hold)" } else { "" });
        }
        let mut runs = Vec::new();
        for (vi, name) in &runs_planned {
            if let (Some(a), Some(b)) = (up0, uptime(&d)) {
                if b < a {
                    let e = format!("the handheld restarted (uptime {b} s): the hold stops before {name}");
                    eprintln!("pmu test: {e}");
                    runs.push(Run { name: name.clone(), variant: *vi, stats: None, picture: Default::default(), log_ids: vec![], dropped: Some(e) });
                    break;
                }
            }
            let c = if d.launch == Launch::EsMenu {
                // (our own short cooling: ES's screensaver starts after about 5 idle minutes, and A on
                // it launches the game it shows; no ES restart to get out of it)
                let c = cool_es(&d, &rq, 60, 150);
                if es_idle_since.elapsed().as_secs() > 270 {
                    let e = format!("ES idle for {} s before {name} (its screensaver): the hold stops", es_idle_since.elapsed().as_secs());
                    eprintln!("pmu test: {e}");
                    runs.push(Run { name: name.clone(), variant: *vi, stats: None, picture: Default::default(), log_ids: vec![], dropped: Some(e) });
                    break;
                }
                c
            } else {
                devlock()
                    .ok()
                    .and_then(|l| port::host::output(&mut devlock_cmd(&d, &l, &["cool"])).ok())
                    .map(|o| String::from_utf8_lossy(&o.stdout).trim().to_string())
                    .unwrap_or_default()
            };
            println!("== {name} ({}) {c}", o.variants[*vi].name);
            let st = d.sh(&start_line(&d, &root, name, o.secs, o.warmup), 120)?;
            if let Err(e) = started(&d, &st.0) {
                runs.push(Run { name: name.clone(), variant: *vi, stats: None, picture: Default::default(), log_ids: vec![], dropped: Some(e.clone()) });
                if st.0.contains("LAUNCH-WRONG") {
                    // (never kill a launch that is not ours: wait for it to end, then stop the hold)
                    wait_es_idle(&d, &rq, 600);
                }
                eprintln!("pmu test: {e}: the hold stops here");
                break;
            }
            let deadline = Instant::now() + Duration::from_secs(o.secs + 240);
            let mut done = false;
            // (no contact with the handheld while the run is timed: an ssh login on dArkOS is ~0.75 CPU-seconds of
            // systemd --user, D-Bus and mpris-proxy, and a poll every 5 s put 52 - 54 ms frames with ~100 preemptions
            // into Unsung Warriors' G350 runs; the run ends at its own clock, so wait that long, then look)
            std::thread::sleep(Duration::from_secs(quiet_secs(o.secs)));
            while Instant::now() < deadline {
                std::thread::sleep(Duration::from_secs(5));
                if let Ok((t, _)) = d.sh(&format!("[ -e {rq}/out/{name}.end ] && echo PMU-DONE"), 30) {
                    if t.contains("PMU-DONE") {
                        done = true;
                        break;
                    }
                }
            }
            if d.launch == Launch::EsMenu {
                // (perfnorm done, then 20 s more before anything else touches ES)
                wait_es_idle(&d, &rq, 120);
                std::thread::sleep(Duration::from_secs(20));
                es_idle_since = Instant::now();
            }
            if !done {
                let why = match (up0, uptime(&d)) {
                    (Some(a), Some(b)) if b < a => format!("the handheld restarted during the run (uptime {b} s)"),
                    (_, None) => "the handheld stopped answering".to_string(),
                    _ => format!("no end within {} s", o.secs + 240),
                };
                runs.push(Run { name: name.clone(), variant: *vi, stats: None, picture: Default::default(), log_ids: vec![], dropped: Some(why) });
                eprintln!("pmu test: {name}: no end marker: the hold stops here");
                break;
            }
            runs.push(Run { name: name.clone(), variant: *vi, stats: None, picture: Default::default(), log_ids: vec![], dropped: None });
        }
        Ok(runs)
    })();

    // fetched, put back and deleted whatever happened
    let res = o.out.join("res");
    let _ = fs::create_dir_all(&res);
    let mut fetch = d.fetch_argv(&format!("{root}/out"), &res);
    if fetch[0] == "scp" {
        fetch.insert(2, "-r".into());
    }
    let fetched = d.run_local(&fetch, 900);
    let undo = match d.launch {
        Launch::EsMenu => {
            // (es.sh again first: a restart may have lost the copy on the card)
            let _ = d.sh(&format!("mkdir -p {rq}"), 30);
            let _ = d.run_local(&d.copy_argv(&[abs(&o.out.join("es.sh"))], &root, o.kbit), 120);
            d.sh(&format!("[ -e {rq}/es.sh ] && bash {rq}/es.sh {rq} undo || echo UNDO-NO-SCRIPT"), 180).map(|x| x.0)
        }
        Launch::MuosGameMode => d.sh("/mnt/mmc/uatest/muos-game.sh stop", 120).map(|x| x.0),
        Launch::AdbStopEs => Ok(String::new()),
    };
    // (/proc comm, not pgrep with -x: busybox compares the whole argv0 there, so a game started as
    // ./ua_host is missed on muOS)
    let gone = d.sh(&format!("{GAME_RUNS} && echo GAME-RUNS; rm -rf {rq}; [ -e {rq} ] && echo LEFT || echo DELETED; df -m {} | tail -1", sh_quote(d.uatest)), 300);
    d.close();
    drop(_hold);
    let runs = result?;
    if let Ok(t) = &undo {
        if let Some(l) = t.lines().find(|l| l.starts_with("ES-SETTINGS-LEFT")) {
            println!("== {l}");
        }
    }
    println!("== put back: {}; copy {}", undo.map(|t| device::clip(t.lines().last().unwrap_or(""), 60)).unwrap_or_else(|e| format!("FAILED: {e}")), gone.map(|t| device::clip(&t.0, 80)).unwrap_or_else(|e| e));
    fetched.map_err(|e| format!("fetching the results: {e}"))?;

    let dir = res.join("out");
    let mut runs = runs;
    let base = runs.iter().find(|r| r.variant == 0 && r.dropped.is_none()).map(|r| r.name.clone());
    // (UA_PIC's shots: where the baseline's own runs differ, masked for every run)
    let others: Vec<String> = runs.iter().filter(|r| r.variant == 0 && r.dropped.is_none() && Some(&r.name) != base.as_ref()).map(|r| r.name.clone()).collect();
    let auto = base.as_ref().map(|b| picture::auto_masks(&dir, b, &others)).unwrap_or_default();
    for r in runs.iter_mut() {
        let read = |ext: &str| fs::read_to_string(dir.join(format!("{}.{ext}", r.name))).unwrap_or_default();
        let log = read("log");
        if r.dropped.is_none() {
            r.stats = Some(metrics::stats(&log, &read("samp"), &read("thr"), o.warmup as f64));
            r.log_ids = metrics::log_scan(&log);
            if let Some(b) = &base {
                if b != &r.name {
                    r.picture = picture::check_run_auto(&dir, b, &r.name, &o.masks, &auto);
                    if !r.picture.passed() {
                        r.dropped = Some(format!("picture differs from {b}"));
                    }
                } else {
                    r.picture = picture::check_run_auto(&dir, b, b, &o.masks, &auto);
                }
            }
            if !o.pic.is_empty() && metrics::let_go_line(&log).is_none() && r.dropped.is_none() {
                // (its numbers would hold the fixed clock's waits)
                r.dropped = Some(format!("the picture's fixed clock was not let go before the end (frame {} not reached: --secs longer, or --pic earlier frames)", o.pic.iter().max().unwrap_or(&0) + 30));
            }
            if r.stats.as_ref().is_some_and(|s| s.windows == 0) && r.dropped.is_none() {
                r.dropped = Some("no [fps] window after the warm-up".into());
            }
        }
    }
    let table = plan::table(&o.variants, &runs, o.full);
    let verdict = plan::verdict(&o.variants, &runs, d.name == "g350");
    let _ = fs::write(o.out.join("summary.txt"), format!("{}\n{}\n", plan::table(&o.variants, &runs, true), verdict));
    print!("{table}");
    println!("{verdict}");
    if runs.iter().all(|r| r.picture.compared == 0) {
        println!("picture: no pictures to compare (--shots with a deterministic replay, the game's fixed-frame shots with --shots-glob, or UA_FRAME_HASH)");
    } else if !auto.is_empty() {
        let line = pic_line(&auto, &others);
        println!("{line}");
        let _ = fs::OpenOptions::new().append(true).open(o.out.join("summary.txt")).and_then(|mut f| {
            use std::io::Write;
            writeln!(f, "{line}")
        });
    }
    println!("files: {} (summary.txt, res/out/<run>.log .samp .thr)", o.out.display());
    Ok(runs.iter().all(|r| r.dropped.is_none()))
}

/// `picture: fixed-frame shots (UA_PIC) pic-300 same in A1 A2, pic-600 0.4 % masked (the A runs differ), ...`
pub fn pic_line(auto: &std::collections::BTreeMap<String, picture::AutoMask>, others: &[String]) -> String {
    let parts: Vec<String> = auto
        .iter()
        .map(|(p, m)| {
            let n = p.trim_end_matches(".ppm");
            if m.share == 0.0 {
                format!("{n} same")
            } else if m.share > picture::UNSTABLE {
                format!("{n} unstable ({:.0} % differs between the A runs: not compared)", 100.0 * m.share)
            } else {
                format!("{n} {:.2} % masked (where the A runs differ)", 100.0 * m.share)
            }
        })
        .collect();
    let base = if others.is_empty() { " (one A run: nothing to mask)".to_string() } else { String::new() };
    let none = if !auto.is_empty() && auto.values().all(|m| m.share > picture::UNSTABLE) { "; no shot compared: later frames with --pic (past an intro video or a loading screen)" } else { "" };
    format!("picture: fixed-frame shots (UA_PIC){base}: {}{none}", parts.join(", "))
}

/// How long a started run is left alone before its end marker is looked for: its own length and its stop (run.sh
/// sends TERM, waits 4 s, then KILL), plus a little.
pub fn quiet_secs(secs: u64) -> u64 {
    secs + 6
}

/// The handheld's uptime in seconds (a smaller one later: it restarted), or None when it does not answer.
fn uptime(d: &Device) -> Option<u64> {
    d.sh("awk '{print int($1)}' /proc/uptime", 30).ok().and_then(|(t, _)| t.trim().parse().ok())
}

/// Waits up to `max_s` for the CPU and GPU zones at or below `limit` C; their last reading.
fn cool_es(d: &Device, rq: &str, limit: u32, max_s: u64) -> String {
    let t0 = Instant::now();
    loop {
        let t = d.sh(&format!("bash {rq}/es.sh {rq} temp"), 30).map(|x| x.0).unwrap_or_default();
        let v: Vec<u32> = t.split_whitespace().filter_map(|x| x.parse().ok()).collect();
        let hot = v.len() < 2 || v.iter().any(|&c| c > limit);
        if !hot || t0.elapsed().as_secs() >= max_s {
            return format!("CPU {} C, GPU {} C{}", v.first().unwrap_or(&0), v.get(1).unwrap_or(&0), if hot { " (still warm)" } else { "" });
        }
        std::thread::sleep(Duration::from_secs(5));
    }
}

fn wait_es_idle(d: &Device, rq: &str, secs: u64) {
    let t0 = Instant::now();
    while t0.elapsed().as_secs() < secs {
        match d.sh(&format!("bash {rq}/es.sh {rq} busy"), 30) {
            Ok((t, _)) if t.contains("ES-IDLE") => return,
            _ => std::thread::sleep(Duration::from_secs(5)),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn game_check_reads_proc_comm_not_pgrep() {
        // (busybox pgrep -x compares the whole argv0: a game started as ./ua_host was missed on muOS)
        assert!(GAME_RUNS.contains("/proc/[0-9]*") && GAME_RUNS.contains("ua_host|ua_host64"));
        let src = include_str!("mod.rs").to_string() + include_str!("es.sh") + include_str!("run.sh");
        assert!(!src.contains(&["pgrep -x", " ua_host"].concat()), "an argv0-matching pgrep check of the game came back");
    }

    fn args(s: &str) -> Vec<String> {
        s.split_whitespace().map(String::from).collect()
    }

    #[test]
    fn options() {
        let o = parse_args(&args("work/x/roms/ports/x --device g350 --variant B:UA_X=1 --secs 90 --shots 5,10 --who me")).unwrap();
        assert_eq!((o.device.as_str(), o.secs, o.warmup, o.who.as_str()), ("g350", 90, 20, "me"));
        assert_eq!(o.variants.len(), 2);
        assert_eq!(o.out, PathBuf::from("pmutest-g350-x"));
        assert!(!o.full);
        assert!(parse_args(&args("x --device rg35")).is_err());
        assert!(parse_args(&args("x")).is_err());
        assert!(parse_args(&args("x --device g350 --variant A:UA_X=1")).is_err());
        assert!(parse_args(&args("x --device g350 --secs 20")).is_err());
        assert!(parse_args(&args("x --device g350 --who a~b")).is_err());
        assert!(parse_args(&args("x --device g350 --env UA_AUDIO=1")).is_err());
        assert!(parse_args(&args("x --device g350 --shots 30")).is_err());
    }

    #[test]
    fn env_files() {
        let o = parse_args(&args("x --device knulli --env UA_PAD=1 --variant B:UA_X=2 --shots 15 --shots-glob data/*.png")).unwrap();
        assert_eq!(env_file(&o, &o.variants[1]), "UA_PAD=1\nUA_X=2\nPMU_SHOT_SECS=15\nPMU_SHOTS_GLOB=data/*.png\n");
        assert_eq!(env_file(&o, &o.variants[0]), "UA_PAD=1\nPMU_SHOT_SECS=15\nPMU_SHOTS_GLOB=data/*.png\n");
        // (no pictures of the game's own: the fixed-frame shots; --pic sets them, none leaves them out)
        let p = parse_args(&args("x --device muos --variant T:UA_PIC_TEST_PIXEL=320x240")).unwrap();
        assert_eq!(p.pic, DEFAULT_PIC.to_vec());
        assert_eq!(env_file(&p, &p.variants[1]), "UA_PIC_TEST_PIXEL=320x240\nPMU_PIC=300,600,900\n");
        assert_eq!(parse_args(&args("x --device muos --pic 120,240")).unwrap().pic, vec![120, 240]);
        assert!(parse_args(&args("x --device muos --pic none")).unwrap().pic.is_empty());
        assert!(parse_args(&args("x --device muos --pic 1,x")).is_err());
        // (input for soaks: the seeded monkey on the frame clock; a record of every run's input, or a replay of one)
        let m = parse_args(&args("x --device muos --monkey 7:0.5 --record")).unwrap();
        assert_eq!(env_file(&m, &m.variants[0]), "PMU_PIC=300,600,900\nUA_INPUT_MONKEY=7:0.5\nUA_INPUT_CLOCK=frames:60\nPMU_RECORD=1\n");
        let r = parse_args(&args("x --device muos --replay /x/unsung.rec")).unwrap();
        assert!(env_file(&r, &r.variants[0]).ends_with("PMU_REPLAY=replay.rec\n"));
        for bad in ["--monkey x", "--monkey 7:0", "--record --pic none", "--record --replay /x/y", "--replay /x/y --shots 5"] {
            assert!(parse_args(&args(&format!("x --device muos {bad}"))).is_err(), "{bad}");
        }
    }

    #[test]
    fn launch_lines() {
        let g = device::device("g350").unwrap();
        assert_eq!(start_line(&g, "/roms/uatest/me", "A1", 120, 20), "echo A1 120 20 > /roms/uatest/me/next && echo /roms/uatest/me/go.sh > /roms/uatest/me/target && bash /roms/uatest/me/es.sh /roms/uatest/me launch");
        assert!(started(&g, "LAUNCH-OK").is_ok() && started(&g, "LAUNCH-WRONG: x").is_err());
        let k = device::device("knulli").unwrap();
        let l = start_line(&k, "/userdata/roms/uatest/me", "B1", 60, 20);
        assert!(l.contains("setsid -f nohup bash go.sh B1 60 20") && l.ends_with("echo STARTED"));
        assert!(go_sh(&k, "/userdata/roms/uatest/me").contains("S31emulationstation"));
        assert!(!go_sh(&g, "/roms/uatest/me").contains("S31emulationstation"));
        let m = device::device("muos").unwrap();
        assert!(start_line(&m, "/mnt/mmc/uatest/me", "A1", 60, 20).contains("(setsid nohup bash go.sh A1 60 20"));
    }

    #[test]
    fn the_hold_line() {
        let l = hold_line("/v/devlock.py", "g350", "me", "/o/.held", "/o/.release", "/o/devlock.log", 100, Some("/tmp/pmu-host.x"));
        assert!(l.starts_with("DEVLOCK_DEVICE=g350 nohup python3 -I /v/devlock.py me -- sh -c '") && l.ends_with("> /o/devlock.log 2>&1 < /dev/null &"), "{l}");
        assert!(l.contains("[ -d /tmp/pmu-host.x ]") && l.contains("echo held > /o/.held"), "{l}");
        // (the waiter itself: held at once, gone once released)
        let d = std::env::temp_dir().join(format!("pmu-test-hold-{}", std::process::id()));
        let _ = fs::remove_dir_all(&d);
        fs::create_dir_all(&d).unwrap();
        let fake = d.join("devlock.py");
        fs::write(&fake, "import subprocess, sys\nsys.exit(subprocess.call(sys.argv[3:]))\n").unwrap();
        let (h, r, lg) = (d.join(".held"), d.join(".release"), d.join("log"));
        let line = hold_line(&fake.display().to_string(), "g350", "me", &h.display().to_string(), &r.display().to_string(), &lg.display().to_string(), 30, None);
        // (its status too: under qemu's user mode a missing program starts and ends with 127)
        if Command::new("python3").arg("-c").arg("1").output().is_ok_and(|o| o.status.success()) {
            Command::new("/bin/sh").arg("-c").arg(&line).status().unwrap();
            let t = Instant::now();
            while !h.exists() && t.elapsed().as_secs() < 10 {
                std::thread::sleep(Duration::from_millis(100));
            }
            assert!(h.exists(), "{}", fs::read_to_string(&lg).unwrap_or_default());
            fs::write(&r, "").unwrap();
            let t = Instant::now();
            while r.exists() && t.elapsed().as_secs() < 10 {
                std::thread::sleep(Duration::from_millis(100));
            }
            assert!(!r.exists(), "the waiter did not end on its release");
        }
        let _ = fs::remove_dir_all(&d);
    }

    #[test]
    fn quiet_while_a_run_is_timed() {
        // (the first look comes after the run's own end and stop: 60 s run, TERM, 4 s, KILL)
        assert!(quiet_secs(60) >= 60 + 4);
        assert!(quiet_secs(420) < 420 + 30);
    }

    #[test]
    fn terraria_goes_first() {
        let held = "handheld: CPU 60.0 C, GPU 58.0 C (holds start at <= 60 C)\nheld by: terraria-1461 since 16:20:37 pid 1: x\n";
        let waits = "held by: nobody\n  1. cupg350 (pid 3, waiting 10 s)\n  2. terraria-1461 (pid 4, waiting 5 s)\n";
        let none = "held by: cupg350 since 1 pid 2: y\n  1. me (pid 3, waiting 10 s)\n";
        assert!(terraria_queued(held, "me") && terraria_queued(waits, "me"));
        assert!(!terraria_queued(none, "me"));
        assert!(!terraria_queued(held, "terraria-x"));
    }

    #[test]
    fn scripts_are_sent_as_written() {
        assert!(RUN_SH.contains("SDL_AUDIODRIVER=dummy ANDROID_SLES_OUTPUT=none") && RUN_SH.contains("$O/$N.end"));
        assert!(!RUN_SH.contains("UA_AUDIO=1"));
        assert!(ES_SH.contains("LAUNCH-OK") && ES_SH.contains("undo)"));
        // (both scripts pass bash's own syntax check where bash is)
        for (n, s) in [("run.sh", RUN_SH), ("es.sh", ES_SH)] {
            if let Ok(o) = Command::new("bash").arg("-n").arg("-c").arg(s).output() {
                assert!(o.status.success(), "{n}: {}", String::from_utf8_lossy(&o.stderr));
            }
        }
    }

    /// run.sh on this machine with a stand-in ua_host: the files it writes and its end marker.
    #[test]
    fn run_sh_with_a_stand_in_game() {
        if Command::new("bash").arg("-c").arg("true").output().is_err() || !Path::new("/proc/self/stat").exists() {
            return;
        }
        let r = std::env::temp_dir().join(format!("pmu-test-run-{}", std::process::id()));
        let _ = fs::remove_dir_all(&r);
        fs::create_dir_all(r.join("game")).unwrap();
        fs::create_dir_all(r.join("env")).unwrap();
        fs::write(r.join("run.sh"), RUN_SH).unwrap();
        fs::write(r.join("env/A1.env"), "UA_X=7\nPMU_SHOT_SECS=1\n").unwrap();
        fs::write(
            r.join("game/ua_host"),
            "#!/bin/bash\necho \"[fps] 60.0 fps, frame 16.7 avg / 17.0 p99 / 18.0 worst ms, late 0 hitch 0, gc 0 heap 1 MB (300 frames, 300 total, 5 s) rss 10 MB, p50 16.6 p90 16.8 ms\" >&2\n\
             echo UA_X=$UA_X audio=$SDL_AUDIODRIVER\nwhile :; do [ -e shot.req ] && { rm shot.req; printf 'P6\\n1 1\\n255\\nabc' > shot-1.ppm; }; sleep 0.2; done\n",
        )
        .unwrap();
        let mut c = Command::new("chmod");
        c.arg("+x").arg(r.join("game/ua_host"));
        c.status().unwrap();
        let o = Command::new("bash").arg(r.join("run.sh")).arg(&r).arg("A1").arg("4").arg("1").output().unwrap();
        let log = fs::read_to_string(r.join("out/A1.log")).unwrap_or_default();
        let samp = fs::read_to_string(r.join("out/A1.samp")).unwrap_or_default();
        let thr = fs::read_to_string(r.join("out/A1.thr")).unwrap_or_default();
        let end = r.join("out/A1.end").exists();
        let shot = r.join("out/A1-shot-1.ppm").exists();
        let _ = fs::remove_dir_all(&r);
        assert!(o.status.success(), "{}", String::from_utf8_lossy(&o.stderr));
        assert!(end, "{log}");
        assert!(log.contains("UA_X=7 audio=dummy") && log.contains("[fps] 60.0 fps") && log.contains("ran the full 4 s") && log.contains("[pmutest] A1 end"), "{log}");
        assert!(samp.lines().count() >= 3, "{samp}");
        assert!(thr.lines().any(|l| l.starts_with("A ")) && thr.lines().any(|l| l.starts_with("B ")), "{thr}");
        assert!(shot, "{log}");
    }
}
