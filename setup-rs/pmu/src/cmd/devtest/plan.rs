//! The runs of one hold (every queued variant, A B B A) and the summary table.
use super::metrics::{Hitch, RunStats};
use super::picture::PicResult;

#[derive(Debug, Clone, PartialEq)]
pub struct Variant {
    pub name: String,
    pub env: Vec<(String, String)>,
}

/// `B:UA_X=1,UA_Y=2` (a variant's name, then its variables)
pub fn parse_variant(s: &str) -> Result<Variant, String> {
    let (name, rest) = s.split_once(':').unwrap_or((s, ""));
    if name.is_empty() || !name.chars().all(|c| c.is_ascii_alphanumeric() || c == '_') {
        return Err(format!("variant {s:?}: NAME:VAR=value,... (a name of letters and digits)"));
    }
    let mut env = Vec::new();
    for kv in rest.split(',').filter(|x| !x.is_empty()) {
        let (k, v) = kv.split_once('=').ok_or(format!("variant {s:?}: {kv:?} is not VAR=value"))?;
        if !k.chars().all(|c| c.is_ascii_alphanumeric() || c == '_') || k.is_empty() {
            return Err(format!("variant {s:?}: {k:?} is not a variable name"));
        }
        if k == "UA_AUDIO" {
            return Err("UA_AUDIO: device tests stay silent".into());
        }
        env.push((k.to_string(), v.to_string()));
    }
    Ok(Variant { name: name.to_string(), env })
}

/// The run order: A, then each variant, then back (A B B A; A B C C B A), `rounds` times. Each run is
/// (variant index, run name `<variant><n>`).
pub fn order(variants: &[Variant], rounds: usize) -> Vec<(usize, String)> {
    let mut seq: Vec<usize> = Vec::new();
    for _ in 0..rounds.max(1) {
        let fwd: Vec<usize> = (0..variants.len()).collect();
        seq.extend(&fwd);
        seq.extend(fwd.iter().rev());
    }
    let mut count = vec![0usize; variants.len()];
    seq.into_iter()
        .map(|i| {
            count[i] += 1;
            (i, format!("{}{}", variants[i].name, count[i]))
        })
        .collect()
}

/// One finished run.
#[derive(Debug, Clone)]
pub struct Run {
    pub name: String,
    pub variant: usize,
    pub stats: Option<RunStats>,
    pub picture: PicResult,
    pub log_ids: Vec<String>,
    /// why the run does not count (no end, a launch that was not ours, a differing picture)
    pub dropped: Option<String>,
}

fn mean(v: &[f64]) -> f64 {
    if v.is_empty() {
        0.0
    } else {
        v.iter().sum::<f64>() / v.len() as f64
    }
}

/// The table: one row per variant over its kept runs; with `full`, one row per run and its threads.
pub fn table(variants: &[Variant], runs: &[Run], full: bool) -> String {
    let mut o = String::new();
    o += "variant  runs  fps    min   p50   p90   p90max  >50ms  loads  mem_min  rss_max  temp  top threads (% of a core)     picture        log\n";
    for (vi, v) in variants.iter().enumerate() {
        let mine: Vec<&Run> = runs.iter().filter(|r| r.variant == vi).collect();
        let kept: Vec<&RunStats> = mine.iter().filter(|r| r.dropped.is_none()).filter_map(|r| r.stats.as_ref()).collect();
        // (a differing run first, else the last run that had pictures, else "none")
        let pic = mine
            .iter()
            .find(|r| !r.picture.passed())
            .or_else(|| mine.iter().rev().find(|r| r.picture.compared > 0))
            .map(|r| r.picture.text())
            .unwrap_or_else(|| "none".into());
        let mut ids: Vec<String> = mine.iter().flat_map(|r| r.log_ids.clone()).collect();
        ids.sort();
        ids.dedup();
        let log = if ids.is_empty() { "-".to_string() } else { ids.join(",") };
        if kept.is_empty() {
            o += &format!("{:<8} {}/{}   (no run counts)  {}\n", v.name, 0, mine.len(), mine.iter().filter_map(|r| r.dropped.clone()).collect::<Vec<_>>().join("; "));
            continue;
        }
        let f = |g: &dyn Fn(&RunStats) -> f64| mean(&kept.iter().map(|s| g(s)).collect::<Vec<_>>());
        let top = top_threads(&kept, 3);
        o += &format!(
            "{:<8} {}/{}   {:<6.1} {:<5.1} {:<5.1} {:<5.1} {:<7.1} {:<6.1} {:<6.1} {:<8} {:<8} {:<5.0} {:<30} {:<14} {}\n",
            v.name,
            kept.len(),
            mine.len(),
            f(&|s| s.fps),
            kept.iter().map(|s| s.min_fps).fold(f64::INFINITY, f64::min),
            f(&|s| s.p50),
            f(&|s| s.p90),
            kept.iter().map(|s| s.worst_p90).fold(0.0, f64::max),
            f(&|s| play_over50(s) as f64),
            f(&|s| s.load_stalls.len() as f64),
            kept.iter().map(|s| s.mem_min_mb).filter(|&m| m >= 0).min().unwrap_or(-1),
            kept.iter().map(|s| s.rss_max_mb).max().unwrap_or(-1),
            kept.iter().map(|s| s.temp_max_c).fold(0.0, f64::max),
            top,
            pic,
            log
        );
    }
    // the stutters' causes (frames.c's [hitch] lines), per variant over its kept runs
    for (vi, v) in variants.iter().enumerate() {
        let hs: Vec<&Hitch> = runs.iter().filter(|r| r.variant == vi && r.dropped.is_none()).filter_map(|r| r.stats.as_ref()).flat_map(|s| s.hitches.iter()).collect();
        let (load, play): (Vec<&Hitch>, Vec<&Hitch>) = hs.iter().partition(|h| h.load);
        if !play.is_empty() {
            o += &format!("{} stutters in play: {}\n", v.name, causes_line(&play));
        }
        if !load.is_empty() {
            let total: f64 = load.iter().map(|h| h.ms).sum();
            let worst = load.iter().map(|h| h.ms).fold(0.0, f64::max);
            o += &format!("{} load stalls (not play): {} frames over 50 ms, {total:.0} ms in all, the longest {worst:.0} ms\n", v.name, load.len());
        }
    }
    if full {
        o += "\nrun      fps    p50   p90   >50ms  loads  windows  cpu MHz  ended / dropped\n";
        for r in runs {
            match &r.stats {
                Some(s) => {
                    o += &format!(
                        "{:<8} {:<6.1} {:<5.1} {:<5.1} {:<6} {:<6} {:<8} {:<8.0} {}{}\n",
                        r.name,
                        s.fps,
                        s.p50,
                        s.p90,
                        play_over50(s),
                        s.load_stalls.len(),
                        s.windows,
                        s.cpu_mhz,
                        s.ended,
                        r.dropped.as_ref().map(|d| format!(" -- DROPPED: {d}")).unwrap_or_default()
                    );
                    let th: Vec<String> = s.threads.iter().take(8).map(|(n, p)| format!("{n} {p:.0}")).collect();
                    o += &format!("         threads: {}\n", th.join(", "));
                    for h in &s.hitches {
                        o += &format!("         {} {:.0} ms at {:.1} s (frame {}): {}\n", if h.load { "load stall" } else { "stutter" }, h.ms, h.at_s, h.frame, h.cause);
                    }
                }
                None => o += &format!("{:<8} -- {}\n", r.name, r.dropped.clone().unwrap_or_default()),
            }
            for f in &r.picture.failures {
                o += &format!("         picture: {f}\n");
            }
        }
    }
    o
}

/// `6 frames over 50 ms: scene load 3 (worst 149 ms), GC 2, main thread work 1`: the causes by count (their
/// first words), most first, each with its worst frame
pub fn causes_line(hs: &[&Hitch]) -> String {
    let mut by: Vec<(String, usize, f64)> = Vec::new();
    for h in hs {
        let k = h.cause.split(" (").next().unwrap_or("").to_string();
        match by.iter_mut().find(|x| x.0 == k) {
            Some(x) => {
                x.1 += 1;
                x.2 = x.2.max(h.ms);
            }
            None => by.push((k, 1, h.ms)),
        }
    }
    by.sort_by(|a, b| b.1.cmp(&a.1).then(b.2.partial_cmp(&a.2).unwrap()));
    let parts: Vec<String> = by.iter().map(|(k, n, w)| format!("{k} {n} (worst {w:.0} ms)")).collect();
    let next = by.first().map(|(k, ..)| next_step(k)).unwrap_or("");
    format!("{} frames over 50 ms: {}; next: {next}", hs.len(), parts.join(", "))
}

/// What to try first for a cause (docs/performance.md#3-hitches has the rest).
pub fn next_step(cause: &str) -> &'static str {
    match cause {
        "shader compile" => "UA_GL_PROGCACHE=1 (programs linked before load from the host's cache) or the game's own shader warm-up",
        "GC" => "UA_GC_BUDGET / UA_GC_TIGHT (runtime.md), or the game's own collections at loads (performance.md#3-hitches)",
        "scene load" => "allowed behind a loading screen; in play: the learning run's JIT list (UA_JIT_WARM=read, porting.md) and UA_HITCH_TRACE=50 + pmu-dev hitchsum on it",
        "file I/O" => "the data read in play: smaller files (the textures step), or the read moved behind a load",
        "log writes" => "[convert.settings] stack_trace_types (symptoms.toml stack-trace-every-log), or the game's own logging",
        "main thread work" => "the learning run's JIT list (first-time compiles: UA_JIT_WARM=read), then UA_HITCH_TRACE=50 + pmu-dev hitchsum",
        "render thread work" => "UA_HITCH_TRACE=50 UA_HITCH_THREADS=UnityGfxDeviceW + pmu-dev hitchsum",
        "CPU taken by other threads or processes" => "the handheld's other processes (the frontend, a sync) during the run",
        _ => "UA_HITCH_TRACE=50 UA_HITCH_THREADS=UnityMain,UnityGfxDeviceW + pmu-dev hitchsum",
    }
}

/// A run's frames over 50 ms in play: the [fps] windows' count less the loads' (`[hitch]` lines a load explains).
pub fn play_over50(s: &RunStats) -> u32 {
    s.over50.saturating_sub(s.load_stalls.len() as u32)
}

fn top_threads(kept: &[&RunStats], n: usize) -> String {
    let mut sum: Vec<(String, f64)> = Vec::new();
    for s in kept {
        for (name, p) in &s.threads {
            match sum.iter_mut().find(|x| &x.0 == name) {
                Some(x) => x.1 += p / kept.len() as f64,
                None => sum.push((name.clone(), p / kept.len() as f64)),
            }
        }
    }
    sum.sort_by(|a, b| b.1.partial_cmp(&a.1).unwrap());
    let v: Vec<String> = sum.iter().take(n).map(|(n, p)| format!("{} {:.0}", short(n), p)).collect();
    if v.is_empty() {
        "-".into()
    } else {
        v.join(" ")
    }
}

fn short(n: &str) -> String {
    n.chars().take(10).collect()
}

/// Whether runs keep up with their panel: fps within 1 % of the refresh, p90 under 1.08 frame periods
/// (at least 1.5 ms over one period: a fast panel's frame times jitter by about that much in absolute
/// terms, muOS's 9.3 ms period read 10.7 at p90 with every frame on time; a missed refresh is a whole
/// period more), no frame over 50 ms (a run with a differing picture does not count). The panel's refresh is read
/// from each run's log (metrics::refresh_hz), 60 Hz when no log line tells it. On the G350, the done
/// goal's device, that is the 60 fps bar itself.
pub fn verdict(variants: &[Variant], runs: &[Run], g350: bool) -> String {
    let mut parts = Vec::new();
    for (vi, v) in variants.iter().enumerate() {
        let kept: Vec<&RunStats> = runs.iter().filter(|r| r.variant == vi && r.dropped.is_none()).filter_map(|r| r.stats.as_ref()).collect();
        if kept.is_empty() {
            parts.push(format!("{}: no run counts", v.name));
            continue;
        }
        let fps = mean(&kept.iter().map(|s| s.fps).collect::<Vec<_>>());
        // (judged per run: each run's p90 over its windows; the worst single window is shown, not judged)
        let p90 = kept.iter().map(|s| s.p90).fold(0.0, f64::max);
        let worst_win = kept.iter().map(|s| s.worst_p90).fold(0.0, f64::max);
        let hitches: u32 = kept.iter().map(|s| play_over50(s)).sum();
        let loads: Vec<f64> = kept.iter().flat_map(|s| s.load_stalls.iter().cloned()).collect();
        let known: Vec<f64> = kept.iter().filter_map(|s| s.refresh_hz).collect();
        let hz = if known.is_empty() { 60.0 } else { mean(&known) };
        let period = 1000.0 / hz;
        // (flips paced below the panel's refresh: a frame shows for one or two panel periods, its time jitters by one)
        let panels: Vec<f64> = kept.iter().filter_map(|s| s.panel_hz).filter(|p| *p > hz * 1.01).collect();
        let jitter = if panels.is_empty() { 1.5 } else { 1000.0 / panels.iter().cloned().fold(f64::INFINITY, f64::min) };
        let ok = fps >= 0.99 * hz && p90 < (1.08 * period).max(period + jitter) && hitches == 0;
        let what = match (g350, ok) {
            (true, true) => "meets the 60 fps bar".to_string(),
            (true, false) => "below the 60 fps bar".to_string(),
            (false, true) => format!("keeps up with its {hz:.1} Hz panel"),
            (false, false) => format!("below its {hz:.1} Hz panel"),
        };
        let load_txt = if loads.is_empty() {
            String::new()
        } else {
            format!("; loads: {} frames > 50 ms, {:.0} ms in all, the longest {:.0} ms", loads.len(), loads.iter().sum::<f64>(), loads.iter().cloned().fold(0.0, f64::max))
        };
        parts.push(format!(
            "{}: {what} ({fps:.1} fps, p90 max {p90:.1} ms (worst window {worst_win:.1}), {hitches} frames > 50 ms in play{load_txt}{})",
            v.name,
            if known.is_empty() { "; refresh not in the log: 60 Hz assumed" } else { "" }
        ));
    }
    parts.join("; ")
}

#[cfg(test)]
mod tests {
    use super::*;

    fn v(n: &str) -> Variant {
        Variant { name: n.into(), env: vec![] }
    }

    #[test]
    fn variants() {
        let b = parse_variant("B:UA_X=1,UA_Y=a=b").unwrap();
        assert_eq!(b.name, "B");
        assert_eq!(b.env, vec![("UA_X".into(), "1".into()), ("UA_Y".into(), "a=b".into())]);
        assert_eq!(parse_variant("C").unwrap().env, vec![]);
        assert!(parse_variant("B:UA_AUDIO=1").is_err());
        assert!(parse_variant("bad name:X=1").is_err());
        assert!(parse_variant("B:X").is_err());
    }

    #[test]
    fn a_b_b_a() {
        let names = |vs: &[Variant], r| order(vs, r).into_iter().map(|x| x.1).collect::<Vec<_>>();
        assert_eq!(names(&[v("A"), v("B")], 1), ["A1", "B1", "B2", "A2"]);
        assert_eq!(names(&[v("A"), v("B"), v("C")], 1), ["A1", "B1", "C1", "C2", "B2", "A2"]);
        assert_eq!(names(&[v("A")], 2), ["A1", "A2", "A3", "A4"]);
    }

    fn stats(fps: f64, p90: f64, hitch: u32) -> RunStats {
        RunStats {
            windows: 4,
            fps,
            min_fps: fps - 1.0,
            p50: 16.6,
            p90,
            worst_p90: p90,
            over50: hitch,
            load_stalls: vec![],
            worst_ms: 30.0,
            mem_min_mb: 300,
            rss_max_mb: 400,
            temp_max_c: 70.0,
            cpu_mhz: 1512.0,
            threads: vec![("UnityMain".into(), 80.0), ("UnityGfxDeviceW".into(), 40.0)],
            ended: "ran the full 60 s: stopping the game".into(),
            refresh_hz: Some(60.0),
            panel_hz: None,
            hitches: vec![],
        }
    }

    fn run(name: &str, vi: usize, s: RunStats, dropped: Option<&str>) -> Run {
        Run { name: name.into(), variant: vi, stats: Some(s), picture: PicResult::default(), log_ids: vec![], dropped: dropped.map(String::from) }
    }

    #[test]
    fn table_and_verdict() {
        let vs = [v("A"), v("B")];
        let mut bad_pic = run("B2", 1, stats(70.0, 14.0, 0), Some("picture differs"));
        bad_pic.picture.compared = 1;
        bad_pic.picture.failures.push("shot-1.ppm: 3 pixels".into());
        let mut a2 = run("A2", 0, stats(59.6, 17.1, 0), None);
        a2.picture = PicResult { compared: 2, same: 2, ..Default::default() };
        let runs = vec![run("A1", 0, stats(59.8, 16.9, 1), None), run("B1", 1, stats(60.0, 16.6, 0), None), bad_pic, a2, run("A3", 0, stats(59.6, 17.1, 0), Some("no end"))];
        let t = table(&vs, &runs, false);
        let rows: Vec<&str> = t.lines().collect();
        assert_eq!(rows.len(), 3, "{t}");
        assert!(rows[1].starts_with("A        2/3   59.7"), "{t}");
        assert!(rows[1].contains("same 2/2"), "{t}");
        // (the dropped run's 70 fps is not in B's numbers)
        assert!(rows[2].starts_with("B        1/2   60.0"), "{t}");
        assert!(rows[2].contains("DIFFERS 1/1"), "{t}");
        assert!(rows[1].contains("UnityMain 80 UnityGfxDe 40"), "{t}");
        let full = table(&vs, &runs, true);
        assert!(full.contains("B2       70.0") && full.contains("DROPPED: picture differs") && full.contains("picture: shot-1.ppm: 3 pixels"), "{full}");
        let vd = verdict(&vs, &runs, true);
        assert!(vd.starts_with("A: below the 60 fps bar (59.7 fps, p90 max 17.1 ms (worst window 17.1), 1 frames > 50 ms in play); B: meets the 60 fps bar"), "{vd}");
        let steady = vec![run("A1", 0, stats(60.3, 16.9, 0), None)];
        assert!(verdict(&vs[..1], &steady, true).starts_with("A: meets the 60 fps bar"), "the G350's steady 60 is 16.9 ms p90");
    }

    #[test]
    fn stutter_causes_summed() {
        let h = |ms: f64, c: &str| Hitch { ms, cause: c.into(), ..Default::default() };
        let mut a1 = stats(57.0, 17.0, 3);
        a1.hitches = vec![h(149.0, "scene load"), h(60.0, "GC (a garbage collection)"), h(80.0, "scene load")];
        let mut a2 = stats(57.0, 17.0, 1);
        a2.hitches = vec![h(70.0, "main thread work (60 of 80 ms on a CPU: UA_HITCH_TRACE=50 names it)")];
        let runs = vec![run("A1", 0, a1, None), run("A2", 0, a2, None)];
        let t = table(&[v("A")], &runs, false);
        assert!(t.contains("A stutters in play: 4 frames over 50 ms: scene load 2 (worst 149 ms), main thread work 1 (worst 70 ms), GC 1 (worst 60 ms); next: allowed behind a loading screen"), "{t}");
        assert!(next_step("GC").starts_with("UA_GC_BUDGET") && next_step("waiting").starts_with("UA_HITCH_TRACE"));
        let full = table(&[v("A")], &runs, true);
        assert!(full.contains("stutter 149 ms at 0.0 s (frame 0): scene load\n"), "{full}");
    }

    /// The perfect bar counts play only: a load's stalls are reported apart, with their lengths.
    #[test]
    fn loads_do_not_fail_the_bar() {
        let vs = [v("A")];
        let mut s = stats(60.0, 16.9, 2);
        s.load_stalls = vec![149.0, 80.0];
        s.hitches = vec![Hitch { ms: 149.0, cause: "scene load".into(), load: true, ..Default::default() }, Hitch { ms: 80.0, cause: "scene load".into(), load: true, ..Default::default() }];
        let runs = vec![run("A1", 0, s.clone(), None)];
        let vd = verdict(&vs, &runs, true);
        assert!(vd.starts_with("A: meets the 60 fps bar") && vd.contains("0 frames > 50 ms in play; loads: 2 frames > 50 ms, 229 ms in all, the longest 149 ms"), "{vd}");
        let t = table(&vs, &runs, false);
        assert!(t.contains("A load stalls (not play): 2 frames over 50 ms, 229 ms in all, the longest 149 ms") && !t.contains("stutters in play"), "{t}");
        s.over50 = 3; // (one more, in play)
        assert!(verdict(&vs, &[run("A1", 0, s, None)], true).starts_with("A: below"));
    }

    #[test]
    fn judged_against_each_panel() {
        let vs = [v("A")];
        // Knulli: a 59.5 Hz panel (p50 16.8 ms), 59.6 fps, p90 18.0 ms: keeps up (16.81 + 1.5 = 18.31)
        let mut k = stats(59.6, 18.0, 0);
        k.refresh_hz = Some(59.5);
        assert!(verdict(&vs, &[run("A1", 0, k.clone(), None)], false).starts_with("A: keeps up with its 59.5 Hz panel"));
        // (the same run judged as if at 61 Hz fails its fps; p90 past the allowance fails; one frame over 50 ms always fails)
        let mut k61 = k.clone();
        k61.refresh_hz = Some(61.0);
        assert!(verdict(&vs, &[run("A1", 0, k61, None)], false).starts_with("A: below its 61.0 Hz panel"));
        // (a worse single window is shown, not judged: Knulli's 18.5 ms window in a run of 18.0)
        let mut kw = k.clone();
        kw.worst_p90 = 18.5;
        let vw = verdict(&vs, &[run("A1", 0, kw, None)], false);
        assert!(vw.starts_with("A: keeps up") && vw.contains("worst window 18.5"), "{vw}");
        let mut kp = k.clone();
        kp.p90 = 18.5;
        assert!(verdict(&vs, &[run("A1", 0, kp, None)], false).starts_with("A: below"));
        let mut kh = k.clone();
        kh.over50 = 1;
        assert!(verdict(&vs, &[run("A1", 0, kh, None)], false).starts_with("A: below"));
        // muOS: 107.5 Hz flips, 106.5 fps, p90 10.7 ms: keeps up; 100 fps there does not
        let mut m = stats(106.5, 10.7, 0);
        m.refresh_hz = Some(107.5);
        assert!(verdict(&vs, &[run("A1", 0, m.clone(), None)], false).starts_with("A: keeps up with its 107.5 Hz panel"));
        m.fps = 100.0;
        assert!(verdict(&vs, &[run("A1", 0, m, None)], false).starts_with("A: below its 107.5 Hz panel"));
        // paced at 60 on a 69.8 Hz panel (muOS): p90 20.1 ms keeps up (16.7 + 14.3 ms); 32 ms does not
        let mut pm = stats(60.0, 20.1, 0);
        pm.panel_hz = Some(69.8);
        assert!(verdict(&vs, &[run("A1", 0, pm.clone(), None)], false).starts_with("A: keeps up with its 60.0 Hz panel"));
        pm.p90 = 32.0;
        assert!(verdict(&vs, &[run("A1", 0, pm, None)], false).starts_with("A: below"));
        // no refresh in the log: 60 Hz, said so
        let mut u = stats(60.0, 16.8, 0);
        u.refresh_hz = None;
        assert!(verdict(&vs, &[run("A1", 0, u, None)], false).contains("60 Hz assumed"));
    }
}
