//! What one run recorded, read back from run.sh's files: the [fps] windows (UA_FPS=5), the samples
//! (temperatures, memory, CPU clock), each thread's CPU over the measured window, the log's scan
//! against docs/compat/symptoms.toml, and each frame over 50 ms with what happened at it (ua_host's
//! `[hitch]` lines: frames.c's hitch causes) and the cause that explains it best.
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
    /// of over50, the frames in loads (`[hitch]` lines that is_load()), and their lengths (ms)
    pub load_stalls: Vec<f64>,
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
    /// the panel's own refresh when ua_host paces the flips below it (`[fbdev] flips paced at 60.0 fps (refresh 69.8 Hz`):
    /// a paced frame is shown for one or two of its periods, so its frame times jitter by one panel period
    pub panel_hz: Option<f64>,
    /// the frames over 50 ms in the measured window, with their causes
    pub hitches: Vec<Hitch>,
}

/// One `[hitch]` line of frames.c: a frame over 50 ms and what changed over its last two frames.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct Hitch {
    pub ms: f64,
    pub at_s: f64,
    pub frame: u64,
    /// the last two frames' length, and UnityMain's and the render thread's CPU in them (ms; -1 unknown)
    pub span_ms: f64,
    pub main_ms: f64,
    pub render_ms: f64,
    pub gc: u32,
    pub log_msgs: u32,
    pub log_kb: u32,
    pub shaders: u32,
    pub shader_ms: f64,
    pub scene_before_s: Option<f64>,
    pub disk_mb: f64,
    pub major: u32,
    pub minor: u32,
    pub preempted: u32,
    /// what the game logged in those frames that names a cause (a scene's unload, stack traces)
    pub log_hint: String,
    /// the cause that explains it best (`cause()`)
    pub cause: String,
    /// a load's stall, not a stutter in play: a SceneManager.LoadScene(Async) within the 2 s before it (the scene's
    /// first frames) or Unity's unload of the last scene's assets logged in its frames (`is_load()`)
    pub load: bool,
}

/// Whether a hitch belongs to a load (counted apart from play: the perfect bar is 0 frames over 50 ms in play).
pub fn is_load(h: &Hitch) -> bool {
    h.scene_before_s.is_some() || h.log_hint.contains("unload")
}

/// `[hitch] 87.3 ms at 25.6 s (frame 1530); last 2 frames 104 ms: main 80 ms cpu, render 5 ms cpu, gc 1, log 14 msgs 12 KB,
/// shaders 2 / 38 ms, scene load 0.40 s before, disk 2.1 MB, faults 3 major / 1200 minor, preempted 5`
pub fn parse_hitch(line: &str) -> Option<Hitch> {
    let l = &line[line.find("[hitch] ")? + 8..];
    let ms: f64 = l.split_whitespace().next()?.parse().ok()?;
    let at_s = num_after(l, " ms at")?;
    let mut h = Hitch { ms, at_s, main_ms: -1.0, render_ms: -1.0, span_ms: -1.0, ..Default::default() };
    h.frame = num_after(l, "(frame").unwrap_or(0.0) as u64;
    if let Some(i) = l.find("; last 2 frames") {
        let c = &l[i..];
        h.span_ms = num_after(c, "last 2 frames").unwrap_or(-1.0);
        h.main_ms = num_after(c, "main").unwrap_or(-1.0);
        h.render_ms = num_after(c, "render").unwrap_or(-1.0);
        h.gc = num_after(c, ", gc").or_else(|| num_after(c, ", gc~")).unwrap_or(0.0) as u32;
        if let Some(j) = c.find(", gc~") {
            h.gc = num_after(&c[j..], "gc~").unwrap_or(0.0) as u32;
        }
        h.log_msgs = num_after(c, ", log").unwrap_or(0.0) as u32;
        h.log_kb = num_after(c, "msgs").unwrap_or(0.0) as u32;
        h.shaders = num_after(c, ", shaders").unwrap_or(0.0) as u32;
        h.shader_ms = c.find(", shaders").and_then(|j| num_after(&c[j..], "/")).unwrap_or(0.0);
        h.scene_before_s = num_after(c, ", scene load");
        h.disk_mb = num_after(c, ", disk").unwrap_or(0.0);
        h.major = num_after(c, ", faults").unwrap_or(0.0) as u32;
        h.minor = c.find(", faults").and_then(|j| num_after(&c[j..], "major /")).unwrap_or(0.0) as u32;
        h.preempted = num_after(c, ", preempted").unwrap_or(0.0) as u32;
    }
    Some(h)
}

/// The hitch's cause, the first that holds: shader programs built in it (a third of the frame or more), a garbage
/// collection, a scene load (one started within 2 s, or Unity's unload of the last scene's assets logged), reads
/// from storage (1 MB or more, or 20 major faults), log writes (3 or more messages with stack traces, or 8 KB),
/// the main thread busy (60 % of the two frames), the render thread busy, other processes taking the CPU (5 or
/// more preemptions), else a wait (the GPU, vsync, a lock or sleep: nothing counted ran).
pub fn cause(h: &Hitch) -> String {
    let span = if h.span_ms > 0.0 { h.span_ms } else { h.ms };
    if h.shaders > 0 && h.shader_ms >= h.ms / 3.0 {
        return format!("shader compile ({} programs, {:.0} ms)", h.shaders, h.shader_ms);
    }
    if h.gc > 0 {
        return "GC (a garbage collection)".into();
    }
    if h.scene_before_s.is_some() || h.log_hint.contains("unload") {
        return "scene load".into();
    }
    if h.disk_mb >= 1.0 || h.major >= 20 {
        return format!("file I/O ({:.1} MB read, {} major faults)", h.disk_mb, h.major);
    }
    if (h.log_msgs >= 3 && h.log_hint.contains("stack")) || h.log_kb >= 8 {
        return format!("log writes ({} messages, {} KB)", h.log_msgs, h.log_kb);
    }
    if h.main_ms >= 0.6 * span {
        return format!("main thread work ({:.0} of {:.0} ms on a CPU: UA_HITCH_TRACE=50 names it)", h.main_ms, span);
    }
    if h.render_ms >= 0.6 * span {
        return format!("render thread work ({:.0} of {:.0} ms)", h.render_ms, span);
    }
    if h.preempted >= 5 {
        return format!("CPU taken by other threads or processes ({} preemptions)", h.preempted);
    }
    if h.main_ms < 0.0 {
        return "unknown (no hitch causes in this ua_host)".into();
    }
    "waiting (the GPU, vsync, a lock or a sleep: little ran)".into()
}

/// What the game logged just before a `[hitch]` line (its `log_msgs` Android log messages) that names a cause.
fn log_hint(before: &[&str], msgs: u32) -> String {
    if msgs == 0 {
        return String::new();
    }
    let mut hint = Vec::new();
    let mut seen = 0;
    for l in before.iter().rev().take(400) {
        let is_msg = l.len() > 2 && l.as_bytes()[1] == b'/' && l.contains("): ");
        if l.contains("(Filename:") && !hint.contains(&"stack") {
            hint.push("stack");
        }
        if (l.contains("UnloadTime") || l.contains("Unloading") && l.contains("nused")) && !hint.contains(&"unload") {
            hint.push("unload");
        }
        if is_msg {
            seen += 1;
            if seen >= msgs {
                break;
            }
        }
    }
    hint.join(",")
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

/// The log line where UA_PIC's fixed clock was let go (frames.c / lockstep.c), if the run had one.
pub fn let_go_line(log: &str) -> Option<usize> {
    log.lines().position(|l| l.starts_with("[picture] ") && l.contains("let go after"))
}

/// The panel's refresh a paced run's flips go out on (the paced line's `refresh <Hz>`), unless pacing let go later.
pub fn panel_hz(log: &str) -> Option<f64> {
    let (u, p) = (
        log.lines().rev().position(|l| l.contains("[fbdev] flips no longer paced")),
        log.lines().rev().position(|l| l.contains("[fbdev] flips paced at ")),
    );
    if let (Some(u), Some(p)) = (u, p) {
        if u < p {
            return None;
        }
    }
    let l = log.lines().rev().find(|l| l.contains("[fbdev] flips paced at "))?;
    num_after(l, "(refresh").filter(|h| *h > 20.0 && *h < 250.0)
}

pub fn stats(log: &str, samp: &str, thr: &str, from_s: f64) -> RunStats {
    let mut st = RunStats { mem_min_mb: -1, rss_max_mb: -1, ..Default::default() };
    // (a run with UA_PIC: only the windows after the one the fixed clock was let go in)
    let lines: Vec<&str> = log.lines().collect();
    let first = match let_go_line(log) {
        Some(i) => lines.iter().enumerate().skip(i).find(|(_, l)| parse_fps(l).is_some()).map(|(j, _)| j + 1).unwrap_or(lines.len()),
        None => 0,
    };
    let w: Vec<FpsWindow> = lines[first..].iter().filter_map(|l| parse_fps(l)).filter(|w| w.at_s >= from_s).collect();
    // (the frames over 50 ms the windows count: from the first window's start on)
    let w_start = w.first().map(|x| x.at_s - if x.fps > 0.0 { x.frames as f64 / x.fps } else { 0.0 }).unwrap_or(f64::INFINITY);
    for (i, l) in lines.iter().enumerate().skip(first) {
        if let Some(mut h) = parse_hitch(l) {
            if h.at_s > w_start {
                h.log_hint = log_hint(&lines[..i], h.log_msgs);
                h.cause = cause(&h);
                h.load = is_load(&h);
                if h.load {
                    st.load_stalls.push(h.ms);
                }
                st.hitches.push(h);
            }
        }
    }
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
    st.panel_hz = panel_hz(log);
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
        // (the panel under paced flips: Unsung Warriors on muOS, 2026-11-30)
        assert_eq!(panel_hz(paced), Some(69.7));
        assert_eq!((panel_hz(&let_go), panel_hz("[fbdev] mode refresh 59.97 Hz\n")), (None, None));
    }

    #[test]
    fn hitch_lines_and_causes() {
        let h = parse_hitch("[hitch] 87.3 ms at 25.6 s (frame 1530); last 2 frames 104 ms: main 80 ms cpu, render 5 ms cpu, gc 1, log 14 msgs 12 KB, shaders 2 / 38 ms, scene load 0.40 s before, disk 2.1 MB, faults 3 major / 1200 minor, preempted 5").unwrap();
        assert_eq!((h.ms, h.at_s, h.frame, h.span_ms, h.main_ms, h.render_ms), (87.3, 25.6, 1530, 104.0, 80.0, 5.0));
        assert_eq!((h.gc, h.log_msgs, h.log_kb, h.shaders, h.shader_ms), (1, 14, 12, 2, 38.0));
        assert_eq!((h.scene_before_s, h.disk_mb, h.major, h.minor, h.preempted), (Some(0.4), 2.1, 3, 1200, 5));
        assert!(cause(&h).starts_with("shader compile (2 programs, 38 ms)"));
        // (the old line, no causes; an IL2CPP heap's shrink)
        let old = parse_hitch("[hitch] 149.2 ms at 25.6 s").unwrap();
        assert_eq!((old.ms, old.at_s, old.main_ms), (149.2, 25.6, -1.0));
        assert!(cause(&old).starts_with("unknown"));
        let g = parse_hitch("[hitch] 60.0 ms at 3.0 s (frame 9); last 2 frames 77 ms: main 70 ms cpu, render 4 ms cpu, gc~ 1").unwrap();
        assert_eq!(g.gc, 1);
        assert_eq!(cause(&g), "GC (a garbage collection)");
        let mk = |rest: &str| parse_hitch(&format!("[hitch] 60.0 ms at 3.0 s (frame 9); last 2 frames 80 ms: {rest}")).unwrap();
        assert_eq!(cause(&mk("main 70 ms cpu, render 4 ms cpu, scene load 0.30 s before")), "scene load");
        assert!(cause(&mk("main 10 ms cpu, render 4 ms cpu, disk 3.0 MB")).starts_with("file I/O"));
        assert!(cause(&mk("main 70 ms cpu, render 4 ms cpu")).starts_with("main thread work (70 of 80 ms"));
        assert!(cause(&mk("main 10 ms cpu, render 60 ms cpu")).starts_with("render thread work"));
        assert!(cause(&mk("main 10 ms cpu, render 4 ms cpu, preempted 9")).starts_with("CPU taken"));
        assert!(cause(&mk("main 10 ms cpu, render 4 ms cpu")).starts_with("waiting"));
        let mut lg = mk("main 70 ms cpu, render 4 ms cpu, log 4 msgs 3 KB");
        lg.log_hint = "stack".into();
        assert!(cause(&lg).starts_with("log writes (4 messages"));
        // (the game's lines before the hitch: Unity's unload after a scene load)
        let before = ["I/Unity(1): x", "I/Unity(1): Unloading 4 unused Assets to reduce memory usage. Loaded Objects now: 900.", "I/Unity(1): UnloadTime: 3.1 ms"];
        assert_eq!(log_hint(&before, 2), "unload");
    }

    #[test]
    fn loads_apart_from_play() {
        let w = "[fps] 55.0 fps, frame 18.0 avg / 90.0 p99 / 120.0 worst ms, late 3 hitch 3, gc 0 heap 30 MB (275 frames, 1200 total, 25 s) rss 200 MB, p50 16.6 p90 17.0 ms";
        let log = format!("[hitch] 120.0 ms at 21.0 s (frame 1000); last 2 frames 130 ms: main 100 ms cpu, render 3 ms cpu, scene load 0.30 s before\n\
            I/Unity(1): UnloadTime: 3.1 ms\n[hitch] 70.0 ms at 22.0 s (frame 1010); last 2 frames 80 ms: main 70 ms cpu, render 3 ms cpu, log 1 msgs 1 KB\n\
            [hitch] 60.0 ms at 24.0 s (frame 1100); last 2 frames 75 ms: main 70 ms cpu, render 3 ms cpu, gc 1\n{w}\n");
        let s = stats(&log, "", "", 20.0);
        assert_eq!(s.over50, 3);
        assert_eq!(s.load_stalls, vec![120.0, 70.0]);
        assert_eq!(s.hitches.iter().filter(|h| !h.load).count(), 1);
    }

    #[test]
    fn picture_runs_time_after_letting_go() {
        let w = |at: u32| format!("[fps] 60.0 fps, frame 16.7 avg / 18.0 p99 / 20.0 worst ms, late 0 hitch 0, gc 0 heap 30 MB (300 frames, 1200 total, {at} s) rss 200 MB, p50 16.6 p90 16.9 ms");
        let slow = "[fps] 20.0 fps, frame 50.0 avg / 90.0 p99 / 99.0 worst ms, late 90 hitch 9, gc 0 heap 30 MB (100 frames, 400 total, 25 s) rss 200 MB, p50 50.0 p90 80.0 ms";
        let log = format!("{}\n{slow}\n[hitch] 99.0 ms at 24.0 s\n[picture] frame 930: the fixed clock let go after 22.0 s (0 ms waited ...)\n{}\n[hitch] 70.0 ms at 31.0 s (frame 1300); last 2 frames 90 ms: main 80 ms cpu, render 3 ms cpu\n{}\n{}\n", w(20), w(30), w(35), w(40));
        let s = stats(&log, "", "", 20.0);
        // (the 20 s window and the slow one before letting go out; the one it was let go in out too)
        assert_eq!(s.windows, 2);
        assert_eq!(s.hitches.len(), 1);
        assert_eq!((s.hitches[0].at_s, s.hitches[0].cause.starts_with("main thread work")), (31.0, true));
        assert!(let_go_line(&log).is_some() && let_go_line("x\n").is_none());
    }

    #[test]
    fn scan_uses_the_table() {
        let ids = log_scan("I/Unity: x\nDllNotFoundException: fmodstudio\n");
        assert_eq!(ids, vec!["fmod-dll-not-found".to_string()]);
    }
}
