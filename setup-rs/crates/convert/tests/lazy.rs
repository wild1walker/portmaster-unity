//! The `lazy` step on made-up data: the objects named in `lazy.names` (in another file) are left out of a
//! scene's PreloadData and of the ResourceManager's dependency lists (each entry replaced by one the list's owner
//! loads anyway, so nothing changes length), everything else listed stays in its place, files without such lists
//! are written as they were (also one whose lists can name no file of those objects, which is not read again), the
//! scene file keeps its size, and a second run changes nothing. Needs $PMU_TPK (skipped
//! without).
mod madeup;

use convert::cli::{self, Cli};
use madeup::Obj;
use std::path::{Path, PathBuf};
use unityfs::{DataFile, Options, Value};

fn temp(name: &str) -> PathBuf {
    let d = std::env::temp_dir().join(format!("pmu-lazy-{}-{name}", std::process::id()));
    let _ = std::fs::remove_dir_all(&d);
    std::fs::create_dir_all(&d).unwrap();
    d
}

fn o(class_id: i32, path_id: i64, value: Value) -> Obj {
    Obj {
        class_id,
        path_id,
        value,
    }
}

fn write(data: &Path, rel: &str, b: &[u8]) {
    let p = data.join(rel);
    std::fs::create_dir_all(p.parent().unwrap()).unwrap();
    std::fs::write(p, b).unwrap();
}

/// A list of PPtrs as (file id, path id).
fn pptrs(v: &Value) -> Vec<(i128, i128)> {
    v.as_array()
        .unwrap()
        .iter()
        .map(|p| {
            (
                p.get("m_FileID").unwrap().as_int().unwrap(),
                p.get("m_PathID").unwrap().as_int().unwrap(),
            )
        })
        .collect()
}

fn cli(dir: &Path, names: &str) -> Cli {
    let cfg = dir.join("lazy.json");
    std::fs::write(&cfg, "{\"steps\": [\"lazy\"]}").unwrap();
    Cli {
        data: dir.join("Data").to_string_lossy().into_owned(),
        config: cfg.to_string_lossy().into_owned(),
        steps: Some("lazy".into()),
        sets: vec![format!("lazy.names={names}")],
        ..Default::default()
    }
}

#[test]
fn lazy_on_made_up_data() {
    let Some(db) = madeup::db() else {
        eprintln!("PMU_TPK not set: skipped");
        return;
    };
    let opts = Options {
        db: Some(db.clone()),
        ..Default::default()
    };
    let dir = temp("names");
    let data = dir.join("Data");
    // sharedassets0.assets: the fonts' file, the atlases of two languages
    let s0 = madeup::serialized(
        &db,
        &[
            o(
                28,
                1,
                madeup::texture(&db, "latin Atlas", (8, 8), 1, &[0; 64], None),
            ),
            o(
                28,
                2,
                madeup::texture(&db, "chinese_body Atlas", (8, 8), 1, &[0; 64], None),
            ),
            o(150, 3, madeup::preload_data(&db, &[])),
        ],
        &[],
        true,
    );
    write(&data, "sharedassets0.assets", &s0);
    // scene 1: its own object, both atlases from sharedassets0 (file id 1), one from elsewhere (file id 2)
    let s1 = madeup::serialized(
        &db,
        &[
            o(
                28,
                1,
                madeup::texture(&db, "scene tex", (8, 8), 1, &[0; 64], None),
            ),
            o(
                150,
                2,
                madeup::preload_data(&db, &[(0, 1), (1, 1), (1, 2), (2, 2), (1, 2)]),
            ),
        ],
        &["sharedassets0.assets", "resources.assets"],
        false, // (no type trees, as a player build's: the files the setup edits)
    );
    write(&data, "sharedassets1.assets", &s1);
    // globalgamemanagers: a ResourceManager whose one resource depends on both atlases
    let rm_tree = madeup::tree(&db, 147);
    let mut rm = madeup::object(&db, 147);
    let mut dep = madeup::element(&rm_tree, &["m_DependentAssets"]);
    dep.set("m_Object", madeup::pptr(2, 9)).unwrap();
    dep.set(
        "m_Dependencies",
        Value::Array(vec![
            madeup::pptr(1, 2),
            madeup::pptr(1, 1),
            madeup::pptr(2, 3),
        ]),
    )
    .unwrap();
    madeup::set(&mut rm, &["m_DependentAssets"], Value::Array(vec![dep]));
    let ggm = madeup::serialized(
        &db,
        &[o(147, 1, rm)],
        &["sharedassets0.assets", "resources.assets"],
        false,
    );
    write(&data, "globalgamemanagers", &ggm);
    // scene 2: its list names path id 2 of another file only (no external is the atlases' file): the step does
    // not read its list again, and the file stays as it was
    let s2 = madeup::serialized(
        &db,
        &[o(150, 1, madeup::preload_data(&db, &[(1, 2), (1, 1), (0, 1)]))],
        &["other.assets"],
        false,
    );
    write(&data, "sharedassets2.assets", &s2);
    let untouched = std::fs::read(data.join("sharedassets0.assets")).unwrap();

    cli::run(&cli(&dir, "chinese_body Atlas|no such Atlas")).unwrap();
    assert_eq!(
        std::fs::metadata(data.join("sharedassets1.assets"))
            .unwrap()
            .len() as usize,
        s1.len()
    );
    let f = DataFile::open(data.join("sharedassets1.assets"), &opts).unwrap();
    let t = f.sf.read_typetree(2).unwrap();
    // (each entry for the named atlas replaced by the list's first other one: the same length)
    assert_eq!(
        pptrs(t.get("m_Assets").unwrap()),
        [(0, 1), (1, 1), (0, 1), (2, 2), (0, 1)]
    );
    let g = DataFile::open(data.join("globalgamemanagers"), &opts).unwrap();
    let t = g.sf.read_typetree(1).unwrap();
    let deps = t.get("m_DependentAssets").unwrap().as_array().unwrap();
    // (a resource's dependency on it replaced by the resource itself)
    assert_eq!(
        pptrs(deps[0].get("m_Dependencies").unwrap()),
        [(2, 9), (1, 1), (2, 3)]
    );
    assert_eq!(
        std::fs::read(data.join("sharedassets0.assets")).unwrap(),
        untouched
    );
    assert_eq!(std::fs::read(data.join("sharedassets2.assets")).unwrap(), s2);
    // again: nothing left to do, nothing written
    let before = std::fs::read(data.join("sharedassets1.assets")).unwrap();
    cli::run(&cli(&dir, "chinese_body Atlas|no such Atlas")).unwrap();
    assert_eq!(
        std::fs::read(data.join("sharedassets1.assets")).unwrap(),
        before
    );
    let _ = std::fs::remove_dir_all(&dir);
}

/// `ahead`: lazysheets.txt names, for each scene file, where the data of what its list lost lies (a texture's own
/// bytes; one too small to matter and not streamed is left out); an object of the resource table's lists only is
/// in no scene's line, and the list survives a second run.
#[test]
fn ahead_lists_the_ranges() {
    let Some(db) = madeup::db() else {
        eprintln!("PMU_TPK not set: skipped");
        return;
    };
    let dir = temp("ahead");
    let data = dir.join("Data");
    let big = vec![7u8; 100 * 100 * 4];
    let s0 = madeup::serialized(
        &db,
        &[
            o(28, 1, madeup::texture(&db, "stays", (8, 8), 1, &[0; 64], None)),
            o(28, 2, madeup::texture(&db, "sheet", (100, 100), 4, &big, None)),
            o(28, 3, madeup::texture(&db, "small", (8, 8), 1, &[0; 64], None)),
        ],
        &[],
        true,
    );
    write(&data, "resources.assets", &s0);
    write(&data, "globalgamemanagers", &madeup::serialized(&db, &[], &[], false));
    for (n, l) in [(1, vec![(1, 1), (1, 2), (1, 3)]), (2, vec![(1, 1), (1, 3)]), (3, vec![(1, 1)])] {
        let s = madeup::serialized(
            &db,
            &[o(150, 2, madeup::preload_data(&db, &l))],
            &["resources.assets"],
            false,
        );
        write(&data, &format!("sharedassets{n}.assets"), &s);
    }
    let mut c = cli(&dir, "sheet|small");
    c.sets.push("lazy.ahead=true".into());
    cli::run(&c).unwrap();
    let opts = Options {
        db: Some(db.clone()),
        ..Default::default()
    };
    let f = DataFile::open(data.join("resources.assets"), &opts).unwrap();
    let t = f.sf.objects.iter().find(|x| x.path_id == 2).unwrap();
    let want = format!(
        "sharedassets1.assets\tresources.assets:{}:{}\n",
        t.byte_start, t.byte_size
    );
    assert!(t.byte_size as usize > big.len());
    let read = || std::fs::read_to_string(data.join("lazysheets.txt")).unwrap();
    assert_eq!(read(), want);
    cli::run(&c).unwrap();
    assert_eq!(read(), want);
    let _ = std::fs::remove_dir_all(&dir);
}

/// `ahead_only` keeps the named objects of the scene of that name (BuildSettings' list, by the file's number), and
/// `ahead_max_mb` leaves out a scene with more than that; a scene without a rule keeps all of its own.
#[test]
fn ahead_rules_by_scene() {
    let Some(db) = madeup::db() else {
        eprintln!("PMU_TPK not set: skipped");
        return;
    };
    let dir = temp("rules");
    let data = dir.join("Data");
    let big = vec![7u8; 100 * 100 * 4];
    let huge = vec![7u8; 600 * 600 * 4];
    let s = madeup::serialized(
        &db,
        &[
            o(28, 1, madeup::texture(&db, "red", (100, 100), 4, &big, None)),
            o(28, 2, madeup::texture(&db, "blue", (100, 100), 4, &big, None)),
            o(28, 3, madeup::texture(&db, "huge", (600, 600), 4, &huge, None)),
        ],
        &[],
        true,
    );
    write(&data, "resources.assets", &s);
    let mut bs = madeup::object(&db, 141);
    let names = ["Assets/A.unity", "Assets/x/RED.unity", "Assets/ALL.unity", "Assets/BIG.unity"];
    madeup::set(&mut bs, &["scenes"], Value::Array(names.iter().map(|n| Value::str(n)).collect()));
    write(&data, "globalgamemanagers", &madeup::serialized(&db, &[o(141, 1, bs)], &[], false));
    for (n, l) in [(1, vec![(1, 1), (1, 2)]), (2, vec![(1, 1), (1, 2)]), (3, vec![(1, 1), (1, 3)])] {
        let v = [o(150, 2, madeup::preload_data(&db, &l))];
        let b = madeup::serialized(&db, &v, &["resources.assets"], false);
        write(&data, &format!("sharedassets{n}.assets"), &b);
    }
    let mut c = cli(&dir, "red|blue|huge");
    std::fs::write(
        dir.join("lazy.json"),
        r#"{"steps": ["lazy"], "lazy": {"ahead": true, "ahead_max_mb": 1, "ahead_only": {"RED": "red|none"}}}"#,
    )
    .unwrap();
    c.sets = vec!["lazy.names=red|blue|huge".into()];
    cli::run(&c).unwrap();
    let t = std::fs::read_to_string(data.join("lazysheets.txt")).unwrap();
    let n: Vec<(&str, usize)> = t
        .lines()
        .map(|l| (l.split('\t').next().unwrap(), l.split('\t').count() - 1))
        .collect();
    assert_eq!(n, [("sharedassets1.assets", 1), ("sharedassets2.assets", 2)]);
    let _ = std::fs::remove_dir_all(&dir);
}
