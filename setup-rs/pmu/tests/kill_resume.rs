//! A conversion stopped at any point resumes to the same files: `pmu convert` on made-up data (crates/convert/tests/madeup)
//! is stopped with PMU_TEST_KILL_AT=<n> (convert's job.rs kill_point: an abort, as a power cut that leaves what was synced)
//! at every point where it changes the card (a deferred file written or moved, a batch synced, its renames listed,
//! each rename, the renames synced, the marks journaled, a journal written but not renamed), then run again (stopped once
//! more at another point, then to the end), and every file it leaves, the journal included, must be the uninterrupted
//! run's, byte for byte. Needs $PMU_TPK (skipped without). Slow in a debug build: `cargo test --release -p pmu --test kill_resume`.
#[path = "../../crates/convert/tests/madeup/mod.rs"]
mod madeup;

use std::fs;
use std::path::Path;
use std::process::Command;

fn copy_tree(src: &Path, dst: &Path) {
    fs::create_dir_all(dst).unwrap();
    for e in fs::read_dir(src).unwrap() {
        let e = e.unwrap();
        let (s, d) = (e.path(), dst.join(e.file_name()));
        if e.file_type().unwrap().is_dir() {
            copy_tree(&s, &d);
        } else {
            fs::copy(&s, &d).unwrap();
        }
    }
}

/// Every file (its bytes' CRC-32 and size) under top, sorted; the scratch folder and the lock left out.
fn tree(top: &Path) -> Vec<String> {
    fn walk(top: &Path, rel: &str, out: &mut Vec<String>) {
        for e in fs::read_dir(top.join(rel)).unwrap() {
            let e = e.unwrap();
            let n = e.file_name().to_string_lossy().into_owned();
            let r = if rel.is_empty() { n } else { format!("{rel}/{n}") };
            if e.file_type().unwrap().is_dir() {
                walk(top, &r, out);
            } else {
                let b = fs::read(e.path()).unwrap();
                out.push(format!("{r} {} {:08x}", b.len(), crc32fast::hash(&b)));
            }
        }
    }
    let mut out = Vec::new();
    walk(top, "", &mut out);
    out.sort();
    out
}

/// One run of `pmu convert` on dir/Data (in place); kill: PMU_TEST_KILL_AT. Returns whether it was stopped there.
fn run(dir: &Path, args: &[String], kill: Option<usize>) -> bool {
    let mut c = Command::new(env!("CARGO_BIN_EXE_pmu"));
    c.arg("convert").arg("Data").args(args).current_dir(dir);
    match kill {
        Some(n) => c.env("PMU_TEST_KILL_AT", n.to_string()),
        None => c.env_remove("PMU_TEST_KILL_AT"),
    };
    let o = c.output().unwrap();
    let stopped = String::from_utf8_lossy(&o.stderr).contains("PMU_TEST_KILL_AT: stopped");
    if !stopped {
        assert!(o.status.success(), "pmu convert failed (kill {kill:?}): {}", String::from_utf8_lossy(&o.stderr));
    }
    stopped
}

#[test]
fn a_conversion_stopped_anywhere_resumes_to_the_same_files() {
    let Some(db) = madeup::db() else {
        eprintln!("kill_resume: skipped (PMU_TPK: UnityPy's lzma.tpk)");
        return;
    };
    let base = std::env::temp_dir().join(format!("pmu-kill-resume-{}", std::process::id()));
    let _ = fs::remove_dir_all(&base);
    let src = base.join("src");
    madeup::game(&db, &src.join("Data"));
    // (the scene bundle stays out, as in convert_golden)
    let _ = fs::remove_file(src.join("Data/StreamingAssets/AssetBundles/tmpfont_scenes"));
    fs::write(src.join("cuphead.json"), madeup::CUPHEAD_JSON).unwrap();
    let s = src.display();
    // shaders, settings and audio defer their files; textures defers bundles and plain files with their .resS
    let args: Vec<String> = format!("--config {s}/cuphead.json --steps shaders,settings,textures,audio --set textures.quality=fastest")
        .split(' ')
        .map(String::from)
        .collect();
    let want_dir = base.join("want");
    copy_tree(&src.join("Data"), &want_dir.join("Data"));
    assert!(!run(&want_dir, &args, None));
    let want = tree(&want_dir.join("Data"));
    let mut points = 0;
    for n in 1.. {
        let d = base.join(format!("k{n}"));
        copy_tree(&src.join("Data"), &d.join("Data"));
        if !run(&d, &args, Some(n)) {
            // (past the last point: the run went to its end)
            assert_eq!(tree(&d.join("Data")), want, "an uninterrupted run with PMU_TEST_KILL_AT={n}");
            let _ = fs::remove_dir_all(&d);
            break;
        }
        points = n;
        // stopped again at another point of the resumed run (its own count), then to the end
        let again = 1 + n % 7;
        let _ = run(&d, &args, Some(again));
        assert!(!run(&d, &args, None));
        assert_eq!(tree(&d.join("Data")), want, "stopped at point {n}, then at the resumed run's point {again}");
        let _ = fs::remove_dir_all(&d);
    }
    assert!(points >= 20, "only {points} kill points: the conversion should change the card more often");
    eprintln!("kill_resume: {points} points, each resumed to the same files");
    let _ = fs::remove_dir_all(&base);
}
