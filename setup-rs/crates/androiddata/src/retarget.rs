//! A game's data for the Android player of another release of the same Unity line (retarget.py):
//! the player only opens serialized files that name its own version, and reads them with its own
//! layouts. A file's metadata gets the player's version (in place when the space allows, else
//! with the object data moved by a multiple of 16 bytes); objects of classes whose release layout
//! differs between the two versions (UnityPy's class database) are read with the data's tree and
//! written with the player's, fields kept by name, new ones zero / false / empty.
//!
//! Unity 5.6 data also goes to the 2017.4 player (moves_line: the first line with an arm64 player).
//! Between those lines fields moved, split or came with a default that is not zero: fix_56 sets what
//! keeping names cannot know.
use crate::pyjson::float_repr;
use std::collections::HashMap;
use std::fs::{File, OpenOptions};
use std::io::{Read, Seek, SeekFrom, Write};
use std::path::Path;
use std::sync::{Arc, Mutex, OnceLock};
use unityfs::typetree::Kind;
use unityfs::{ClassDb, FileSource, SerializedFile, Source, TypeTree, UnityVersion, Value};

type Change = Option<(Arc<TypeTree>, Arc<TypeTree>)>;

type Cache = Mutex<HashMap<(i32, String, String), Change>>;

fn cache() -> &'static Cache {
    static C: OnceLock<Cache> = OnceLock::new();
    C.get_or_init(Default::default)
}

/// (level, type, name, size, align flag)
type Flat = (i32, Arc<str>, Arc<str>, i32, i32);

/// A node's subtree as retarget._flat compares it.
fn flat(t: &TypeTree, i: usize) -> Vec<Flat> {
    let mut out = Vec::new();
    let mut stack = vec![i];
    while let Some(n) = stack.pop() {
        let d = &t.nodes[n];
        out.push((
            d.level,
            d.type_name.clone(),
            d.name.clone(),
            d.byte_size,
            d.meta_flag.unwrap_or(0) & unityfs::typetree::ALIGN,
        ));
        stack.extend(d.children.iter().rev());
    }
    out
}

/// (tree in src, tree in dst) of a class whose release layout differs between Unity versions src
/// and dst, else None (also for classes the database has no tree of).
pub fn layout_change(db: &ClassDb, class_id: i32, src: &str, dst: &str) -> Change {
    let key = (class_id, src.to_string(), dst.to_string());
    if let Some(c) = cache().lock().unwrap().get(&key) {
        return c.clone();
    }
    let tree = |v: &str| UnityVersion::parse(v).and_then(|v| db.typetree(class_id, v).ok());
    let c = match (tree(src), tree(dst)) {
        (Some(a), Some(b)) if flat(&a, 0) != flat(&b, 0) => Some((a, b)),
        _ => None,
    };
    cache().lock().unwrap().insert(key, c.clone());
    c
}

/// (class id, class name) of every class whose release layout differs between src and dst.
pub fn changed_classes(db: &ClassDb, src: &str, dst: &str) -> Vec<(i32, String)> {
    let mut out = Vec::new();
    for cid in db.class_ids() {
        if let Some((_, b)) = layout_change(db, cid, src, dst) {
            out.push((cid, b.class_name().to_string()));
        }
    }
    out
}

// ------------------------------------------------------------------- values

fn scalar(k: Kind) -> bool {
    k.is_number()
}

fn is_array(t: &TypeTree, i: usize) -> bool {
    t.nodes[i]
        .children
        .first()
        .is_some_and(|&c| &*t.nodes[c].type_name == "Array")
}

/// The value of a newly added field: 0, 0.0, False, '', empty array, a structure of those.
pub fn default(t: &TypeTree, i: usize) -> Value {
    let n = &t.nodes[i];
    match &*n.type_name {
        "bool" => return Value::Bool(false),
        "float" => return Value::F32(0.0),
        "double" => return Value::F64(0.0),
        "string" => return Value::Str(Vec::new()),
        "TypelessData" => return Value::Bytes(Vec::new()),
        _ => {}
    }
    if scalar(n.kind) {
        return Value::I64(0);
    }
    if &*n.type_name == "pair" {
        return Value::Pair(Box::new((
            default(t, n.children[0]),
            default(t, n.children[1]),
        )));
    }
    if is_array(t, i) {
        return Value::Array(Vec::new());
    }
    let mut s = unityfs::Struct::default();
    for &c in &n.children {
        s.set(&t.nodes[c].name, default(t, c));
    }
    Value::Struct(s)
}

/// repr() of a value as UnityPy reads it (dicts, lists, tuples, str, bytes, numbers).
pub fn repr(v: &Value) -> String {
    match v {
        Value::Bool(b) => (if *b { "True" } else { "False" }).into(),
        Value::F32(f) => float_repr(*f as f64),
        Value::F64(f) => float_repr(*f),
        Value::Str(b) => pkgzip::py::str_repr(&String::from_utf8_lossy(b)),
        Value::Bytes(b) => pkgzip::py::bytes_repr(b),
        Value::Array(a) => format!("[{}]", a.iter().map(repr).collect::<Vec<_>>().join(", ")),
        Value::Pair(p) => format!("({}, {})", repr(&p.0), repr(&p.1)),
        Value::Struct(s) => format!(
            "{{{}}}",
            s.fields
                .iter()
                .map(|(k, v)| format!("{}: {}", pkgzip::py::str_repr(k), repr(v)))
                .collect::<Vec<_>>()
                .join(", ")
        ),
        v => v.as_int().map(|i| i.to_string()).unwrap_or_default(),
    }
}

fn elements(v: &Value) -> Vec<Value> {
    match v {
        Value::Array(a) => a.clone(),
        Value::Bytes(b) | Value::Str(b) => b.iter().map(|&x| Value::U8(x)).collect(),
        _ => Vec::new(),
    }
}

/// value (read with node ai of tree a) as a value of node bi of tree b.
pub fn convert(
    v: &Value,
    a: &TypeTree,
    ai: usize,
    b: &TypeTree,
    bi: usize,
    path: &str,
    notes: &mut Vec<String>,
) -> Value {
    if flat(a, ai) == flat(b, bi) {
        return v.clone();
    }
    let (na, nb) = (&a.nodes[ai], &b.nodes[bi]);
    if scalar(na.kind) && scalar(nb.kind) {
        if &*nb.type_name == "bool" {
            return Value::Bool(v.as_f64().is_some_and(|x| x != 0.0));
        }
        if matches!(&*nb.type_name, "float" | "double") {
            return Value::F64(v.as_f64().unwrap_or(0.0));
        }
        return match v {
            Value::F32(f) => Value::I64(*f as i64),
            Value::F64(f) => Value::I64(*f as i64),
            v => Value::I64(v.as_int().unwrap_or(0) as i64),
        };
    }
    if &*na.type_name == "pair" && &*nb.type_name == "pair" {
        if let Value::Pair(p) = v {
            let x = convert(&p.0, a, na.children[0], b, nb.children[0], path, notes);
            let y = convert(&p.1, a, na.children[1], b, nb.children[1], path, notes);
            return Value::Pair(Box::new((x, y)));
        }
    }
    if is_array(a, ai) && is_array(b, bi) {
        let ea = a.nodes[na.children[0]].children[1];
        let eb = b.nodes[nb.children[0]].children[1];
        let p = format!("{path}[]");
        return Value::Array(
            elements(v)
                .iter()
                .map(|x| convert(x, a, ea, b, eb, &p, notes))
                .collect(),
        );
    }
    if let (Value::Struct(s), false) = (
        v,
        nb.children.is_empty() || is_array(b, bi) || scalar(nb.kind),
    ) {
        let have: HashMap<&str, usize> = na
            .children
            .iter()
            .map(|&c| (&*a.nodes[c].name, c))
            .collect();
        let mut out = unityfs::Struct::default();
        for &c in &nb.children {
            let name = &*b.nodes[c].name;
            match (have.get(name), s.get(name)) {
                (Some(&ca), Some(x)) => {
                    let nv = convert(x, a, ca, b, c, &format!("{path}.{name}"), notes);
                    out.set(name, nv);
                }
                _ => {
                    let d = default(b, c);
                    notes.push(format!(
                        "{path}.{name} added ({} {})",
                        b.nodes[c].type_name,
                        repr(&d)
                    ));
                    out.set(name, d);
                }
            }
        }
        // (the names of a's fields in their first order, as the Python's dict)
        let mut seen: Vec<&str> = Vec::new();
        for &c in &na.children {
            let n = &*a.nodes[c].name;
            if !seen.contains(&n) {
                seen.push(n);
            }
        }
        for n in seen {
            if out.get(n).is_none() {
                let was = s.get(n).map_or("None".to_string(), repr);
                notes.push(format!("{path}.{n} dropped (was {was})"));
            }
        }
        return Value::Struct(out);
    }
    let d = default(b, bi);
    notes.push(format!(
        "{path}: {} -> {}, reset to {}",
        na.type_name,
        nb.type_name,
        repr(&d)
    ));
    d
}

// ------------------------------------------------------------------- Unity 5.6 data, 2017.4 player

/// Whether data of line src can be made for the player of another line, dst: 5.6 for 2017.4 only
/// (both write SerializedFile format 17).
pub fn moves_line(src: (u32, u32), dst: (u32, u32)) -> bool {
    src == (5, 6) && dst == (2017, 4)
}

fn line_of(v: &str) -> Option<(u32, u32)> {
    let mut it = v.split('.');
    Some((it.next()?.parse().ok()?, it.next()?.parse().ok()?))
}

/// The engine's modules of a 2017.4 build in the order its MonoManager lists them, between
/// UnityEngine.dll and an empty slot: 48 slots, the game's assemblies after them.
const MODULES_2017_4: [&str; 46] = [
    "Core", "Accessibility", "ParticleSystem", "Physics", "Vehicles", "Cloth", "AI", "Animation",
    "TextRendering", "UI", "TerrainPhysics", "IMGUI", "ClusterInput", "ClusterRenderer", "UNET",
    "Director", "UnityAnalytics", "PerformanceReporting", "UnityConnect", "Web", "AR", "VR",
    "UIElements", "StyleSheets", "AssetBundle", "Audio", "CrashReporting", "GameCenter", "Grid",
    "ImageConversion", "Input", "JSONSerialize", "ParticlesLegacy", "Physics2D", "ScreenCapture",
    "SharedInternals", "SpriteMask", "SpriteShape", "Terrain", "Tilemap", "UnityWebRequest",
    "UnityWebRequestAudio", "UnityWebRequestTexture", "UnityWebRequestWWW", "Video", "Wind",
];

/// Sets a field the new layout has (a name it lacks is left out).
fn put(v: &mut Value, path: &[&str], x: Value) {
    if let Some(f) = v.path_mut(path) {
        *f = x;
    }
}

fn vec3(x: f32, y: f32, z: f32) -> Value {
    let mut s = unityfs::Struct::default();
    for (n, f) in [("x", x), ("y", y), ("z", z)] {
        s.set(n, Value::F32(f));
    }
    Value::Struct(s)
}

/// A 5.6 object's new fields in 2017.4's layout, where zero is not what 5.6 did.
fn fix_56(class: &str, old: &Value, new: &mut Value, notes: &mut Vec<String>) {
    let yes = || Value::Bool(true);
    match class {
        // one wrap mode became three
        "Texture2D" | "RenderTexture" | "Cubemap" | "Texture3D" | "Texture2DArray" => {
            if let Some(w) = old.path(&["m_TextureSettings", "m_WrapMode"]).cloned() {
                for k in ["m_WrapU", "m_WrapV", "m_WrapW"] {
                    put(new, &["m_TextureSettings", k], w.clone());
                }
            }
            put(new, &["m_ForcedFallbackFormat"], Value::I64(4)); // RGBA32, the editor's default
        }
        // (zero: a renderer that moves is never culled by occlusion; 5.6 culled them)
        "MeshRenderer" | "SkinnedMeshRenderer" | "SpriteRenderer" | "ParticleSystemRenderer"
        | "ParticleRenderer" | "TrailRenderer" | "LineRenderer" => {
            put(new, &["m_DynamicOccludee"], Value::I64(1));
        }
        "Mesh" => {
            let short = old.get("m_Use16BitIndices").and_then(Value::as_int) != Some(0);
            put(new, &["m_IndexFormat"], Value::I64(!short as i64));
        }
        "Sprite" => {
            if new.path(&["m_RD", "downscaleMultiplier"]).and_then(Value::as_f64) == Some(0.0) {
                put(new, &["m_RD", "downscaleMultiplier"], Value::F32(1.0));
            }
        }
        // Physics ran every step and saw a moved transform at once
        "PhysicsManager" => {
            put(new, &["m_AutoSimulation"], yes());
            put(new, &["m_AutoSyncTransforms"], yes());
            put(new, &["m_WorldBounds", "m_Extent"], vec3(250.0, 250.0, 250.0));
            put(new, &["m_WorldSubdivisions"], Value::I64(8));
            let pcm = old.get("m_EnablePCM").and_then(Value::as_bool).unwrap_or(true);
            put(new, &["m_ContactsGeneration"], Value::I64(pcm as i64));
        }
        "Physics2DSettings" => {
            put(new, &["m_AutoSimulation"], yes());
            put(new, &["m_AutoSyncTransforms"], yes());
        }
        "ParticleSystem" => {
            let f = |k: &str| old.path(&["ShapeModule", k]).and_then(Value::as_f64).map(|x| x as f32);
            let kind = old.path(&["ShapeModule", "type"]).and_then(Value::as_int);
            // a box's size and a mesh's scale moved into the shape's scale
            let scale = match (kind, f("boxX"), f("boxY"), f("boxZ"), f("m_MeshScale")) {
                (Some(5 | 15 | 16), Some(x), Some(y), Some(z), _) => vec3(x, y, z),
                (Some(6 | 13 | 14), _, _, _, Some(s)) if s != 0.0 => vec3(s, s, s),
                _ => vec3(1.0, 1.0, 1.0),
            };
            put(new, &["ShapeModule", "m_Scale"], scale);
            put(new, &["ShapeModule", "radiusThickness"], Value::F32(1.0));
            put(new, &["ShapeModule", "donutRadius"], Value::F32(0.2));
            put(new, &["VelocityModule", "speedModifier", "scalar"], Value::F32(1.0));
            put(new, &["NoiseModule", "positionAmount", "scalar"], Value::F32(1.0));
        }
        "MonoManager" => {
            let names = match old.get("m_AssemblyNames").and_then(Value::as_array) {
                Some(n) if n.len() >= 2 => n,
                _ => return,
            };
            // (5.6: UnityEngine.dll and an empty slot, then the game's)
            let mut out = vec![Value::str("UnityEngine.dll")];
            out.extend(MODULES_2017_4.iter().map(|m| Value::str(&format!("UnityEngine.{m}Module.dll"))));
            let mut types = vec![Value::I64(0); out.len()];
            out.push(Value::str(""));
            types.push(Value::I64(2));
            out.extend(names[2..].iter().cloned());
            types.resize(out.len(), Value::I64(1));
            put(new, &["m_AssemblyNames"], Value::Array(out));
            put(new, &["m_AssemblyTypes"], Value::Array(types));
            notes.push("MonoManager: the engine's modules listed".into());
        }
        "PlayerSettings" => {
            put(new, &["m_ColorGamuts"], Value::Array(vec![Value::I64(0)])); // sRGB: an empty list is refused
            put(new, &["targetPixelDensity"], Value::I64(30));
            put(new, &["androidSupportedAspectRatio"], Value::I64(1));
            put(new, &["androidMaxAspectRatio"], Value::F32(2.1));
        }
        "GraphicsSettings" => {
            for t in ["m_TierSettings_Tier1", "m_TierSettings_Tier2", "m_TierSettings_Tier3"] {
                put(new, &[t, "enableLPPV"], yes());
            }
        }
        "QualitySettings" => {
            if let Some(q) = new.get_mut("m_QualitySettings").and_then(Value::as_array_mut) {
                for q in q {
                    put(q, &["resolutionScalingFixedDPIFactor"], Value::F32(1.0));
                }
            }
        }
        // 2017.4 draws sprites with GPU instancing where the material allows it, and 5.6's compiled
        // sprite shaders declare per-instance arrays it does not fill: the sprites come out undefined
        "Material" => put(new, &["m_EnableInstancingVariants"], Value::Bool(false)),
        _ => {}
    }
}

/// globalgamemanagers keeps each manager at a fixed path id. 2017.4 has one slot fewer before
/// 5.6's 20: the managers from there on (RuntimeInitializeOnLoadManager 20, CloudWebServicesManager
/// 21, UnityConnectSettings 23) are one lower. The player reads the slots without a check: with one
/// left behind it crashes in the first frame after the splash screen.
fn manager_ids_56(sf: &mut SerializedFile, notes: &mut Vec<String>) -> unityfs::Result<()> {
    if sf.object(20).is_some_and(|o| o.class_id == 300) && sf.object(19).is_none() {
        let mut ids: Vec<i64> = sf.objects.iter().map(|o| o.path_id).filter(|&i| i >= 20).collect();
        ids.sort_unstable(); // (each into the slot the one before it left)
        for id in ids {
            let class = sf.object(id).map_or(0, |o| o.class_id);
            sf.renumber(id, id - 1)?;
            notes.push(format!("{}: path id {id} -> {}", unityfs::classes::class_name(class), id - 1));
        }
    }
    Ok(())
}

/// Objects of sf (data of Unity src) whose class layout differs in dst, rewritten in dst's
/// layout (an object saved before is converted from its saved bytes). Returns notes.
pub fn migrate(sf: &mut SerializedFile, src: &str, dst: &str) -> unityfs::Result<Vec<String>> {
    let Some(db) = sf.db().cloned() else {
        return Ok(Vec::new());
    };
    let mut notes = Vec::new();
    let from_56 = matches!((line_of(src), line_of(dst)), (Some(a), Some(b)) if moves_line(a, b));
    if from_56 {
        manager_ids_56(sf, &mut notes)?;
    }
    let objs: Vec<(i64, i32, bool)> = sf
        .objects
        .iter()
        .map(|o| (o.path_id, o.class_id, o.data.is_some()))
        .collect();
    for (pid, cid, saved) in objs {
        let Some((a, b)) = layout_change(&db, cid, src, dst) else {
            continue;
        };
        let tree = if saved {
            let data = sf.bytes(pid)?;
            sf.read_value(&a, &data)?
        } else {
            sf.read_typetree_with(pid, &a)?
        };
        let n0 = notes.len();
        let mut new = convert(&tree, &a, 0, &b, 0, b.class_name(), &mut notes);
        if from_56 {
            fix_56(b.class_name(), &tree, &mut new, &mut notes);
        }
        sf.save_typetree_with(pid, &new, &b)?;
        if notes.len() == n0 {
            notes.push(format!("{}: layout of {dst} written", b.class_name()));
        }
    }
    Ok(notes)
}

// ------------------------------------------------------------------- metadata only

/// (format, header size, metadata size, file size, data offset, first 64 bytes).
fn head(path: &Path) -> unityfs::Result<(u32, u64, u64, u64, u64, Vec<u8>)> {
    let mut h = Vec::new();
    File::open(path)?.take(64).read_to_end(&mut h)?;
    let be32 = |o: usize| -> unityfs::Result<u32> {
        h.get(o..o + 4)
            .map(|b| u32::from_be_bytes(b.try_into().unwrap()))
            .ok_or_else(|| unityfs::Error::Format("unpack_from: short header".into()))
    };
    let fmt = be32(8)?;
    if fmt < 9 {
        return Err(unityfs::Error::Format(format!(
            "{}: SerializedFile format {fmt} (before Unity 5) keeps its metadata at the end",
            path.display()
        )));
    }
    if fmt >= 22 {
        let be64 = |o: usize| u64::from_be_bytes(h[o..o + 8].try_into().unwrap());
        if h.len() < 40 {
            return Err(unityfs::Error::Format("unpack_from: short header".into()));
        }
        return Ok((fmt, 48, be32(20)? as u64, be64(24), be64(32), h));
    }
    Ok((
        fmt,
        20,
        be32(0)? as u64,
        be32(4)? as u64,
        be32(12)? as u64,
        h,
    ))
}

/// The header and metadata of a serialized file (its objects not read).
pub fn parse_metadata(path: &Path, db: Option<Arc<ClassDb>>) -> unityfs::Result<SerializedFile> {
    let src: Arc<dyn Source> = Arc::new(FileSource::open(path)?);
    let name = path
        .file_name()
        .map(|n| n.to_string_lossy().into_owned())
        .unwrap_or_default();
    SerializedFile::open(&name, src, db, None)
}

/// Rewrites path's metadata with Unity version `version` and target platform `platform`.
/// Returns the bytes the object data moved (0: rewritten in place).
pub fn retarget_metadata(
    path: &Path,
    version: &str,
    platform: u32,
    sf: &mut SerializedFile,
) -> unityfs::Result<u64> {
    let (fmt, hsize, _msize, fsize, doff, h) = head(path)?;
    sf.unity_version = version.as_bytes().to_vec();
    sf.target_platform = platform as i32;
    let meta = sf.metadata_in_place()?;
    let end = hsize + meta.len() as u64;
    let shift = if end <= doff {
        0
    } else {
        (end - doff).div_ceil(16) * 16
    };
    let ndoff = doff + shift;
    let mut blob = Vec::new();
    if fmt >= 22 {
        blob.extend(&h[..20]);
        blob.extend((meta.len() as u32).to_be_bytes());
        blob.extend((fsize + shift).to_be_bytes());
        blob.extend(ndoff.to_be_bytes());
        blob.extend(&h[40..48]);
    } else {
        blob.extend((meta.len() as u32).to_be_bytes());
        blob.extend(((fsize + shift) as u32).to_be_bytes());
        blob.extend(fmt.to_be_bytes());
        blob.extend((ndoff as u32).to_be_bytes());
        blob.extend(&h[16..20]);
    }
    blob.extend(&meta);
    blob.resize(blob.len() + (ndoff - end) as usize, 0);
    if shift == 0 {
        let mut f = OpenOptions::new().write(true).open(path)?;
        f.write_all(&blob)?;
        return Ok(0);
    }
    let tmp = crate::paths::with_suffix(path, ".retarget");
    {
        let mut fi = File::open(path)?;
        let mut fo = std::io::BufWriter::with_capacity(1 << 20, File::create(&tmp)?);
        fo.write_all(&blob)?;
        fi.seek(SeekFrom::Start(doff))?;
        std::io::copy(&mut fi, &mut fo)?;
        fo.flush()?;
    }
    // (the file is replaced, and with --consume-src it is the game's only copy: the new one on
    // the card first)
    unityfs::bgwrite::sync_file(&tmp)?;
    std::fs::rename(&tmp, path)?;
    Ok(shift)
}

/// A plain serialized file (data of Unity src) made for the player of Unity dst, in place.
/// Returns a note for the report.
pub fn retarget_file(
    path: &Path,
    src: &str,
    dst: &str,
    platform: u32,
    db: &Arc<ClassDb>,
) -> unityfs::Result<String> {
    let mut sf = parse_metadata(path, Some(db.clone()))?;
    if sf.enable_type_tree {
        let (_, hsize, ..) = head(path)?;
        let mut f = OpenOptions::new().write(true).open(path)?;
        f.seek(SeekFrom::Start(hsize + sf.unity_version.len() as u64 + 1))?;
        f.write_all(&if sf.header.big {
            platform.to_be_bytes()
        } else {
            platform.to_le_bytes()
        })?;
        return Ok(format!(
            "platform -> {platform}; type trees: version {} kept",
            String::from_utf8_lossy(&sf.unity_version)
        ));
    }
    let classes: Vec<i32> = sf.types.iter().map(|t| t.class_id).collect();
    if !classes
        .iter()
        .any(|&c| layout_change(db, c, src, dst).is_some())
    {
        let shift = retarget_metadata(path, dst, platform, &mut sf)?;
        let moved = if shift != 0 {
            format!(" (object data moved by {shift} bytes)")
        } else {
            String::new()
        };
        return Ok(format!(
            "platform -> {platform}, version {src} -> {dst}{moved}"
        ));
    }
    drop(sf);
    let mut full = unityfs::DataFile::open(
        path,
        &unityfs::Options {
            db: Some(db.clone()),
            ..Default::default()
        },
    )?;
    let notes = migrate(&mut full.sf, src, dst)?;
    full.sf.target_platform = platform as i32;
    full.sf.unity_version = dst.as_bytes().to_vec();
    let tmp = crate::paths::with_suffix(path, ".retarget");
    full.write_to(&tmp, false)?;
    drop(full);
    unityfs::bgwrite::sync_file(&tmp)?;
    std::fs::rename(&tmp, path)?;
    Ok(format!(
        "platform -> {platform}, version {src} -> {dst}; {}",
        notes.join("; ")
    ))
}

#[cfg(test)]
mod tests {
    use super::*;
    use unityfs::Node;

    fn tree(nodes: &[(i32, &str, &str, i32, i32)]) -> TypeTree {
        TypeTree::from_list(
            nodes
                .iter()
                .map(|&(l, t, n, s, m)| {
                    let mut x = Node::new(l, t, n, s, 1);
                    x.meta_flag = Some(m);
                    x
                })
                .collect(),
        )
        .unwrap()
    }

    #[test]
    fn convert_by_name() {
        let a = tree(&[
            (0, "PlayerSettings", "Base", -1, 0),
            (1, "bool", "displayResolutionDialog", 1, 0x4000),
            (1, "int", "iosAppInBackgroundBehavior", 4, 0),
            (1, "float", "x", 4, 0),
        ]);
        let b = tree(&[
            (0, "PlayerSettings", "Base", -1, 0),
            (1, "bool", "displayResolutionDialog", 1, 0),
            (1, "bool", "iosUseCustomAppBackgroundBehavior", 1, 0x4000),
            (1, "int", "x", 4, 0),
        ]);
        let mut s = unityfs::Struct::default();
        s.set("displayResolutionDialog", Value::Bool(true));
        s.set("iosAppInBackgroundBehavior", Value::I32(0));
        s.set("x", Value::F32(2.5));
        let mut notes = Vec::new();
        let v = convert(
            &Value::Struct(s),
            &a,
            0,
            &b,
            0,
            "PlayerSettings",
            &mut notes,
        );
        assert_eq!(
            notes,
            [
                "PlayerSettings.iosUseCustomAppBackgroundBehavior added (bool False)",
                "PlayerSettings.iosAppInBackgroundBehavior dropped (was 0)"
            ]
        );
        let bytes = unityfs::value::write(&b, &v, false, None).unwrap();
        assert_eq!(bytes, [1, 0, 0, 0, 2, 0, 0, 0]);
    }

    #[test]
    fn from_5_6() {
        assert!(moves_line((5, 6), (2017, 4)));
        assert!(!moves_line((2017, 4), (2017, 4)) && !moves_line((5, 6), (2018, 4)));
        let st = |f: &[(&str, Value)]| {
            let mut s = unityfs::Struct::default();
            f.iter().for_each(|(n, v)| s.set(n, v.clone()));
            Value::Struct(s)
        };
        let mut notes = Vec::new();
        // MonoManager: 48 slots of the engine's, then the game's assemblies
        let old = st(&[("m_AssemblyNames", Value::Array(["UnityEngine.dll", "", "Game.dll"].map(Value::str).to_vec()))]);
        let mut new = st(&[("m_AssemblyNames", Value::Array(vec![])), ("m_AssemblyTypes", Value::Array(vec![]))]);
        fix_56("MonoManager", &old, &mut new, &mut notes);
        let names = new.get("m_AssemblyNames").unwrap().as_array().unwrap();
        assert_eq!(names.len(), crate::ggm::BUILTIN_ASSEMBLY_SLOTS + 1);
        assert_eq!(names[48].as_str(), Some("Game.dll"));
        let types = new.get("m_AssemblyTypes").unwrap().as_array().unwrap();
        assert_eq!([0, 46, 47, 48].map(|i| types[i].as_i64().unwrap()), [0, 0, 2, 1]);
        // one wrap mode became three; a name the layout lacks is not added
        let old = st(&[("m_TextureSettings", st(&[("m_WrapMode", Value::I32(1))]))]);
        let mut new = st(&[("m_TextureSettings", st(&[("m_WrapU", Value::I64(0)), ("m_WrapV", Value::I64(0))]))]);
        fix_56("Texture2D", &old, &mut new, &mut notes);
        assert_eq!(new.path(&["m_TextureSettings", "m_WrapV"]).unwrap().as_i64(), Some(1));
        assert!(new.path(&["m_TextureSettings", "m_WrapW"]).is_none());
        // a box's size is the shape's scale
        let old = st(&[("ShapeModule", st(&[("type", Value::I32(5)), ("boxX", Value::F32(2.0)), ("boxY", Value::F32(3.0)), ("boxZ", Value::F32(4.0))]))]);
        let mut new = st(&[("ShapeModule", st(&[("m_Scale", vec3(0.0, 0.0, 0.0))]))]);
        fix_56("ParticleSystem", &old, &mut new, &mut notes);
        assert_eq!(new.path(&["ShapeModule", "m_Scale"]), Some(&vec3(2.0, 3.0, 4.0)));
    }

    #[test]
    fn manager_renumbered() {
        let dir = std::env::temp_dir().join(format!("androiddata-rn-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let p = dir.join("globalgamemanagers");
        std::fs::write(&p, no_tree_file("5.6.2p4", &[(1, b"abcd"), (20, b"efgh")], 0)).unwrap();
        let mut sf = parse_metadata(&p, None).unwrap();
        assert!(sf.renumber(20, 1).is_err());
        sf.renumber(20, 19).unwrap();
        std::fs::write(&p, sf.save().unwrap()).unwrap();
        let back = parse_metadata(&p, None).unwrap();
        assert!(back.object(20).is_none());
        assert_eq!(back.original_bytes(19).unwrap(), b"efgh");
        assert_eq!(back.original_bytes(1).unwrap(), b"abcd");
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn managers_of_5_6_move_down() {
        let dir = std::env::temp_dir().join(format!("androiddata-mg-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let p = dir.join("globalgamemanagers");
        let ids = |objs: &[(i64, &[u8])]| {
            std::fs::write(&p, no_tree_file_of("5.6.3f1", 300, objs, 0)).unwrap();
            let mut sf = parse_metadata(&p, None).unwrap();
            let mut notes = Vec::new();
            manager_ids_56(&mut sf, &mut notes).unwrap();
            std::fs::write(&p, sf.save().unwrap()).unwrap();
            let back = parse_metadata(&p, None).unwrap();
            let got: Vec<(i64, Vec<u8>)> =
                back.objects.iter().map(|o| (o.path_id, back.original_bytes(o.path_id).unwrap())).collect();
            (got, notes.len())
        };
        // 5.6.3f1's slots (18, 19 and 22 are empty) become those a 2017.4.40f1 build has
        let (got, notes) = ids(&[(17, b"a"), (20, b"b"), (21, b"c"), (23, b"d")]);
        assert_eq!(got, [(17, b"a".to_vec()), (19, b"b".to_vec()), (20, b"c".to_vec()), (22, b"d".to_vec())]);
        assert_eq!(notes, 3);
        // a file that has 2017.4's slots already is left alone
        let (got, notes) = ids(&[(17, b"a"), (19, b"b"), (20, b"c"), (22, b"d")]);
        assert_eq!(got.iter().map(|o| o.0).collect::<Vec<_>>(), [17, 19, 20, 22]);
        assert_eq!(notes, 0);
        let _ = std::fs::remove_dir_all(&dir);
    }

    /// A format 17 serialized file without type trees: objects (path id, bytes), the data at
    /// `data_offset` (room after the metadata, as Unity leaves).
    fn no_tree_file(version: &str, objs: &[(i64, &[u8])], pad: usize) -> Vec<u8> {
        no_tree_file_of(version, 129, objs, pad)
    }

    /// The same, the objects of another class.
    fn no_tree_file_of(version: &str, class_id: i32, objs: &[(i64, &[u8])], pad: usize) -> Vec<u8> {
        let mut m = unityfs::bin::Writer::new(false);
        m.cstr(version.as_bytes());
        m.i32(2);
        m.u8(0);
        m.i32(1);
        m.i32(class_id);
        m.u8(0);
        m.i16(-1);
        m.bytes(&[0x11; 16]);
        m.i32(objs.len() as i32);
        let mut data = Vec::new();
        for (pid, b) in objs {
            while (m.len() + 20) % 4 != 0 {
                m.u8(0);
            }
            while data.len() % 8 != 0 {
                data.push(0);
            }
            m.i64(*pid);
            m.u32(data.len() as u32);
            m.u32(b.len() as u32);
            m.i32(0);
            data.extend_from_slice(b);
        }
        m.i32(0);
        m.i32(0);
        m.cstr(b"");
        let data_offset = (20 + m.len()).div_ceil(16) * 16 + pad;
        let mut f = unityfs::bin::Writer::new(true);
        f.u32(m.len() as u32);
        f.u32((data_offset + data.len()) as u32);
        f.u32(17);
        f.u32(data_offset as u32);
        f.bytes(&[0, 0, 0, 0]);
        f.bytes(&m.buf);
        f.buf.resize(data_offset, 0);
        f.bytes(&data);
        f.buf
    }

    #[test]
    fn metadata_retargeted() {
        let dir = std::env::temp_dir().join(format!("androiddata-rt-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let objs: &[(i64, &[u8])] = &[(1, b"abcdefgh"), (7, b"xyz")];
        // (one byte more fits the alignment's slack; 25 more move the data by 16, unless there is room)
        for (k, (to, pad, moved)) in [
            ("2017.4.40f1", 0usize, 0u64),
            ("2017.4.40f1-and-thirty-more-bytes!!", 0, 16),
            ("2017.4.40f1-and-thirty-more-bytes!!", 32, 0),
        ]
        .into_iter()
        .enumerate()
        {
            let p = dir.join(format!("level{k}"));
            std::fs::write(&p, no_tree_file("2017.4.9f1", objs, pad)).unwrap();
            let mut sf = parse_metadata(&p, None).unwrap();
            let shift = retarget_metadata(&p, to, 13, &mut sf).unwrap();
            assert_eq!(shift, moved, "{to} {pad}");
            let back = parse_metadata(&p, None).unwrap();
            assert_eq!(back.unity_version, to.as_bytes());
            assert_eq!(back.target_platform, 13);
            for (pid, b) in objs {
                assert_eq!(back.original_bytes(*pid).unwrap(), *b);
            }
            assert_eq!(back.header.file_size, std::fs::metadata(&p).unwrap().len());
        }
        let _ = std::fs::remove_dir_all(&dir);
    }
}
