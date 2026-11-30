//! What one run recorded, read back from run.sh's files: the [fps] windows (UA_FPS=5), the samples
//! (temperatures, memory, CPU clock), each thread's CPU over the measured window, and the log's scan
//! against docs/compat/symptoms.toml.
use std::collections::HashMap;

/// One `[fps]` line of frames.c.
#[derive(Debug, Clone, PartialEq)]
pub struct FpsWindow {
    pub fps: f64,
    pub worst_ms: f64,
    pub hitch: u32,
    pub late: u32,
    pub frames: u32,
    pub at_s: f64,
    pub p50: f64,
    pub p90: f64,
    pub rss_mb: i64,
}

fn num_after(line: &str, key: &str) -> Option<f64> {
    let i = line.find(key)? + key.len();
    let rest = line[i..].trim_start();
    let end = rest.find(|c: char| !(c.is_ascii_digit() || c == '.' || c == '-')).unwrap_or(rest.len());
    rest[..end].parse().ok()
}

/// `[fps] 59.8 fps, frame 16.7 avg / 18.0 p99 / 25.1 worst ms, late 0 hitch 0, gc 0 heap 30 MB (299 frames,
/// 1200 total, 25 s) rss 210 MB, p50 16.6 p90 17.0 ms`
pub fn parse_fps(line: &str) -> Option<FpsWindow> {
    let l = &line[line.find("[fps] ")? + 6..];
    let fps: f64 = l.split_whitespace().next()?.parse().ok()?;
    Some(FpsWindow {
        fps,
        worst_ms: num_after(l, "p99 /").unwrap_or(0.0),
        hitch: num_after(l, "hitch").unwrap_or(0.0) as u32,
        late: num_after(l, "late").unwrap_or(0.0) as u32,
        frames: num_after(l, "MB (").or_else(|| num_after(l, "(")).unwrap_or(0.0) as u32,
        at_s: l.find(" total, ").and_then(|i| num_after(&l[i..], "total,")).unwrap_or(0.0),
        p50: num_after(l, "p50").unwrap_or(0.0),
        p90: num_after(l, "p90").unwrap_or(0.0),
        rss_mb: num_after(l, "rss").unwrap_or(-1.0) as i64,
    })
}

/// A run's numbers over its measured window (from `from_s` seconds of the game's clock on).
#[derive(Debug, Clone, Default, PartialEq)]
pub struct RunStats {
    pub windows: usize,
    pub fps: f64,
    pub min_fps: f64,
    pub p50: f64,
    pub p90: f64,
    pub worst_p90: f64,
    pub over50: u32,
    pub worst_ms: f64,
    pub mem_min_mb: i64,
    pub rss_max_mb: i64,
    pub temp_max_c: f64,
    pub cpu_mhz: f64,
    /// (thread name, % of one core) by CPU over the window, most first
    pub threads: Vec<(String, f64)>,
    pub ended: String,
    /// the panel's refresh (Hz): measured from the flips, else the display's mode; None: not logged
    pub refresh_hz: Option<f64>,
}

fn median(v: &mut [f64]) -> f64 {
    if v.is_empty() {
        return 0.0;
    }
    v.sort_by(|a, b| a.partial_cmp(b).unwrap());
    v[v.len() / 2]
}

/// The panel's refresh as the run's log tells it: ua_host's fbdev path measures it from back-to-back
/// flips (`[fbdev] refresh 59.80 Hz measured from the flips`; the mode's own timings can be far off:
/// muOS on the RG34XX-SP flips at 107.5 Hz with a 59.968 Hz mode), else the mode (`[fbdev] mode refresh
/// 59.20 Hz`, SDL's `[display] fullscreen 640x480, 60 Hz, ...`).
pub fn refresh_hz(log: &str) -> Option<f64> {
    let find = |pre: &str, key: &str| {
        log.lines().rev().filter(|l| l.contains(pre)).find_map(|l| {
            let i = l.find(key)?;
            l[..i].trim_end().rsplit(|c: char| c == ' ' || c == ',').next()?.parse::<f64>().ok()
        })
    };
    // (frames ua_host paces show at that rate, whatever the panel's: `[fbdev] flips paced at 60.0 fps
    // (refresh 69.7 Hz; ...)`, a game capped at 60 on muOS's 107.5 Hz panel)
    let paced = log.lines().rev().find(|l| l.contains("[fbdev] flips paced at ")).and_then(|l| {
        let r = &l[l.find("paced at ")? + 9..];
        r.split_whitespace().next()?.parse::<f64>().ok()
    });
    // (the last word of the two: positions counted from the end, the smaller one is the later line)
    let unpaced_after = match (
        log.lines().rev().position(|l| l.contains("[fbdev] flips no longer paced")),
        log.lines().rev().position(|l| l.contains("[fbdev] flips paced at ")),
    ) {
        (Some(u), Some(p)) => u < p,
        _ => false,
    };
    paced
        .filter(|_| !unpaced_after)
        .or_else(|| find("[fbdev] refresh ", " Hz measured"))
        .or_else(|| find("[fbdev] mode refresh ", " Hz"))
        .or_else(|| find("[display] ", " Hz, swap interval"))
        .filter(|h| *h > 20.0 && *h < 250.0)
}

pub fn stats(log: &str, samp: &str, thr: &str, from_s: f64) -> RunStats {
    let mut st = RunStats { mem_min_mb: -1, rss_max_mb: -1, ..Default::default() };
    let w: Vec<FpsWindow> = log.lines().filter_map(parse_fps).filter(|w| w.at_s >= from_s).collect();
    st.windows = w.len();
    if !w.is_empty() {
        let frames: u32 = w.iter().map(|x| x.frames).sum();
        // (frames over the windows' time: each window's frames / its fps is its length)
        let secs: f64 = w.iter().map(|x| if x.fps > 0.0 { x.frames as f64 / x.fps } else { 0.0 }).sum();
        st.fps = if secs > 0.0 { frames as f64 / secs } else { 0.0 };
        st.min_fps = w.iter().map(|x| x.fps).fold(f64::INFINITY, f64::min);
        st.p50 = median(&mut w.iter().map(|x| x.p50).collect::<Vec<_>>());
        st.p90 = median(&mut w.iter().map(|x| x.p90).collect::<Vec<_>>());
        st.worst_p90 = w.iter().map(|x| x.p90).fold(0.0, f64::max);
        st.over50 = w.iter().map(|x| x.hitch).sum();
        st.worst_ms = w.iter().map(|x| x.worst_ms).fold(0.0, f64::max);
        st.rss_max_mb = w.iter().map(|x| x.rss_mb).max().unwrap_or(-1);
    }
    // samples: t cpu_khz temp0 temp1 mem_available rss gpu
    let mut mhz = Vec::new();
    for l in samp.lines() {
        let f: Vec<&str> = l.split_whitespace().collect();
        if f.len() < 6 {
            continue;
        }
        let t: f64 = f[0].parse().unwrap_or(0.0);
        let num = |i: usize| f[i].parse::<f64>().ok();
        for i in [2, 3] {
            if let Some(c) = num(i) {
                let c = if c > 1000.0 { c / 1000.0 } else { c };
                st.temp_max_c = st.temp_max_c.max(c);
            }
        }
        if t >= from_s {
            if let Some(a) = num(4) {
                st.mem_min_mb = if st.mem_min_mb < 0 { a as i64 } else { st.mem_min_mb.min(a as i64) };
            }
            if let Some(r) = num(5) {
                st.rss_max_mb = st.rss_max_mb.max(r as i64);
            }
            if let Some(k) = num(1) {
                mhz.push(k / 1000.0);
            }
        }
    }
    st.cpu_mhz = median(&mut mhz);
    st.threads = thread_cpu(thr);
    st.refresh_hz = refresh_hz(log);
    st.ended = log
        .lines()
        .rev()
        .find(|l| l.starts_with("[pmutest] ") && !l.ends_with(" end") && !l.contains(" start "))
        .map(|l| l.trim_start_matches("[pmutest] ").to_string())
        .unwrap_or_else(|| "no end line".into());
    st
}

/// `A|B uptime tid ticks name` lines -> each thread's % of one core between A and B (ticks are 1/100 s).
pub fn thread_cpu(thr: &str) -> Vec<(String, f64)> {
    let mut a: HashMap<String, (f64, f64, String)> = HashMap::new();
    let mut b: HashMap<String, (f64, f64, String)> = HashMap::new();
    for l in thr.lines() {
        let f: Vec<&str> = l.split_whitespace().collect();
        if f.len() < 5 {
            continue;
        }
        let (Ok(up), Ok(ticks)) = (f[1].parse::<f64>(), f[3].parse::<f64>()) else { continue };
        let e = (up, ticks, f[4].to_string());
        match f[0] {
            "A" => {
                a.insert(f[2].to_string(), e);
            }
            "B" => {
                b.insert(f[2].to_string(), e);
            }
            _ => {}
        }
    }
    let mut by_name: HashMap<String, f64> = HashMap::new();
    for (tid, (ub, tb, name)) in &b {
        let Some((ua, ta, _)) = a.get(tid) else { continue };
        let dt = ub - ua;
        if dt > 0.0 {
            *by_name.entry(name.clone()).or_default() += (tb - ta) / dt; // ticks/s = % of a core
        }
    }
    let mut v: Vec<(String, f64)> = by_name.into_iter().collect();
    v.sort_by(|x, y| y.1.partial_cmp(&x.1).unwrap().then(x.0.cmp(&y.0)));
    v
}

/// The log against the known failures: the ids of the rows it matches.
pub fn log_scan(log: &str) -> Vec<String> {
    let Ok(rows) = super::super::diagnose::parse(super::super::diagnose::TABLE) else { return vec![] };
    let Ok(mut m) = super::super::diagnose::Matcher::new(rows) else { return vec![] };
    m.scan_text("log", log);
    m.rows.iter().zip(&m.hits).filter(|(_, h)| h.count > 0).map(|(r, _)| r.id.clone()).collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    const L1: &str = "[fps] 59.8 fps, frame 16.7 avg / 18.0 p99 / 25.1 worst ms, late 0 hitch 0, gc 0 heap 30 MB (299 frames, 1200 total, 25 s) rss 210 MB, p50 16.6 p90 17.0 ms";
    const L2: &str = "[fps] 50.0 fps, frame 20.0 avg / 60.0 p99 / 80.0 worst ms, late 12 hitch 2, gc 1 heap 31 MB (250 frames, 1450 total, 30 s) rss 215 MB, shown 1.0 avg / 2.0 worst ms after the swap (3 buffers, queue 0.1, gate 0.2 ms a frame), p50 18.0 p90 24.0 ms";

    #[test]
    fn fps_lines() {
        let w = parse_fps(L1).unwrap();
        assert_eq!((w.fps, w.hitch, w.late, w.frames, w.at_s, w.p50, w.p90, w.rss_mb), (59.8, 0, 0, 299, 25.0, 16.6, 17.0, 210));
        let w = parse_fps(&format!("I/ua_host: {L2}")).unwrap();
        assert_eq!((w.hitch, w.late, w.frames, w.at_s, w.p90, w.worst_ms), (2, 12, 250, 30.0, 24.0, 80.0));
        assert!(parse_fps("[fps] nothing").is_none());
        assert!(parse_fps("I/Unity: hello").is_none());
    }

    #[test]
    fn run_stats() {
        let early = L1.replace("25 s)", "5 s)");
        let log = format!("[pmutest] r1 start 10:00:00 secs 60 window 10\n{early}\n{L1}\n{L2}\n[pmutest] ran the full 60 s: stopping the game\nexit 0\n[pmutest] r1 end\n");
        let samp = "0 1200000 55000 50000 500 100 -\n12 1512000 61000 58000 420 230 50\n20 1512000 64000 60000 410 240 60\n";
        let thr = "A 100.0 501 1000 UnityMain\nA 100.0 502 200 UnityGfxDevice\nB 150.0 501 5000 UnityMain\nB 150.0 502 1700 UnityGfxDevice\nB 150.0 503 10 newthread\n";
        let s = stats(&log, samp, thr, 10.0);
        assert_eq!(s.windows, 2);
        assert!((s.fps - 549.0 / (299.0 / 59.8 + 250.0 / 50.0)).abs() < 1e-9);
        assert_eq!((s.min_fps, s.over50, s.worst_ms, s.worst_p90), (50.0, 2, 80.0, 24.0));
        assert_eq!((s.mem_min_mb, s.rss_max_mb, s.temp_max_c, s.cpu_mhz), (410, 240, 64.0, 1512.0));
        assert_eq!(s.threads, vec![("UnityMain".to_string(), 80.0), ("UnityGfxDevice".to_string(), 30.0)]);
        assert_eq!(s.ended, "ran the full 60 s: stopping the game");
    }

    #[test]
    fn refresh_from_the_log() {
        assert_eq!(refresh_hz("[display] fullscreen 640x480, 60 Hz, swap interval 1\n"), Some(60.0));
        assert_eq!(refresh_hz("[fbdev] mode refresh 59.20 Hz (its timings)\n"), Some(59.2));
        // (the flips' measurement wins over the mode: muOS's panel)
        assert_eq!(refresh_hz("[fbdev] mode refresh 59.97 Hz (its timings)\nx\n[fbdev] refresh 107.50 Hz measured from the flips\n"), Some(107.5));
        assert_eq!(refresh_hz("[display] auto: fbdev (/dev/fb0 and an fbdev-only libEGL)\nOpenSL: 48000 Hz\n"), None);
        // (paced flips: the paced rate, unless pacing let go later; unsung-warriors on muOS, 2026-11-30)
        let paced = "[fbdev] mode refresh 59.97 Hz (its timings)\n[fbdev] flips paced at 60.0 fps (refresh 69.7 Hz; UA_FB_PACE=auto)\n";
        assert_eq!(refresh_hz(paced), Some(60.0));
        let let_go = format!("{paced}[fbdev] flips no longer paced (refresh 107.4 Hz)\n[fbdev] refresh 107.50 Hz measured from the flips\n");
        assert_eq!(refresh_hz(&let_go), Some(107.5));
    }

    #[test]
    fn scan_uses_the_table() {
        let ids = log_scan("I/Unity: x\nDllNotFoundException: fmodstudio\n");
        assert_eq!(ids, vec!["fmod-dll-not-found".to_string()]);
    }
}
