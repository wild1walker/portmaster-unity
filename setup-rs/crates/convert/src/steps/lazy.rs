//! Step `lazy` (pmu's own): assets that every scene lists for loading although the game shows them only in
//! some cases are left out of those lists. Each scene's PreloadData (and the ResourceManager's dependency lists
//! in globalgamemanagers) names everything the scene's objects reach, so Unity loads all of it with every scene,
//! and loads again what was given back. Hollow Knight keeps every language's TextMeshPro atlases and the CJK font
//! files referenced from its text: about 87 MB, loaded in every language and with every room. Left out of the
//! lists, such an asset is loaded when something uses it (Unity resolves a reference to an object of a loaded
//! file when it is dereferenced), not with each scene; ua_host's UA_UNLOAD_ASSETS (the same names) gives back
//! what the first scenes loaded. A game that shows them (its language's atlas) loads them once, the picture the
//! same; one that never does keeps them out of memory (docs/porting.md, "Small handhelds"). Each entry for such
//! an asset is replaced by a copy of one its list's owner loads anyway (the scene's first other entry; for a
//! resource's dependencies the resource itself), so no list, object or file changes length.
//!
//!   names   "<m_Name>|<m_Name>..." the objects' exact names; Texture2D, Font and TextAsset objects are looked up
//!   ahead   true: also write lazysheets.txt (OUT) into the data folder: for each scene file (sharedassetsN.assets)
//!           whose preload list lost objects, where their data lies, one line
//!             <scene file>\t<file>:<offset>:<size>\t<file>:<offset>:<size>...
//!           ua_host's UA_LAZY_AHEAD reads it: when Unity opens that scene file, a thread asks the kernel to read
//!           those ranges into its file cache, so the first use in play does not wait for the card. Objects that more
//!           than a quarter of the lists named are left out (every room lists them: fonts, the player's own). A hint
//!           only: a wrong or missing range costs a read, never changes what the game loads.
//!   ahead_only  {"<scene name>": "<m_Name>|...", ...}: of a scene that lists more than it uses (one list for every boss
//!           an arena can hold), read ahead only these
//!   ahead_max_mb  64: a scene with more than this left is not read ahead (it would take longer than the scene's own
//!           load, and memory a 1 GB handheld does not have); the log names it
use super::{edits, int, objects, opt, section};
use crate::error::Result;
use crate::job::Job;
use crate::pyjson::Json;
use std::collections::{BTreeMap, BTreeSet};
use unityfs::Value;

pub const STEP: &str = "lazy";

/// The list UA_LAZY_AHEAD reads (`ahead`), in the data folder.
pub const OUT: &str = "lazysheets.txt";

/// The classes whose objects can be named: Texture2D, Font, TextAsset.
const NAMED: [i32; 3] = [28, 128, 49];

/// An object's m_Name (its first field) read from its first bytes, without reading the whole object.
fn name_of(f: &unityfs::DataFile, o: &unityfs::ObjectInfo) -> Option<Vec<u8>> {
    let head =
        f.sf.source()
            .read_vec(o.byte_start, (o.byte_size as usize).min(4 + 255))
            .ok()?;
    if head.len() < 4 {
        return None;
    }
    let n = i32::from_le_bytes([head[0], head[1], head[2], head[3]]);
    (0 < n && 4 + n as usize <= head.len()).then(|| head[4..4 + n as usize].to_vec())
}

/// The external file a PPtr's file id names (its last path component; 0: the file itself).
fn file_of(ext: &[String], rel: &str, fid: i128) -> Option<String> {
    if fid == 0 {
        return Some(rel.rsplit('/').next().unwrap_or(rel).to_string());
    }
    ext.get(usize::try_from(fid - 1).ok()?).cloned()
}

pub type Key = (String, i64);

/// A list of PPtrs with those in `drop` replaced by `instead` (an entry the list's owner loads anyway: the
/// list's first other entry, or the resource itself), so every list keeps its length and no object or file
/// changes size (the same edit can be written into an installed APK's stored entries in place); without one,
/// they are taken out. The number left out.
fn filter(
    list: &mut Value,
    ext: &[String],
    rel: &str,
    drop: &BTreeSet<Key>,
    instead: Option<&Value>,
    left_out: &mut BTreeSet<Key>,
) -> Result<usize> {
    let Some(items) = list.as_array_mut() else {
        return Ok(0);
    };
    let mut hit = Vec::with_capacity(items.len());
    for p in items.iter() {
        let fid = int(p, "m_FileID")?;
        let pid = int(p, "m_PathID")? as i64;
        let key = file_of(ext, rel, fid).map(|f| (f, pid)).filter(|k| drop.contains(k));
        hit.push(key.is_some());
        left_out.extend(key);
    }
    let n = hit.iter().filter(|h| **h).count();
    if n == 0 {
        return Ok(0);
    }
    let first_other = hit.iter().position(|h| !*h).map(|i| items[i].clone());
    match instead.cloned().or(first_other) {
        Some(other) => {
            for (p, h) in items.iter_mut().zip(&hit) {
                if *h {
                    *p = other.clone();
                }
            }
        }
        None => {
            let mut k = hit.iter();
            items.retain(|_| !*k.next().unwrap());
        }
    }
    Ok(n)
}

/// The names of a step's settings ("<name>|<name>...").
pub fn names_of(c: &Json) -> BTreeSet<Vec<u8>> {
    opt(c, "names")
        .as_str()
        .unwrap_or("")
        .split('|')
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .map(|s| s.as_bytes().to_vec())
        .collect()
}

/// The objects of a file named in `names`: (the file's name, path id), and the names found.
pub fn survey(
    f: &unityfs::DataFile,
    rel: &str,
    names: &BTreeSet<Vec<u8>>,
) -> (Vec<Key>, Vec<Vec<u8>>) {
    let base = rel.rsplit('/').next().unwrap_or(rel).to_string();
    let (mut keys, mut found) = (Vec::new(), Vec::new());
    for o in f.sf.objects.iter().filter(|o| NAMED.contains(&o.class_id)) {
        if let Some(n) = name_of(f, o) {
            if names.contains(&n) {
                keys.push((base.clone(), o.path_id));
                found.push(n);
            }
        }
    }
    (keys, found)
}

/// PreloadData (150) and ResourceManager (147): the objects whose lists `edit` reads.
const LISTS: [i32; 2] = [150, 147];

/// The files a PPtr of a file's PreloadData or ResourceManager lists can name: the file itself and its externals
/// (by the last path component, as file_of reads them); None for a file with no such list. `edit` finds nothing
/// in a file whose lists can name none of the files of the named objects.
pub fn list_files(f: &unityfs::DataFile, rel: &str) -> Option<Vec<String>> {
    if !f.sf.objects.iter().any(|o| LISTS.contains(&o.class_id)) {
        return None;
    }
    let mut v = vec![rel.rsplit('/').next().unwrap_or(rel).to_string()];
    v.extend(f.sf.externals.iter().map(|e| {
        let p = String::from_utf8_lossy(&e.path);
        p.rsplit('/').next().unwrap_or("").to_string()
    }));
    Some(v)
}

/// A file's PreloadData and ResourceManager lists without the objects in `drop` (saved in `f`, the same length):
/// the number of entries left out.
pub fn edit(f: &mut unityfs::DataFile, rel: &str, drop: &BTreeSet<Key>) -> Result<usize> {
    edit_keys(f, rel, drop, &mut BTreeSet::new())
}

/// `edit`, with the objects left out of the file's PreloadData lists (a scene's) added to `scene`.
pub fn edit_keys(
    f: &mut unityfs::DataFile,
    rel: &str,
    drop: &BTreeSet<Key>,
    scene: &mut BTreeSet<Key>,
) -> Result<usize> {
    let ext: Vec<String> =
        f.sf.externals
            .iter()
            .map(|e| {
                let p = String::from_utf8_lossy(&e.path).into_owned();
                p.rsplit('/').next().unwrap_or("").to_string()
            })
            .collect();
    let mut n = 0;
    for (pid, class) in objects(f) {
        match class.as_str() {
            "PreloadData" => {
                let mut t = f.sf.read_typetree(pid)?;
                let k = match t.get_mut("m_Assets") {
                    Some(list) => filter(list, &ext, rel, drop, None, scene)?,
                    None => 0,
                };
                if k > 0 {
                    f.sf.save_typetree(pid, &t)?;
                    n += k;
                }
            }
            "ResourceManager" => {
                let mut t = f.sf.read_typetree(pid)?;
                let mut k = 0;
                if let Some(deps) = t.get_mut("m_DependentAssets").and_then(Value::as_array_mut) {
                    for d in deps.iter_mut() {
                        let own = d.get("m_Object").cloned();
                        if let Some(list) = d.get_mut("m_Dependencies") {
                            k += filter(list, &ext, rel, drop, own.as_ref(), &mut BTreeSet::new())?;
                        }
                    }
                }
                if k > 0 {
                    f.sf.save_typetree(pid, &t)?;
                    n += k;
                }
            }
            _ => {}
        }
    }
    Ok(n)
}

/// Where an object's data lies: (file, offset, size). Its own bytes, or the .resS range a Texture2D streams from.
type Range = (String, u64, u64);

/// An object smaller than this has no picture in it (its data is streamed, or there is nothing worth reading ahead).
const INLINE_MIN: u64 = 16384;

fn range_of(f: &unityfs::DataFile, rel: &str, pid: i64) -> Option<Range> {
    let o = f.sf.objects.iter().find(|o| o.path_id == pid)?;
    if o.byte_size as u64 >= INLINE_MIN {
        let base = rel.rsplit('/').next().unwrap_or(rel).to_string();
        return Some((base, o.byte_start as u64, o.byte_size as u64));
    }
    let t = f.sf.read_typetree(pid).ok()?;
    let d = t.get("m_StreamData")?;
    let path = d.get("path")?.as_str()?.rsplit('/').next()?.to_string();
    let (off, size) = (int(d, "offset").ok()?, int(d, "size").ok()?);
    (!path.is_empty() && size > 0 && off >= 0).then_some((path, off as u64, size as u64))
}

type Lists = BTreeMap<String, BTreeSet<Range>>;

fn read_lists(text: &str) -> Lists {
    let mut m = Lists::new();
    for l in text.lines() {
        let mut p = l.split('\t');
        let Some(scene) = p.next().filter(|s| !s.is_empty()) else {
            continue;
        };
        let e = m.entry(scene.to_string()).or_default();
        for r in p {
            let mut q = r.rsplitn(3, ':');
            let size = q.next().and_then(|v| v.parse().ok());
            let off = q.next().and_then(|v| v.parse().ok());
            if let (Some(size), Some(off), Some(file)) = (size, off, q.next()) {
                e.insert((file.to_string(), off, size));
            }
        }
    }
    m
}

fn text_of(m: &Lists) -> String {
    let mut s = String::new();
    for (scene, rs) in m.iter().filter(|(_, r)| !r.is_empty()) {
        s.push_str(scene);
        for (f, o, n) in rs {
            s.push_str(&format!("\t{f}:{o}:{n}"));
        }
        s.push('\n');
    }
    s
}

/// The names of the game's scenes in build order (BuildSettings, in globalgamemanagers): scene N's own objects are in
/// sharedassetsN.assets.
fn scenes_of(f: &unityfs::DataFile) -> Vec<String> {
    let Some(o) = f.sf.objects.iter().find(|o| o.class_id == 141) else {
        return Vec::new();
    };
    let Ok(t) = f.sf.read_typetree(o.path_id) else {
        return Vec::new();
    };
    let a = t.get("scenes").or_else(|| t.get("levels"));
    let Some(a) = a.and_then(|v| v.as_array().map(|x| x.to_vec())) else {
        return Vec::new();
    };
    a.iter()
        .map(|v| {
            let p = v.as_str().unwrap_or_default();
            let p = p.rsplit('/').next().unwrap_or(p);
            p.strip_suffix(".unity").unwrap_or(p).to_string()
        })
        .collect()
}

/// The scene a file belongs to: sharedassetsN.assets or levelN is scene N's.
fn scene_index(base: &str) -> Option<usize> {
    let n = base
        .strip_prefix("sharedassets")
        .and_then(|b| b.strip_suffix(".assets"))
        .or_else(|| base.strip_prefix("level"))?;
    n.parse().ok()
}

/// Without the ranges that more than a quarter of the scenes name (8 scenes or more).
fn uncommon(m: &Lists) -> Lists {
    let mut n: BTreeMap<&Range, usize> = BTreeMap::new();
    for r in m.values().flatten() {
        *n.entry(r).or_default() += 1;
    }
    let most = (m.len() / 4).max(8);
    m.iter()
        .map(|(k, v)| (k.clone(), v.iter().filter(|r| n[r] <= most).cloned().collect()))
        .collect()
}

pub fn run(job: &mut Job) -> Result<()> {
    let c = section(
        &job.cfg,
        STEP,
        &[
            ("names", Json::Str(String::new())),
            ("ahead", Json::Bool(false)),
            ("ahead_only", Json::Null),
            ("ahead_max_mb", Json::Int(64)),
        ],
    )?;
    let only = |scene: &str| -> Option<BTreeSet<Vec<u8>>> {
        let v = opt(&c, "ahead_only").get(scene)?.as_str()?;
        Some(v.split('|').map(|n| n.trim().as_bytes().to_vec()).collect())
    };
    let ahead = opt(&c, "ahead").truthy() && !job.is_done(STEP, OUT);
    let names = names_of(&c);
    if names.is_empty() {
        job.log(&format!(
            "{STEP}: no names (convert.{STEP}.names): nothing to do"
        ));
        return Ok(());
    }
    let files: Vec<String> = edits::data_files(&job.src)
        .into_iter()
        .filter(|rel| edits::unity_file(&job.path_in(rel)).unwrap_or(false))
        .collect();
    // the objects of those names, by (file, path id); and for each file, the files its lists can name (None: it
    // has no list, or the step cannot read it)
    let mut drop: BTreeSet<Key> = BTreeSet::new();
    let mut found: BTreeSet<Vec<u8>> = BTreeSet::new();
    let mut ranges: BTreeMap<Key, Range> = BTreeMap::new();
    let mut range_names: BTreeMap<Range, Vec<u8>> = BTreeMap::new();
    let mut scenes: Vec<String> = Vec::new();
    let mut names_files: Vec<Option<Option<Vec<String>>>> = Vec::with_capacity(files.len());
    for rel in &files {
        let f = match job.open(&job.path_in(rel), Default::default()) {
            Ok(f) => f,
            Err(_) => {
                names_files.push(None);
                continue; // (a bundle or a file the step cannot read: no objects of ours)
            }
        };
        let (keys, names_found) = survey(&f, rel, &names);
        if ahead {
            if scenes.is_empty() {
                scenes = scenes_of(&f);
            }
            for (k, n) in keys.iter().zip(&names_found) {
                if let Some(r) = range_of(&f, rel, k.1) {
                    range_names.insert(r.clone(), n.clone());
                    ranges.insert(k.clone(), r);
                }
            }
        }
        drop.extend(keys);
        found.extend(names_found);
        names_files.push(Some(list_files(&f, rel)));
    }
    for n in names.difference(&found) {
        job.log(&format!(
            "{STEP}: no object named {:?} in the data",
            String::from_utf8_lossy(n)
        ));
    }
    if drop.is_empty() {
        return Ok(());
    }
    // every PreloadData and the ResourceManager's dependencies without them
    let holders: BTreeSet<String> = drop.iter().map(|k| k.0.clone()).collect();
    let (mut total, mut nfiles) = (0usize, 0usize);
    // (a run that goes on after a stop starts from the lists the stopped one wrote: an edited file names them no more)
    let mut lists = match ahead {
        true => read_lists(&std::fs::read_to_string(job.out.join(OUT)).unwrap_or_default()),
        false => Lists::new(),
    };
    for (rel, can) in files.iter().zip(&names_files) {
        if job.is_done(STEP, rel) {
            continue;
        }
        // only a file with such a list that can name one of those files is opened again: edit would leave the
        // others as they are (marked like a file a step looked at and left, the journal written once a while)
        match can {
            None => continue, // (a file the step cannot read, as before)
            Some(c) if !c.as_ref().is_some_and(|c| c.iter().any(|x| holders.contains(x))) => {
                job.mark_unchanged(STEP, rel)?;
                continue;
            }
            _ => {}
        }
        let mut f = match job.open(&job.path_in(rel), Default::default()) {
            Ok(f) => f,
            Err(_) => continue,
        };
        let mut scene = BTreeSet::new();
        let n = edit_keys(&mut f, rel, &drop, &mut scene)?;
        if n > 0 {
            if ahead && !scene.is_empty() {
                let base = rel.rsplit('/').next().unwrap_or(rel).to_string();
                let rs = scene.iter().filter_map(|k| ranges.get(k).cloned());
                lists.entry(base).or_default().extend(rs);
                job.write(OUT, text_of(&lists).as_bytes())?;
            }
            // (put in place with its batch: write_deferred)
            job.write_deferred(STEP, rel, |tmp| Ok(f.write_to(tmp, false)?))?;
            nfiles += 1;
            total += n;
            std::mem::drop(f);
        } else {
            std::mem::drop(f);
            job.mark_unchanged(STEP, rel)?;
        }
    }
    job.log(&format!(
        "{STEP}: {} object(s) named ({} of {} names found), left out of {total} preload or dependency entries in {nfiles} file(s)",
        drop.len(),
        found.len(),
        names.len()
    ));
    if ahead {
        let mut u = uncommon(&lists);
        let max = opt(&c, "ahead_max_mb").as_int().unwrap_or(64).max(0) as u64 * 1_000_000;
        for (base, rs) in u.iter_mut() {
            let name = scene_index(base).and_then(|i| scenes.get(i)).cloned().unwrap_or_default();
            if let Some(o) = only(&name) {
                rs.retain(|r| range_names.get(r).is_some_and(|n| o.contains(n)));
            }
            let b: u64 = rs.iter().map(|r| r.2).sum();
            if b > max {
                job.log(&format!(
                    "{STEP}: {base} ({name}): {} MB is too much to read ahead (ahead_max_mb): left out",
                    b / 1_000_000
                ));
                rs.clear();
            }
        }
        job.write(OUT, text_of(&u).as_bytes())?;
        let (scenes, bytes) = u.values().filter(|r| !r.is_empty()).fold((0, 0), |a, r| {
            (a.0 + 1, a.1.max(r.iter().map(|x| x.2).sum::<u64>()))
        });
        job.log(&format!(
            "{STEP}: {OUT}: what {scenes} scene(s) use of them, to read ahead (at most {} MB a scene)",
            bytes >> 20
        ));
        job.mark_done(STEP, OUT)?;
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn lists_read_back_and_common_ranges_left_out() {
        let mut m = Lists::new();
        for i in 0..40 {
            let e = m.entry(format!("sharedassets{i}.assets")).or_default();
            e.insert(("resources.assets".to_string(), 5, 100)); // (every scene's)
            e.insert(("a:b.resS".to_string(), 10 * i, 1 << 33));
            if i < 10 {
                e.insert(("resources.assets".to_string(), 200, 7)); // (a quarter's)
            }
        }
        assert_eq!(read_lists(&text_of(&m)), m);
        let u = uncommon(&m);
        assert_eq!(u["sharedassets3.assets"].len(), 2);
        assert_eq!(u["sharedassets30.assets"].len(), 1);
        assert_eq!(read_lists("\nx\ty\tz:1\tf:2:3\n")["x"].len(), 1);
    }
}
