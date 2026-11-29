//! Step `shadertrim` (pmu's own): a shader's programs the handheld can never run, taken out of every Shader in the
//! data and the asset bundles (each bundle carries its own copy of the shaders its materials use: Bomb Rush
//! Cyberfunk's first level loads 22 copies of Standard, 3.5 MB each in Unity's memory, 88 MB on a 1 GB handheld).
//!
//!   platforms = true   the other platforms' blobs dropped where the shader has GLES3 programs (the setup made
//!                      them from the D3D11 or OpenGL Core ones; the player on the handheld reads only GLES3's):
//!                      exact; Unity keeps a shader's whole compressed blob, every platform's, in memory
//!   standard_lod300 = true   the Standard shaders' LOD-300 SubShader taken out where the quality profile's
//!                      LOD-150 one runs first (only when the quality step applied `standard_lod150`: it records that in the job state): a SubShader
//!                      after one that runs is never picked, so its programs are taken out of the GLES3 blob too
//!                      and the other entries renumbered (two thirds of a Standard copy's GLES3 programs). The
//!                      LOD-150 SubShader is put first here when the quality step has not (bundles); the picture is
//!                      then the quality profile's.
use super::{edits, objects, section};
use crate::error::{Error, Result};
use crate::job::Job;
use crate::pyjson::Json;
use shaderx::blob::{self, ShaderBlobs, Slot};
use std::collections::{BTreeMap, BTreeSet};
use unityfs::Value;

pub const STEP: &str = "shadertrim";

const STANDARD: [&str; 4] = ["Standard", "Standard (Specular setup)", "Standard (Roughness setup)", "Autodesk Interactive"];
const GLES3_TYPES: [i64; 3] = [blob::GPU_GLES31AEP, blob::GPU_GLES31, blob::GPU_GLES3];
const STAGES: [&str; 6] = ["progVertex", "progFragment", "progGeometry", "progHull", "progDomain", "progRayTracing"];

fn lod(ss: &Value) -> i64 {
    ss.get("m_LOD").and_then(Value::as_int).map_or(0, |v| v as i64)
}

/// A pass's LightMode tag (upper case), "" without one.
fn mode(p: &Value) -> String {
    // (the pass's state holds the LightMode tag; the pass's own m_Tags list is there too, often empty)
    let lists = [p.path(&["m_State", "m_Tags", "tags"]), p.path(&["m_Tags", "tags"])];
    for tg in lists.into_iter().flatten().filter_map(Value::as_array).flatten() {
        if let Value::Pair(kv) = tg {
            // (ShaderLab keeps tag names upper case: LIGHTMODE)
            if String::from_utf8_lossy(kv.0.as_bytes().unwrap_or(&[])).eq_ignore_ascii_case("LightMode") {
                return String::from_utf8_lossy(kv.1.as_bytes().unwrap_or(&[])).to_uppercase();
            }
        }
    }
    String::new()
}

/// Each GLES3 subprogram list of a SubShader's passes, as (list, its parameter indices if a tier's): mutable.
fn for_lists(ss: &mut Value, f: &mut dyn FnMut(&mut Vec<Value>, Option<&mut Value>)) {
    let Some(Value::Array(passes)) = ss.get_mut("m_Passes") else { return };
    for p in passes.iter_mut() {
        for st in STAGES {
            let Some(prog) = p.get_mut(st) else { continue };
            if let Some(Value::Array(l)) = prog.get_mut("m_SubPrograms") {
                f(l, None);
            }
            // tiers: m_PlayerSubPrograms[k] with m_ParameterBlobIndices[k]
            let n = prog.get("m_PlayerSubPrograms").and_then(Value::as_array).map_or(0, Vec::len);
            for k in 0..n {
                let mut pbi = prog.get_mut("m_ParameterBlobIndices").and_then(Value::as_array_mut).and_then(|a| a.get_mut(k)).cloned();
                if let Some(Value::Array(tiers)) = prog.get_mut("m_PlayerSubPrograms") {
                    if let Some(Value::Array(l)) = tiers.get_mut(k) {
                        f(l, pbi.as_mut());
                    }
                }
                if let (Some(new), Some(Value::Array(a))) = (pbi, prog.get_mut("m_ParameterBlobIndices")) {
                    if let Some(slot) = a.get_mut(k) {
                        *slot = new;
                    }
                }
            }
        }
    }
}

fn int_like(old: &Value, n: i64) -> Value {
    match old {
        Value::U32(_) => Value::U32(n as u32),
        Value::I64(_) => Value::I64(n),
        Value::U64(_) => Value::U64(n as u64),
        Value::U16(_) => Value::U16(n as u16),
        Value::I16(_) => Value::I16(n as i16),
        Value::U8(_) => Value::U8(n as u8),
        _ => Value::I32(n as i32),
    }
}

/// The GLES3 program and parameter blob indices the SubShaders name.
fn used(subs: &mut [Value]) -> (BTreeSet<i64>, BTreeSet<i64>) {
    let (mut progs, mut params) = (BTreeSet::new(), BTreeSet::new());
    for ss in subs.iter_mut() {
        for_lists(ss, &mut |l, pbi| {
            for (i, sp) in l.iter().enumerate() {
                if !GLES3_TYPES.contains(&sp.get("m_GpuProgramType").and_then(Value::as_i64).unwrap_or(-1)) {
                    continue;
                }
                if let Some(b) = sp.get("m_BlobIndex").and_then(Value::as_i64) {
                    progs.insert(b);
                }
                if let Some(x) = pbi.as_deref().and_then(|p| match p {
                    Value::Array(a) => a.get(i).and_then(Value::as_i64),
                    Value::Bytes(b) => b.get(i).map(|&x| x as i64),
                    _ => None,
                }) {
                    params.insert(x);
                }
            }
        });
    }
    (progs, params)
}

/// Trims one Shader tree; returns what it did ("" for nothing).
fn trim(t: &mut Value, drop_platforms: bool, lod300: bool, unused: bool) -> Result<String> {
    let name = t.path(&["m_ParsedForm", "m_Name"]).and_then(Value::as_str).unwrap_or("").to_string();
    let fields = super::shaders::shader_of(t)?.blob;
    let mut sb = ShaderBlobs::read(&fields).map_err(|e| Error::Value(format!("{name}: {e}")))?;
    if !sb.platforms.contains_key(&blob::PLATFORM_GLES3PLUS) {
        return Ok(String::new());
    }
    let mut did = Vec::new();
    if drop_platforms {
        let others: Vec<i64> = sb.platforms.keys().copied().filter(|&p| p != blob::PLATFORM_GLES3PLUS).collect();
        for p in &others {
            sb.remove(*p);
        }
        if !others.is_empty() {
            did.push(format!("platforms {others:?} dropped"));
            // their subprograms out of every list (and a tier's parameter indices at the same places): the parsed
            // form Unity keeps of each one (keywords, the blob index) for programs it can no longer read
            let mut gone = 0usize;
            if let Some(Value::Array(subs)) = t.path_mut(&["m_ParsedForm", "m_SubShaders"]) {
                for ss in subs.iter_mut() {
                    for_lists(ss, &mut |l, mut pbi| {
                        let keep: Vec<bool> = l
                            .iter()
                            .map(|sp| GLES3_TYPES.contains(&sp.get("m_GpuProgramType").and_then(Value::as_i64).unwrap_or(-1)))
                            .collect();
                        if keep.iter().all(|&k| k) {
                            return;
                        }
                        // a tier's parameter indices must stay aligned with its list: only when they can be cut the same way
                        let pbi_ok = match pbi.as_deref() {
                            None => true,
                            Some(Value::Array(a)) => a.len() == l.len(),
                            Some(_) => false,
                        };
                        if !pbi_ok {
                            return;
                        }
                        let mut it = keep.iter();
                        l.retain(|_| *it.next().unwrap());
                        if let Some(Value::Array(a)) = pbi.as_deref_mut() {
                            let mut it = keep.iter();
                            a.retain(|_| *it.next().unwrap());
                        }
                        gone += keep.iter().filter(|&&k| !k).count();
                    });
                }
            }
            if gone > 0 {
                did.push(format!("{gone} other-platform subprograms out of the parsed form"));
            }
        }
    }
    if unused {
        // a terrain shader nothing can draw with (`unused_terrain`): its SubShaders and GLES3 programs out; Unity
        // loads it as a shader with nothing supported, as it would one no SubShader of runs on the handheld
        if let Some(subs) = t.path_mut(&["m_ParsedForm", "m_SubShaders"]).and_then(Value::as_array_mut) {
            let n = subs.len();
            subs.clear();
            let n_old = sb.segments(blob::PLATFORM_GLES3PLUS).map_or(0, |v| v.len());
            let sc = sb.stage_counts.as_ref().and_then(|m| m.get(&blob::PLATFORM_GLES3PLUS).copied());
            sb.set_entries(blob::PLATFORM_GLES3PLUS, &[], &[], sc);
            did.push(format!("unused: {n} SubShader(s) and {n_old} GLES3 entries out"));
        }
    }
    if !unused && lod300 && STANDARD.contains(&name.as_str()) {
        let subs = t.path_mut(&["m_ParsedForm", "m_SubShaders"]).and_then(Value::as_array_mut);
        if let Some(subs) = subs {
            // the LOD-150 SubShader (one with ForwardBase, ForwardAdd and ShadowCaster passes) first
            let low = subs.iter().position(|ss| {
                lod(ss) < 300 && {
                    let modes: BTreeSet<String> = ss.get("m_Passes").and_then(Value::as_array).into_iter().flatten().map(mode).collect();
                    ["FORWARDBASE", "FORWARDADD", "SHADOWCASTER"].iter().all(|m| modes.contains(*m))
                }
            });
            if let Some(i) = low {
                if i != 0 {
                    let s = subs.remove(i);
                    subs.insert(0, s);
                    did.push("LOD-150 SubShader first".into());
                }
                let before = subs.len();
                // every SubShader after the first of LOD 300 or more: never picked while the first runs
                let first = subs[0].clone();
                subs.retain(|ss| lod(ss) < 300);
                if subs.is_empty() {
                    subs.push(first);
                }
                if subs.len() < before {
                    did.push(format!("{} LOD-300 SubShader(s) taken out", before - subs.len()));
                    // the GLES3 entries the rest name, renumbered
                    let (progs, params) = used(subs);
                    let all: BTreeSet<i64> = progs.union(&params).copied().collect();
                    let es = sb.entries(blob::PLATFORM_GLES3PLUS, &params, Some(&progs)).map_err(|e| Error::Value(format!("{name}: {e}")))?;
                    let segs = sb.segments(blob::PLATFORM_GLES3PLUS).unwrap_or_else(|_| vec![0; es.len()]);
                    let mut map: BTreeMap<i64, i64> = BTreeMap::new();
                    let (mut ne, mut ns): (Vec<Option<Slot>>, Vec<i64>) = (Vec::new(), Vec::new());
                    for (i, e) in es.into_iter().enumerate() {
                        if all.contains(&(i as i64)) {
                            map.insert(i as i64, ne.len() as i64);
                            ne.push(e);
                            ns.push(*segs.get(i).unwrap_or(&0));
                        }
                    }
                    let n_old = segs.len();
                    for ss in subs.iter_mut() {
                        for_lists(ss, &mut |l, mut pbi| {
                            for (i, sp) in l.iter_mut().enumerate() {
                                if !GLES3_TYPES.contains(&sp.get("m_GpuProgramType").and_then(Value::as_i64).unwrap_or(-1)) {
                                    continue;
                                }
                                if let Some(old) = sp.get("m_BlobIndex").cloned() {
                                    if let Some(&n) = old.as_i64().and_then(|b| map.get(&b)) {
                                        let _ = sp.set("m_BlobIndex", int_like(&old, n));
                                    }
                                }
                                if let Some(Value::Array(a)) = pbi.as_deref_mut() {
                                    if let Some(x) = a.get_mut(i) {
                                        if let Some(&n) = x.as_i64().and_then(|b| map.get(&b)) {
                                            *x = int_like(x, n);
                                        }
                                    }
                                }
                            }
                        });
                    }
                    let sc = sb.stage_counts.as_ref().and_then(|m| m.get(&blob::PLATFORM_GLES3PLUS).copied());
                    sb.set_entries(blob::PLATFORM_GLES3PLUS, &ne, &ns, sc);
                    did.push(format!("GLES3 entries {n_old} -> {}", ne.len()));
                }
            }
        }
    }
    if did.is_empty() {
        return Ok(String::new());
    }
    let stored = sb.store().map_err(|e| Error::Value(format!("{name}: {e}")))?;
    super::shaders::set_blob(t, &stored)?;
    Ok(format!("{name}: {}", did.join(", ")))
}

pub fn run(job: &mut Job) -> Result<()> {
    let c = section(
        &job.cfg,
        STEP,
        &[("platforms", Json::Bool(true)), ("standard_lod300", Json::Bool(true)), ("unused_terrain", Json::Bool(true))],
    )?;
    let drop_platforms = c.get("platforms").is_some_and(Json::truthy);
    let mut lod300 = c.get("standard_lod300").is_some_and(Json::truthy);
    if lod300 && !job.state.get("quality_std_lod150").is_some_and(Json::truthy) {
        // (the quality step did not put the LOD-150 SubShader first: off, deferred, an SRP, or the step not run;
        // the LOD-300 SubShader is then the one the game draws with and stays)
        job.log(&format!("{STEP}: Standard's LOD-300 SubShader kept (the quality step's standard_lod150 not applied)"));
        lod300 = false;
    }
    let files: Vec<String> = edits::data_files(&job.src)
        .into_iter()
        .filter(|rel| edits::unity_file(&job.path_in(rel)).unwrap_or(false))
        .collect();
    let gone = if c.get("unused_terrain").is_some_and(Json::truthy) { unused_terrain(job, &files)? } else { BTreeSet::new() };
    let (mut n, mut before, mut after) = (0usize, 0u64, 0u64);
    let mut counts: BTreeMap<String, usize> = BTreeMap::new();
    for rel in &files {
        if job.is_done(STEP, rel) {
            continue;
        }
        let o = unityfs::Options { all_serialized: true, ..Default::default() };
        let Ok(mut f) = job.open(&job.path_in(rel), o) else {
            job.mark_done(STEP, rel)?;
            continue;
        };
        let mut changed = 0;
        for k in 0..f.file_count() {
            f.select(k)?;
            for (pid, class) in objects(&f) {
                if class != "Shader" {
                    continue;
                }
                let Ok(mut t) = f.sf.read_typetree(pid) else { continue };
                let b0 = t.get("compressedBlob").and_then(Value::as_bytes).map_or(0, <[u8]>::len) as u64;
                let dead = gone.contains(&(own_of(&f, rel, k), pid));
                match trim(&mut t, drop_platforms, lod300, dead) {
                    Ok(s) if !s.is_empty() => {
                        let b1 = t.get("compressedBlob").and_then(Value::as_bytes).map_or(0, <[u8]>::len) as u64;
                        before += b0;
                        after += b1;
                        f.sf.save_typetree(pid, &t)?;
                        changed += 1;
                        *counts.entry(s.split(':').next().unwrap_or("").to_string()).or_default() += 1;
                    }
                    Ok(_) => {}
                    Err(e) => job.log(&format!("{STEP}: {rel}: a shader left as it is: {e}")),
                }
            }
        }
        if changed > 0 {
            job.write_with(rel, |tmp| Ok(f.write_to(tmp, false)?))?;
            n += changed;
        }
        drop(f);
        job.mark_done(STEP, rel)?;
    }
    let top: Vec<String> = {
        let mut v: Vec<_> = counts.into_iter().collect();
        v.sort_by(|a, b| b.1.cmp(&a.1));
        v.into_iter().take(8).map(|(k, c)| format!("{k} x{c}")).collect()
    };
    job.log(&format!(
        "{STEP}: {n} shaders trimmed, their compressed blobs {:.1} -> {:.1} MB ({})",
        before as f64 / 1048576.0,
        after as f64 / 1048576.0,
        top.join(", ")
    ));
    Ok(())
}

/// A serialized file's own name as other files' PPtrs name it (lower case): a bundle's node (CAB-...), or the data
/// file's name.
fn own_of(f: &unityfs::DataFile, rel: &str, k: usize) -> String {
    let p = if f.is_bundle { f.file_names().get(k).cloned().unwrap_or_default() } else { rel.to_string() };
    base(&p)
}

fn base(p: &str) -> String {
    let p = p.replace('\\', "/");
    p.rsplit('/').next().unwrap_or(&p).to_lowercase()
}

/// The terrain shaders (Nature/Terrain/*, Hidden/TerrainEngine/*) nothing can draw with, as (file, path id): only
/// a Terrain component draws with them besides a Material that names one, so none when the data has a Terrain;
/// otherwise each one no Material names and no shader drawn with reaches as its fallback or a UsePass, transitively
/// (every non-terrain shader counts as drawn with; a shader's Dependency tags, AddPassShader, BaseMapShader and the
/// like, are what a Terrain component draws with, so they are not followed), and no managed assembly names (a Shader.Find, in .NET's UTF-16 strings). Every file is read:
/// one that cannot be (or a Material whose shader cannot be read) keeps them all.
fn unused_terrain(job: &mut Job, files: &[String]) -> Result<BTreeSet<(String, i64)>> {
    let terrain = |n: &str| n.starts_with("Nature/Terrain/") || n.starts_with("Hidden/TerrainEngine/");
    let mut shaders: BTreeMap<(String, i64), String> = BTreeMap::new();
    let mut named: BTreeSet<(String, i64)> = BTreeSet::new();
    let mut deps: BTreeMap<(String, i64), Vec<(String, i64)>> = BTreeMap::new();
    let mut by_material: BTreeMap<(String, i64), String> = BTreeMap::new();
    let mut via: BTreeMap<(String, i64), (String, i64)> = BTreeMap::new();
    // every shader's name, and the shader names its parsed form's Dependency tags give (AddPassShader,
    // BaseMapShader, BillboardShader, Details0...: what a Terrain component draws with), its fallback not among them
    let mut name_of: BTreeMap<(String, i64), String> = BTreeMap::new();
    let mut tag_deps: BTreeMap<(String, i64), BTreeSet<String>> = BTreeMap::new();
    let none = BTreeSet::new();
    for rel in files {
        let o = unityfs::Options { all_serialized: true, ..Default::default() };
        let Ok(mut f) = job.open(&job.path_in(rel), o) else {
            job.log(&format!("{STEP}: unused_terrain: {rel} not read: the terrain shaders kept"));
            return Ok(none);
        };
        for k in 0..f.file_count() {
            f.select(k)?;
            let own = own_of(&f, rel, k);
            let key = |sf: &unityfs::SerializedFile, v: Option<&Value>| -> Option<(String, i64)> {
                let v = v?;
                let fid = v.get("m_FileID").and_then(Value::as_i64)?;
                let pid = v.get("m_PathID").and_then(Value::as_i64)?;
                if pid == 0 {
                    return None;
                }
                let file = if fid == 0 { own.clone() } else { base(&String::from_utf8_lossy(&sf.externals.get(usize::try_from(fid - 1).ok()?)?.path)) };
                Some((file, pid))
            };
            for (pid, class) in objects(&f) {
                match class.as_str() {
                    "Terrain" => {
                        job.log(&format!("{STEP}: unused_terrain: {rel} has a Terrain: the terrain shaders kept"));
                        return Ok(none);
                    }
                    "Material" => {
                        let Ok(m) = f.sf.read_typetree(pid) else {
                            job.log(&format!("{STEP}: unused_terrain: a Material of {rel} not read: the terrain shaders kept"));
                            return Ok(none);
                        };
                        if let Some(k) = key(&f.sf, m.get("m_Shader")) {
                            by_material.insert(k.clone(), format!("{rel}: {}", m.get("m_Name").and_then(Value::as_str).unwrap_or("")));
                            named.insert(k);
                        }
                    }
                    "Shader" => {
                        let Ok(t) = f.sf.read_typetree(pid) else { continue };
                        let name = t.path(&["m_ParsedForm", "m_Name"]).and_then(Value::as_str).unwrap_or("").to_string();
                        let ds: Vec<(String, i64)> =
                            t.get("m_Dependencies").and_then(Value::as_array).into_iter().flatten().filter_map(|d| key(&f.sf, Some(d))).collect();
                        if terrain(&name) {
                            shaders.insert((own.clone(), pid), name.clone());
                        } else {
                            // (every other shader counts as drawn with: its dependencies are)
                            named.insert((own.clone(), pid));
                        }
                        deps.insert((own.clone(), pid), ds);
                        let fallback = t.path(&["m_ParsedForm", "m_FallbackName"]).and_then(Value::as_str).unwrap_or("").to_string();
                        let tags: BTreeSet<String> = t
                            .path(&["m_ParsedForm", "m_Dependencies"])
                            .and_then(Value::as_array)
                            .into_iter()
                            .flatten()
                            .filter_map(|d| d.get("to").and_then(Value::as_str).map(str::to_string))
                            .filter(|n| *n != fallback)
                            .collect();
                        tag_deps.insert((own.clone(), pid), tags);
                        name_of.insert((own.clone(), pid), name.clone());
                    }
                    _ => {}
                }
            }
        }
    }
    // a dependency (AddPass, BaseMap, a billboard) of a shader drawn with is drawn with too
    let mut todo: Vec<(String, i64)> = named.iter().cloned().collect();
    while let Some(k) = todo.pop() {
        let tags = tag_deps.get(&k).cloned().unwrap_or_default();
        for d in deps.get(&k).into_iter().flatten() {
            // a Dependency tag's shader is drawn only by a Terrain component (there is none): not followed;
            // the fallback and UsePass shaders are (Unity takes a missing pass, a ShadowCaster, from the fallback)
            if name_of.get(d).is_some_and(|n| tags.contains(n)) {
                continue;
            }
            if named.insert(d.clone()) {
                via.insert(d.clone(), k.clone());
                todo.push(d.clone());
            }
        }
    }
    // assemblies: a name in a UTF-16 string (Shader.Find) keeps that shader
    let mut code: Vec<Vec<u8>> = Vec::new();
    for (dir, names) in job.walk("Managed") {
        for n in names.iter().filter(|n| n.ends_with(".dll")) {
            if let Ok(b) = std::fs::read(job.path_in(&format!("{dir}/{n}"))) {
                code.push(b);
            }
        }
    }
    if code.is_empty() {
        job.log(&format!("{STEP}: unused_terrain: no managed assembly beside the data to read: the terrain shaders kept"));
        return Ok(none);
    }
    let in_code = |name: &str| {
        let u: Vec<u8> = name.encode_utf16().flat_map(u16::to_le_bytes).collect();
        code.iter().any(|b| b.windows(u.len()).any(|w| w == u.as_slice()))
    };
    let mut out = BTreeSet::new();
    let mut kept = Vec::new();
    for (k, name) in &shaders {
        if named.contains(k) {
            let why = match (by_material.get(k), via.get(k)) {
                (Some(m), _) => format!("material {m}"),
                (None, Some(p)) => format!("a dependency of {} {}", p.0, p.1),
                _ => "?".into(),
            };
            kept.push(format!("{name} ({why})"));
        } else if in_code(name) {
            kept.push(format!("{name} (named in the game's code)"));
        } else {
            out.insert(k.clone());
        }
    }
    kept.sort();
    kept.dedup();
    job.log(&format!("{STEP}: unused_terrain: {} terrain shaders unused, kept: {}", out.len(), if kept.is_empty() { "none".into() } else { kept.join(", ") }));
    Ok(out)
}
