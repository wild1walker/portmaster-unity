//! Step `shaders` (shaders/step.py): GLES3 programs for every Shader in a game's data, each
//! translated by shaderx from its OpenGL Core programs.
//!
//! Files searched: the serialized files (globalgamemanagers, level<n>, *.assets),
//! Resources/unity_builtin_extra, and the asset bundles under StreamingAssets whose names match
//! `bundles` (a regular expression; a bundle is rewritten only when one of its shaders changes).
//! Each file is opened as the Python's Loaded opens it (a bundle of more than 64 MB unpacked into
//! the step's work folder), its Shader trees read, given to shaderx, the changed ones saved and
//! the file written in place. A bundle with several serialized files (a scene bundle: the scene
//! and its .sharedAssets) has each one's shaders converted, the files that changed saved (pmu's
//! own: the Python leaves such a bundle as it is). A bundle the step cannot read, and a file
//! under StreamingAssets that looks like a Unity bundle of another kind, is left as it is with a
//! warning at the end of the step's summary.
//!
//! Ported: the OpenGL Core source (`from: glcore`), `precision`, `replace`, `optimize`,
//! `glcore4x`, `bundles`, `grab_fetch` and `grab_fetch_names` (grabfetch.rs), compute shaders
//! (`compute`, on by default: compute.rs), `fused_post` (fusedpost.rs), Direct3D 11 programs
//! (`from: d3d11`, Windows builds: d3d11.rs with shaderx's dxbc and the setup's pmhlslcc), Vulkan
//! programs (`from: vulkan`: vulkan.rs with shaderx's vulkan and the setup's pmspirvcross), Metal
//! programs (`from: metal`, macOS builds without OpenGL Core: metal.rs with shaderx's metal). Not
//! in the Python: `dead_varyings` (true: vertex outputs the fragment stage never reads made plain
//! globals, shaderx::glsl::dead_varyings; off by default) and `programs` (a port's own GLES3
//! programs for shaders with a geometry stage; none by default).
use super::compute;
use super::d3d11;
use super::fusedpost;
use super::grabfetch;
use super::metal;
use super::vulkan;
use super::{field, field_mut, objects, Args};
use crate::error::{Error, Result};
use crate::job::{drop_spill, Job};
use crate::pyjson::Json;
use shaderx::blob::{BlobFields, Lengths};
use shaderx::convert::{self, Edit, Pass, Shader, StageProgram, SubProgram, STAGES};
use shaderx::glsl::Optimize;
use shaderx::Translations;
use std::collections::HashMap;
use std::path::Path;
use unityfs::Value;

const SOURCES: [&str; 4] = ["glcore", "d3d11", "vulkan", "metal"];

/// The Shader.platforms value of a source's programs (step.SOURCES).
fn source_platform(src: &str) -> i64 {
    match src {
        "glcore" => shaderx::blob::PLATFORM_GLCORE,
        "d3d11" => shaderx::blob::PLATFORM_D3D11,
        "vulkan" => shaderx::blob::PLATFORM_VULKAN,
        _ => shaderx::blob::PLATFORM_METAL,
    }
}

/// The step's settings from the config's `shaders` section (__main__._builtin and step.run).
struct Settings {
    precision: String,
    replace: bool,
    bundles: Option<regex::Regex>,
    optimize: Optimize,
    sources: Vec<String>,
    glcore4x: bool,
    /// programs: {"<shader name>": "<GLES3 program text>"} for programs with a geometry stage.
    programs: std::collections::BTreeMap<String, String>,
    compute: bool,
    /// grab_fetch: None (off), Some(false) (true: where Unity reports framebuffer fetch),
    /// Some(true) ("always").
    grab_fetch: Option<bool>,
    /// grab_fetch_names: the regex, or why it does not compile.
    grab_fetch_names: Option<std::result::Result<regex::Regex, String>>,
}

/// A Python-style value check: `v in (allowed...)` with Python's == (1 == True).
fn one_of(v: &Json, allowed: &[Json]) -> bool {
    allowed.iter().any(|a| a == v)
}

fn str_list(v: &Json) -> Vec<String> {
    match v {
        Json::Str(s) => s.chars().map(String::from).collect(),
        Json::List(l) => l.iter().map(Json::to_str).collect(),
        _ => Vec::new(),
    }
}

fn settings(cfg: &Json) -> Result<Settings> {
    let none = Json::dict();
    let c = match cfg.get("shaders") {
        None => &none,
        Some(c @ Json::Dict(_)) => c,
        Some(Json::Null) => &none,
        Some(other) => return Err(Error::Value(format!("shaders: {}", other.repr()))),
    };
    let get = |k: &str| c.get(k);
    let precision = get("precision").map_or("highp".to_string(), Json::to_str);
    let replace = get("replace").is_some_and(Json::truthy);
    let bundles = match get("bundles") {
        None => Some(".".to_string()),
        Some(v) if v.truthy() => Some(v.to_str()),
        Some(_) => None,
    };
    let bundles = match bundles {
        Some(rx) => Some(
            regex::Regex::new(&rx)
                .map_err(|e| Error::Value(format!("shaders.bundles {rx:?}: {e}")))?,
        ),
        None => None,
    };
    let mut optimize = match get("optimize") {
        None => Optimize::ALL,
        Some(v) => Optimize::from_names(&str_list(v)),
    };
    // (this port's own: the Python has no dead_varyings and ignores the key)
    match get("dead_varyings") {
        None | Some(Json::Null) => {}
        Some(Json::Bool(b)) => optimize.dead_varyings = *b,
        Some(other) => {
            return Err(Error::Value(format!(
                "shaders.dead_varyings: {} (true or false)",
                other.repr()
            )))
        }
    }
    let sources: Vec<String> = match get("from") {
        None => vec!["glcore".into()],
        Some(Json::Str(s)) => s.split(',').map(String::from).collect(),
        Some(v) => str_list(v),
    };
    for s in &sources {
        if !SOURCES.contains(&s.as_str()) {
            return Err(Error::Value(format!(
                "unknown shader source {} (known: {})",
                crate::pyjson::str_repr(s),
                SOURCES.join(", ")
            )));
        }
    }
    if sources.is_empty() {
        return Err(Error::Value("tuple index out of range".into()));
    }
    let glcore4x = get("glcore4x").cloned().unwrap_or(Json::Null);
    if !one_of(
        &glcore4x,
        &[Json::Null, Json::Bool(true), Json::Bool(false)],
    ) {
        return Err(Error::Value(format!(
            "shaders.glcore4x: {} (true or false)",
            glcore4x.repr()
        )));
    }
    let mut programs = std::collections::BTreeMap::new();
    match get("programs") {
        None | Some(Json::Null) => {}
        Some(Json::Dict(d)) => {
            for (k, v) in d {
                match v {
                    Json::Str(t) if t.contains("#ifdef VERTEX") && t.contains("#ifdef FRAGMENT") => {
                        programs.insert(k.clone(), t.clone());
                    }
                    _ => {
                        return Err(Error::Value(format!(
                            "shaders.programs {k:?}: not a program's text (#ifdef VERTEX, #ifdef FRAGMENT)"
                        )))
                    }
                }
            }
        }
        Some(other) => return Err(Error::Value(format!("shaders.programs: {}", other.repr()))),
    }
    let compute = get("compute").cloned().unwrap_or(Json::Bool(true));
    if !one_of(&compute, &[Json::Bool(true), Json::Bool(false)]) {
        return Err(Error::Value(format!(
            "shaders.compute: {} (true or false)",
            compute.repr()
        )));
    }
    // (step.grab_fetch_mode)
    let gf = get("grab_fetch").cloned().unwrap_or(Json::Null);
    let off = [
        Json::Null,
        Json::Bool(false),
        Json::Str("off".into()),
        Json::Str("false".into()),
    ];
    let on = [
        Json::Bool(true),
        Json::Str("on".into()),
        Json::Str("true".into()),
    ];
    let grab_fetch = if one_of(&gf, &off) {
        None
    } else if one_of(&gf, &on) {
        Some(false)
    } else if gf == Json::Str("always".into()) {
        Some(true)
    } else {
        return Err(Error::Value(format!(
            "shaders.grab_fetch: {} (false, true or \"always\")",
            gf.repr()
        )));
    };
    let grab_fetch_names = match get("grab_fetch_names") {
        None | Some(Json::Null) => None,
        Some(Json::Str(s)) if s.is_empty() => None,
        Some(Json::Str(s)) => Some(regex::Regex::new(s).map_err(|e| {
            format!(
                "shaders.grab_fetch_names {}: {e}",
                crate::pyjson::str_repr(s)
            )
        })),
        Some(v) if !v.truthy() => None,
        Some(v) => Some(Err(format!(
            "shaders.grab_fetch_names: {} is not a regular expression",
            v.repr()
        ))),
    };
    Ok(Settings {
        precision,
        replace,
        bundles,
        optimize,
        sources,
        glcore4x: glcore4x.is_null_or_true(),
        programs,
        compute: compute.truthy(),
        grab_fetch,
        grab_fetch_names,
    })
}

impl Json {
    /// glcore4x_for: None or a true value.
    fn is_null_or_true(&self) -> bool {
        matches!(self, Json::Null) || self.truthy()
    }
}

/// Whether a file starts as a UnityFS bundle does.
pub fn is_bundle(path: &Path) -> bool {
    use std::io::Read;
    let mut head = [0u8; 8];
    std::fs::File::open(path)
        .and_then(|mut f| f.read_exact(&mut head))
        .is_ok()
        && &head == b"UnityFS\0"
}

/// `re.match(r'level\d+$', name)`.
pub fn is_level(name: &str) -> bool {
    static RX: std::sync::OnceLock<regex::Regex> = std::sync::OnceLock::new();
    RX.get_or_init(|| regex::Regex::new(r"^level\d+\n?\z").unwrap())
        .is_match(name)
}

/// A file under StreamingAssets that looks like a Unity bundle the steps do not read: UnityPy's
/// other archive signatures (UnityWeb, UnityRaw, UnityArchive), or a UnityFS header past the
/// file's start (a bundle behind bytes of the game's own: an offset or encryption). None for a
/// UnityFS bundle (read) and for anything else.
pub fn odd_bundle(path: &Path) -> Option<&'static str> {
    use std::io::Read;
    let mut head = Vec::new();
    std::fs::File::open(path)
        .ok()?
        .take(4096)
        .read_to_end(&mut head)
        .ok()?;
    if head.starts_with(b"UnityFS\0") {
        return None;
    }
    for (sig, what) in [
        (
            &b"UnityWeb\0"[..],
            "a UnityWeb archive (Unity 5.x's web bundles)",
        ),
        (
            b"UnityRaw\0",
            "a UnityRaw archive (Unity 5.x's uncompressed bundles)",
        ),
        (b"UnityArchive\0", "a UnityArchive"),
    ] {
        if head.starts_with(sig) {
            return Some(what);
        }
    }
    head.windows(8)
        .position(|w| w == b"UnityFS\0")
        .map(|_| "a UnityFS bundle behind other bytes (the game's own offset or encryption)")
}

/// The files under StreamingAssets odd_bundle finds, with what they look like (sorted).
pub fn odd_bundles(job: &Job) -> Vec<(String, &'static str)> {
    let mut out = Vec::new();
    for (rel, names) in job.walk("StreamingAssets") {
        let dir = job.src.join(&rel);
        for n in names {
            if let Some(what) = odd_bundle(&dir.join(&n)) {
                out.push((format!("{rel}/{n}"), what));
            }
        }
    }
    out.sort();
    out
}

/// The summary's warnings for the files a step left as they are: (file, why); and the
/// StreamingAssets files that look like bundles it does not read.
pub fn skipped_warnings(
    step: &str,
    left: &[(String, String)],
    odd: &[(String, &str)],
) -> Vec<String> {
    let mut out = Vec::new();
    if !left.is_empty() {
        out.push(format!(
            "{step}: WARNING: {} bundle(s) left as they are (not converted):",
            left.len()
        ));
        for (rel, why) in left {
            out.push(format!("{step}: WARNING:   {rel}: {why}"));
        }
    }
    if !odd.is_empty() {
        out.push(format!(
            "{step}: WARNING: {} file(s) under StreamingAssets look like Unity bundles this converter does not read:",
            odd.len()
        ));
        for (rel, what) in odd {
            out.push(format!("{step}: WARNING:   {rel}: {what}"));
        }
    }
    out
}

/// A name for a serialized file in the log: the file's own, or with the node's name when the
/// file is a bundle of several.
pub fn label(rel: &str, f: &unityfs::DataFile) -> String {
    if f.file_count() > 1 {
        format!("{rel} ({})", f.sf.name)
    } else {
        rel.to_string()
    }
}

/// The files the step searches (step.shader_files), in its order.
fn shader_files(job: &Job, bundles: Option<&regex::Regex>) -> Vec<String> {
    let mut files = job.list("", |n| {
        n.ends_with(".assets") || n == "globalgamemanagers" || is_level(n)
    });
    files.extend(job.list("Resources", |n| n == "unity_builtin_extra"));
    if let Some(rx) = bundles {
        for (rel, names) in job.walk("StreamingAssets") {
            let dir = job.src.join(&rel);
            let mut found: Vec<String> = names
                .into_iter()
                .filter(|n| {
                    rx.is_match(n)
                        && !n.ends_with(".manifest")
                        && !n.ends_with(".meta")
                        && is_bundle(&dir.join(n))
                })
                .map(|n| format!("{rel}/{n}"))
                .collect();
            found.sort();
            files.extend(found);
        }
    }
    files
}

// ---- a Shader object's tree as shaderx's Shader, and an Edit written back into it

/// A list of integers; a UInt8 array too, which unityfs keeps as bytes (UnityPy reads a
/// vector<UInt8> such as a pass's m_Platforms (2020.1+) as a list).
fn ints(v: &Value, what: &str) -> Result<Vec<i64>> {
    if let Value::Bytes(b) = v {
        return Ok(b.iter().map(|&x| x as i64).collect());
    }
    let bad = || Error::Value(format!("{what}: not a list of integers"));
    v.as_array()
        .ok_or_else(bad)?
        .iter()
        .map(|x| x.as_i64().ok_or_else(bad))
        .collect()
}

fn lengths(v: &Value, what: &str) -> Result<Lengths> {
    let a = v
        .as_array()
        .ok_or_else(|| Error::Value(format!("{what}: not a list")))?;
    if a.first().is_some_and(|x| x.as_array().is_some()) {
        Ok(Lengths::Nested(
            a.iter().map(|x| ints(x, what)).collect::<Result<_>>()?,
        ))
    } else {
        Ok(Lengths::Flat(ints(v, what)?))
    }
}

fn int_list(v: &[i64]) -> Value {
    Value::Array(v.iter().map(|&x| Value::I64(x)).collect())
}

fn lengths_value(l: &Lengths) -> Value {
    match l {
        Lengths::Flat(v) => int_list(v),
        Lengths::Nested(v) => Value::Array(v.iter().map(|x| int_list(x)).collect()),
    }
}

fn sub_program(v: &Value) -> Result<SubProgram> {
    let opt = |k: &str| v.get(k).map(|x| ints(x, k)).transpose();
    Ok(SubProgram {
        blob_index: super::int(v, "m_BlobIndex")? as i64,
        gpu_program_type: super::int(v, "m_GpuProgramType")? as i64,
        keyword_indices: opt("m_KeywordIndices")?,
        global_keyword_indices: opt("m_GlobalKeywordIndices")?,
        local_keyword_indices: opt("m_LocalKeywordIndices")?,
        hardware_tier: v
            .get("m_ShaderHardwareTier")
            .map(|x| {
                x.as_i64()
                    .ok_or_else(|| Error::Value("m_ShaderHardwareTier".into()))
            })
            .transpose()?,
    })
}

fn sub_programs(v: &Value) -> Result<Vec<SubProgram>> {
    v.as_array()
        .ok_or_else(|| Error::Value("m_SubPrograms: not a list".into()))?
        .iter()
        .map(sub_program)
        .collect()
}

/// The fields add_gles3 reads of a Shader's tree.
pub fn shader_of(t: &Value) -> Result<Shader> {
    let form = field(t, "m_ParsedForm")?;
    let mut subs = Vec::new();
    for ss in field(form, "m_SubShaders")?
        .as_array()
        .ok_or_else(|| Error::Value("m_SubShaders: not a list".into()))?
    {
        let mut passes = Vec::new();
        for p in field(ss, "m_Passes")?
            .as_array()
            .ok_or_else(|| Error::Value("m_Passes: not a list".into()))?
        {
            let mut pass = Pass {
                platforms: p
                    .get("m_Platforms")
                    .map(|x| ints(x, "m_Platforms"))
                    .transpose()?,
                ..Default::default()
            };
            for (k, st) in STAGES.iter().enumerate() {
                let Some(prog) = p.get(st) else { continue };
                pass.programs[k] = Some(StageProgram {
                    sub_programs: prog.get("m_SubPrograms").map(sub_programs).transpose()?,
                    player_sub_programs: prog
                        .get("m_PlayerSubPrograms")
                        .map(|t| {
                            t.as_array()
                                .ok_or_else(|| Error::Value("m_PlayerSubPrograms".into()))?
                                .iter()
                                .map(sub_programs)
                                .collect::<Result<Vec<_>>>()
                        })
                        .transpose()?,
                    parameter_blob_indices: prog
                        .get("m_ParameterBlobIndices")
                        .map(|t| {
                            t.as_array()
                                .ok_or_else(|| Error::Value("m_ParameterBlobIndices".into()))?
                                .iter()
                                .map(|x| ints(x, "m_ParameterBlobIndices"))
                                .collect::<Result<Vec<_>>>()
                        })
                        .transpose()?,
                });
            }
            passes.push(pass);
        }
        subs.push(passes);
    }
    Ok(Shader {
        name: String::from_utf8_lossy(&super::text(form, "m_Name")?).into_owned(),
        blob: BlobFields {
            platforms: ints(field(t, "platforms")?, "platforms")?,
            offsets: lengths(field(t, "offsets")?, "offsets")?,
            compressed_lengths: lengths(field(t, "compressedLengths")?, "compressedLengths")?,
            decompressed_lengths: lengths(field(t, "decompressedLengths")?, "decompressedLengths")?,
            compressed_blob: field(t, "compressedBlob")?
                .as_bytes()
                .ok_or_else(|| Error::Value("compressedBlob: not bytes".into()))?
                .to_vec(),
            stage_counts: t
                .get("stageCounts")
                .map(|x| ints(x, "stageCounts"))
                .transpose()?,
        },
        sub_shaders: subs,
    })
}

/// The blob fields written into a Shader's tree (blob.ShaderBlobs.store).
pub fn set_blob(t: &mut Value, b: &shaderx::blob::BlobFields) -> Result<()> {
    t.set("platforms", int_list(&b.platforms))?;
    t.set("offsets", lengths_value(&b.offsets))?;
    t.set("compressedLengths", lengths_value(&b.compressed_lengths))?;
    t.set(
        "decompressedLengths",
        lengths_value(&b.decompressed_lengths),
    )?;
    t.set("compressedBlob", Value::Bytes(b.compressed_blob.clone()))?;
    if let Some(sc) = &b.stage_counts {
        t.set("stageCounts", int_list(sc))?;
    }
    Ok(())
}

/// The tree with an Edit written into it, as add_gles3 leaves the Python's tree: the blob fields,
/// each changed subprogram list (copies of its old subprograms, retyped), passes' m_Platforms.
pub fn apply(t: &mut Value, edit: &Edit) -> Result<()> {
    set_blob(t, &edit.blob)?;
    for le in &edit.lists {
        let pass = pass_mut(t, le.at.sub_shader, le.at.pass)?;
        let prog = field_mut(pass, STAGES[le.at.stage])?;
        let list = match le.at.tier {
            None => field_mut(prog, "m_SubPrograms")?,
            Some(k) => field_mut(prog, "m_PlayerSubPrograms")?
                .as_array_mut()
                .and_then(|a| a.get_mut(k))
                .ok_or_else(|| Error::Value(format!("m_PlayerSubPrograms[{k}]")))?,
        };
        let old = list
            .as_array()
            .ok_or_else(|| Error::Value("subprograms: not a list".into()))?
            .clone();
        let mut new = Vec::with_capacity(le.items.len());
        for it in &le.items {
            let mut sp = old
                .get(it.from)
                .ok_or_else(|| Error::Value(format!("subprogram {}", it.from)))?
                .clone();
            sp.set("m_GpuProgramType", Value::I64(it.gpu_program_type))?;
            new.push(sp);
        }
        *list = Value::Array(new);
        if let (Some(k), Some(pbi)) = (le.at.tier, &le.parameter_blob_indices) {
            let slot = field_mut(prog, "m_ParameterBlobIndices")?
                .as_array_mut()
                .and_then(|a| a.get_mut(k))
                .ok_or_else(|| Error::Value(format!("m_ParameterBlobIndices[{k}]")))?;
            *slot = int_list(pbi);
        }
    }
    for pp in &edit.pass_platforms {
        let pass = pass_mut(t, pp.sub_shader, pp.pass)?;
        pass.set("m_Platforms", int_list(&pp.platforms))?;
    }
    Ok(())
}

/// ShaderRequirements bit `geometry`, and those of `#pragma target 3.0` (what a GLES 3.0 device has).
const REQ_GEOMETRY: i64 = 0x1000;
const REQ_TARGET30: i64 = 227;

/// After a pass's geometry-stage program was replaced: m_ProgramMask without the geometry bit, and
/// the GLES subprograms asking only for what the replacement needs (they are copies of the OpenGL
/// Core ones, whose requirement of a geometry stage makes Unity reject the SubShader: the material
/// is then drawn pink or not at all, with no message).
fn drop_geometry(t: &mut Value) -> Result<()> {
    let subs = field_mut(field_mut(t, "m_ParsedForm")?, "m_SubShaders")?;
    for ss in subs.as_array_mut().into_iter().flatten() {
        for p in field_mut(ss, "m_Passes")?.as_array_mut().into_iter().flatten() {
            if let Some(m) = p.get("m_ProgramMask").and_then(|m| m.as_i64()) {
                p.set("m_ProgramMask", Value::I64(m & !8))?;
            }
            for stage in ["progVertex", "progFragment"] {
                let prog = field_mut(p, stage)?;
                if let Ok(list) = field_mut(prog, "m_SubPrograms") {
                    ask_for_target30(list)?;
                }
                // (2021.2+: a list per hardware tier)
                if let Ok(tiers) = field_mut(prog, "m_PlayerSubPrograms") {
                    for list in tiers.as_array_mut().into_iter().flatten() {
                        ask_for_target30(list)?;
                    }
                }
            }
        }
    }
    Ok(())
}

/// The GLES subprograms of a list that ask for a geometry stage: target 3.0's requirements instead.
fn ask_for_target30(list: &mut Value) -> Result<()> {
    for sp in list.as_array_mut().into_iter().flatten() {
        let gles =
            sp.get("m_GpuProgramType").and_then(|v| v.as_i64()) == Some(shaderx::blob::GPU_GLES3);
        let req = sp.get("m_ShaderRequirements").and_then(|v| v.as_i64());
        if gles && req.is_some_and(|r| r & REQ_GEOMETRY != 0) {
            sp.set("m_ShaderRequirements", Value::I64(REQ_TARGET30))?;
        }
    }
    Ok(())
}

fn pass_mut(t: &mut Value, ss: usize, p: usize) -> Result<&mut Value> {
    let subs = field_mut(field_mut(t, "m_ParsedForm")?, "m_SubShaders")?;
    let passes = field_mut(
        subs.as_array_mut()
            .and_then(|a| a.get_mut(ss))
            .ok_or_else(|| Error::Value(format!("SubShader {ss}")))?,
        "m_Passes",
    )?;
    passes
        .as_array_mut()
        .and_then(|a| a.get_mut(p))
        .ok_or_else(|| Error::Value(format!("pass {p}")))
}

/// Whether a DataFile::open error is the Python's NotOneSerializedFile (a bundle with no or
/// several serialized files, or whose serialized node is not one).
pub fn not_one(path: &Path, e: &unityfs::Error) -> bool {
    match e {
        unityfs::Error::Unsupported(m) => {
            is_bundle(path)
                && (m.contains(": expected one serialized file in the bundle, found ")
                    || m.ends_with(" is not a serialized file"))
        }
        _ => false,
    }
}

pub fn run(job: &mut Job, _args: &Args) -> Result<()> {
    let s = settings(&job.cfg)?;
    let chains = fusedpost::chains_of(&job.cfg)?;
    let fused_names = fusedpost::chain_names(&chains);
    let mut presults: Vec<fusedpost::FpResult> = Vec::new();
    let opts = convert::Options {
        precision: s.precision.clone(),
        replace: s.replace,
        optimize: s.optimize,
        glcore4x: s.glcore4x,
        programs: s.programs.clone(),
    };
    let mut tr = Translations::new();
    let mut results: Vec<convert::Report> = Vec::new();
    let mut gresults: Vec<grabfetch::GfResult> = Vec::new();
    let mut cresults: Vec<compute::ComputeResult> = Vec::new();
    let mut translator: Option<shaderx::dxbc::Translator> = None;
    let mut vk_translator: Option<shaderx::vulkan::Translator> = None;
    let mut changed_files = 0usize;
    // (one scratch folder for the step: a bundle too big for memory is spilled into it, emptied
    // after each file; made only when one is)
    let work = job.work_dir_lazy("shaders")?;
    let mut parent_left = false;
    // (bundles left as they are: the summary's warnings)
    let mut left: Vec<(String, String)> = Vec::new();
    for rel in shader_files(job, s.bundles.as_ref()) {
        if job.is_done("shaders", &rel) {
            continue;
        }
        let path = job.path_in(&rel);
        let o = unityfs::Options {
            spill_dir: Some(work.clone()),
            all_serialized: true,
            ..Default::default()
        };
        let mut f = match job.open(&path, o) {
            Ok(f) => f,
            Err(Error::Unity(e)) if not_one(&path, &e) => {
                job.log(&format!("shaders: {rel}: left as it is ({e})"));
                left.push((rel.clone(), e.to_string()));
                drop_spill(&work);
                job.mark_unchanged("shaders", &rel)?;
                // (the Python removes only its scratch folder here: .pmunity-work stays
                // until the next file's end_work)
                parent_left = true;
                continue;
            }
            Err(e) => {
                let _ = std::fs::create_dir_all(&work);
                return Err(e);
            }
        };
        let mut n = 0usize;
        let mut each = || -> Result<()> {
            // the file's shaders a fused_post chain names: name -> tree (as the steps before left
            // it), and where it is (a bundle's serialized file, path id)
            let mut chain_trees: HashMap<String, Value> = HashMap::new();
            let mut chain_pids: HashMap<String, (usize, i64)> = HashMap::new();
            for k in 0..f.file_count() {
                f.select(k)?;
                let rel = &label(&rel, &f);
                let objs = objects(&f);
                for (pid, class) in &objs {
                    let pid = *pid;
                    if class != "Shader" {
                        continue;
                    }
                    let mut t = f.sf.read_typetree(pid)?;
                    let platforms = ints(field(&t, "platforms")?, "platforms")?;
                    let src = s
                        .sources
                        .iter()
                        .find(|x| platforms.contains(&source_platform(x)))
                        .unwrap_or(&s.sources[0]);
                    let (r, mut changed) = match src.as_str() {
                        "glcore" => {
                            let shader = shader_of(&t)?;
                            let out = convert::add_gles3(&shader, &opts, &mut tr)
                                .map_err(|e| Error::Value(e.to_string()))?;
                            let changed = out.edit.is_some();
                            if let Some(edit) = &out.edit {
                                apply(&mut t, edit)?;
                            }
                            if out.report.replaced > 0 {
                                job.log(&format!(
                                    "shaders: {rel}: {}: {} geometry-stage program(s) replaced by the port's",
                                    out.report.name, out.report.replaced
                                ));
                                drop_geometry(&mut t)?;
                            }
                            (out.report, changed)
                        }
                        "d3d11" => {
                            if translator.is_none() {
                                translator = Some(
                                    shaderx::dxbc::Translator::new(None).map_err(Error::Value)?,
                                );
                            }
                            let unity = String::from_utf8_lossy(&f.sf.unity_version).into_owned();
                            let mut r = d3d11::add_gles3_d3d11(
                                &mut t,
                                translator.as_mut().unwrap(),
                                &s.precision,
                                s.replace,
                                s.optimize,
                                &unity,
                            )?;
                            r.platforms = ints(field(&t, "platforms")?, "platforms")?;
                            let changed = r.status == convert::Status::Converted || r.changed;
                            (r, changed)
                        }
                        "vulkan" => {
                            if vk_translator.is_none() {
                                vk_translator = Some(
                                    shaderx::vulkan::Translator::new(None).map_err(Error::Value)?,
                                );
                            }
                            let unity = String::from_utf8_lossy(&f.sf.unity_version).into_owned();
                            let mut r = vulkan::add_gles3_vulkan(
                                &mut t,
                                vk_translator.as_mut().unwrap(),
                                &s.precision,
                                s.replace,
                                &unity,
                            )?;
                            r.platforms = ints(field(&t, "platforms")?, "platforms")?;
                            let changed = r.status == convert::Status::Converted || r.changed;
                            (r, changed)
                        }
                        _ => {
                            let unity = String::from_utf8_lossy(&f.sf.unity_version).into_owned();
                            let mut r =
                                metal::add_gles3_metal(&mut t, &s.precision, s.replace, &unity)?;
                            r.platforms = ints(field(&t, "platforms")?, "platforms")?;
                            let changed = r.status == convert::Status::Converted || r.changed;
                            (r, changed)
                        }
                    };
                    if let Some(always) = s.grab_fetch {
                        let names = match &s.grab_fetch_names {
                            None => None,
                            Some(Ok(rx)) => Some(rx),
                            Some(Err(m)) => return Err(Error::Value(m.clone())),
                        };
                        let g = grabfetch::apply(&mut t, always, names)?;
                        changed |= g.changed();
                        if g.status != "unchanged" {
                            job.log(&format!("shaders: {rel}: grab_fetch: {g}"));
                        }
                        gresults.push(g);
                    }
                    if changed {
                        f.sf.save_typetree(pid, &t)?;
                        n += 1;
                    }
                    if !fused_names.is_empty() {
                        let name = String::from_utf8_lossy(&super::text(
                            field(&t, "m_ParsedForm")?,
                            "m_Name",
                        )?)
                        .into_owned();
                        if fused_names.contains(&name) {
                            chain_pids.insert(name.clone(), (k, pid));
                            chain_trees.insert(name, t.clone());
                        }
                    }
                    if r.status == convert::Status::Skipped || !r.failed.is_empty() {
                        job.log(&format!("shaders: {rel}: {r}"));
                    }
                    if r.guessed_layout {
                        job.log(&format!(
                        "shaders: {rel}: {}: program layout of an unverified Unity version (guessed, checked by round trip)",
                        r.name
                    ));
                    }
                    results.push(r);
                }
                if s.compute {
                    let unity = String::from_utf8_lossy(&f.sf.unity_version).into_owned();
                    for (pid, class) in &objs {
                        if class != "ComputeShader" {
                            continue;
                        }
                        let mut t = f.sf.read_typetree(*pid)?;
                        let mut r = compute::add_gles3(
                            &mut t,
                            &unity,
                            &s.precision,
                            s.replace,
                            s.optimize,
                        )?;
                        // a macOS build's kernels: Metal only (pmu's own, 2026-11-09)
                        if r.why.starts_with("no OpenGL Core")
                            && s.sources.iter().any(|x| x == "metal")
                        {
                            let rm = compute::add_gles3_metal(&mut t, &unity)?;
                            if rm.from_metal {
                                r = rm;
                            }
                        }
                        if r.status == "converted" {
                            f.sf.save_typetree(*pid, &t)?;
                            n += 1;
                        }
                        if r.status == "skipped" || !r.failed.is_empty() {
                            job.log(&format!("shaders: {rel}: compute shader {r}"));
                        }
                        cresults.push(r);
                    }
                }
            }
            for chain in &chains {
                // a chain is fused in the file of its last shader (the one the fused pass is appended to)
                let last = &chain.items.last().unwrap().0;
                if !chain_trees.contains_key(last) {
                    continue;
                }
                let (k, pid) = chain_pids[last];
                f.select(k)?;
                let rel = &label(&rel, &f);
                let unity = String::from_utf8_lossy(&f.sf.unity_version).into_owned();
                let fr = fusedpost::apply(&mut chain_trees, chain, &unity)?;
                job.log(&format!("shaders: {rel}: fused_post: {fr}"));
                if fr.changed() {
                    f.sf.save_typetree(pid, &chain_trees[last])?;
                    n += 1;
                }
                presults.push(fr);
            }
            Ok(())
        };
        if let Err(e) = each() {
            // (the Python's scratch folder for the file is there when a step stops in it)
            let _ = std::fs::create_dir_all(&work);
            return Err(e);
        }
        parent_left = false;
        if n > 0 {
            job.write_deferred("shaders", &rel, |tmp| Ok(f.write_to(tmp, false)?))
                .inspect_err(|_| {
                    let _ = std::fs::create_dir_all(&work);
                })?;
            changed_files += 1;
            drop(f);
            drop_spill(&work);
        } else {
            drop(f);
            drop_spill(&work);
            job.mark_unchanged("shaders", &rel)?;
        }
    }
    job.commit_deferred()?;
    job.end_work(&work);
    if parent_left {
        if let Some(p) = work.parent() {
            std::fs::create_dir_all(p)?;
        }
    }
    let sources: Vec<&str> = s.sources.iter().map(String::as_str).collect();
    if let Some(err) = shaderx::step::nothing_to_translate(&results, &sources) {
        return Err(Error::Exit(err));
    }
    for line in shaderx::step::summary(&results, changed_files, &s.precision) {
        job.log(&line);
    }
    if !cresults.is_empty() {
        job.log(&compute::summary(&cresults));
        let most = cresults.iter().map(|r| r.split_max).max().unwrap_or(0);
        let old = job
            .state
            .get(compute::JOURNAL_GROUP)
            .and_then(Json::as_int)
            .unwrap_or(0)
            .max(0) as u64;
        if most > old {
            job.state
                .set(compute::JOURNAL_GROUP, Json::Int(most as i128));
            job.save_state()?;
        }
    }
    if let Some(line) = metal::summary(&results) {
        job.log(&line);
    }
    if let Some(line) = vulkan::summary(&results) {
        job.log(&line);
    }
    if let Some(always) = s.grab_fetch {
        job.log(&grabfetch::summary(&gresults, always));
    }
    if !chains.is_empty() {
        job.log(&fusedpost::summary(&chains, &presults));
    }
    if let Some(line) = shaderx::step::d3d11_summary(&results) {
        job.log(&line);
    }
    let odd = if s.bundles.is_some() {
        odd_bundles(job)
    } else {
        Vec::new()
    };
    for line in skipped_warnings("shaders", &left, &odd) {
        job.log(&line);
    }
    if let Some(mut t) = translator {
        t.close();
    }
    if let Some(mut t) = vk_translator {
        t.close();
    }
    Ok(())
}

// ---- shaders-export: the GLES3 programs as files, for compile checks on the device

/// Unity 2019+ programs define their uniform and block layout qualifiers through a macro the
/// player switches off where the GLSL version lacks them (libunity looks for this line); GLSL ES
/// 3.00 has no `layout(location)` on uniforms nor `layout(binding)` on blocks.
const UNIFORM_LOCATION: &str = "#define UNITY_SUPPORTS_UNIFORM_LOCATION 1\n";

/// One stage's source as the player hands it to a GLES 3.0 driver (for compile checks).
pub fn as_driver_sees(src: &str) -> String {
    if src.trim_start().starts_with("#version 300 es") && src.contains(UNIFORM_LOCATION) {
        src.replace(UNIFORM_LOCATION, "#define UNITY_SUPPORTS_UNIFORM_LOCATION 0\n")
    } else {
        src.to_string()
    }
}

/// export.export (`pmu-dev shaders-export`): <out>/<nnnn>.vert and <nnnn>.frag (each the source
/// Unity hands the driver for that stage; identical programs once), <nnnn>.comp for each GLES3 compute
/// kernel (ComputeShader assets) and <out>/index.tsv: number, shader, file, blob index (kernels: the
/// kernel's name), keywords. The runtime's tools/shadercheck compiles and links every pair and kernel
/// with the device's own driver. Returns the number of programs.
pub fn export(job: &Job, out_dir: &Path, bundles: &str) -> Result<usize> {
    std::fs::create_dir_all(out_dir).map_err(|e| Error::Value(format!("{}: {e}", out_dir.display())))?;
    let rx = regex::Regex::new(bundles).map_err(|e| Error::Value(format!("--bundles: {e}")))?;
    let mut seen: HashMap<String, usize> = HashMap::new();
    let mut rows: Vec<String> = Vec::new();
    let write = |p: std::path::PathBuf, t: &str| std::fs::write(&p, t).map_err(|e| Error::Value(format!("{}: {e}", p.display())));
    for rel in shader_files(job, Some(&rx)) {
        let path = job.path_in(&rel);
        let o = unityfs::Options { all_serialized: true, ..Default::default() };
        let mut f = match job.open(&path, o) {
            Ok(f) => f,
            Err(Error::Unity(e)) if not_one(&path, &e) => {
                job.log(&format!("shaders-export: {rel}: no serialized file: left out"));
                continue;
            }
            Err(e) => return Err(e),
        };
        for k in 0..f.file_count() {
            f.select(k)?;
            for (pid, class) in objects(&f) {
                if class == "Shader" {
                    let t = f.sf.read_typetree(pid)?;
                    let platforms = ints(field(&t, "platforms")?, "platforms")?;
                    if !platforms.contains(&shaderx::blob::PLATFORM_GLES3PLUS) {
                        continue;
                    }
                    let shader = shader_of(&t)?;
                    let blobs = shaderx::blob::ShaderBlobs::read(&shader.blob).map_err(|e| Error::Value(e.to_string()))?;
                    let entries = shaderx::tree::platform_entries(&t, shaderx::blob::PLATFORM_GLES3PLUS, &blobs).map_err(Error::Value)?;
                    let name = String::from_utf8_lossy(&super::text(field(&t, "m_ParsedForm")?, "m_Name")?).into_owned();
                    for (i, code) in convert::gles3_programs(&shader).map_err(|e| Error::Value(e.to_string()))? {
                        if seen.contains_key(&code) {
                            continue;
                        }
                        let n = seen.len();
                        seen.insert(code.clone(), n);
                        let mut stages: Vec<(String, String)> = Vec::new();
                        for (stage, a, b) in shaderx::glsl::stage_blocks(&code) {
                            let src = code[a..b].to_string();
                            match stages.iter_mut().find(|s| s.0 == stage) {
                                Some(s) => s.1 = src,
                                None => stages.push((stage, src)),
                            }
                        }
                        for (stage, src) in stages {
                            let ext = match stage.as_str() {
                                "VERTEX" => "vert".to_string(),
                                "FRAGMENT" => "frag".to_string(),
                                s => s.to_lowercase(),
                            };
                            write(out_dir.join(format!("{n:04}.{ext}")), &as_driver_sees(&src))?;
                        }
                        let kw = match entries.get(i as usize) {
                            Some(Some(shaderx::blob::Slot::Program(e))) => e.keywords.join(" "),
                            _ => String::new(),
                        };
                        rows.push(format!("{n:04}\t{name}\t{rel}\t{i}\t{kw}"));
                    }
                } else if class == "ComputeShader" {
                    let t = f.sf.read_typetree(pid)?;
                    let name = t.get("m_Name").and_then(Value::as_bytes).map(|b| String::from_utf8_lossy(b).into_owned()).unwrap_or_default();
                    for v in t.get("variants").and_then(Value::as_array).map(|v| v.as_slice()).unwrap_or(&[]) {
                        if compute::int_of(v, "targetRenderer")? != compute::RENDERER_GLES3 {
                            continue;
                        }
                        for kern in v.get("kernels").and_then(Value::as_array).map(|v| v.as_slice()).unwrap_or(&[]) {
                            for kv in compute::kernel_variants(kern)? {
                                let raw = kv.get("code").and_then(Value::as_bytes).unwrap_or(&[]);
                                let end = raw.iter().rposition(|&c| c != 0).map_or(0, |p| p + 1);
                                let code = String::from_utf8_lossy(&raw[..end]).into_owned();
                                if seen.contains_key(&code) {
                                    continue;
                                }
                                let n = seen.len();
                                seen.insert(code.clone(), n);
                                write(out_dir.join(format!("{n:04}.comp")), &code)?;
                                let words = |key: &str| -> Option<Vec<String>> {
                                    let a = kern.get(key)?.as_array()?;
                                    (!a.is_empty()).then(|| {
                                        a.iter()
                                            .map(|x| x.as_bytes().map(|b| String::from_utf8_lossy(b).into_owned()).unwrap_or_else(|| format!("{x:?}")))
                                            .collect()
                                    })
                                };
                                let kw = words("globalKeywords").or_else(|| words("keywords")).unwrap_or_default();
                                let kname = kern.get("name").and_then(Value::as_bytes).map(|b| String::from_utf8_lossy(b).into_owned()).unwrap_or_default();
                                rows.push(format!("{n:04}\t{name}\t{rel}\tkernel {kname}\t{}", kw.join(" ")));
                            }
                        }
                    }
                }
            }
        }
    }
    write(out_dir.join("index.tsv"), &(rows.join("\n") + "\n"))?;
    job.log(&format!("shaders-export: {} distinct GLES3 programs in {}", rows.len(), out_dir.display()));
    Ok(rows.len())
}

// ---- the regression run's digests (pmu-dev regress): what the shaders step adds, as bytes to hash

/// A Shader's GLES3 platform blob entries (each program's code and keywords, parameter and raw
/// entries' bytes, in blob order), or None when it has no GLES3 platform.
pub fn gles3_entries_digest(t: &Value) -> Option<Vec<u8>> {
    let platforms = ints(field(t, "platforms").ok()?, "platforms").ok()?;
    if !platforms.contains(&shaderx::blob::PLATFORM_GLES3PLUS) {
        return None;
    }
    let shader = shader_of(t).ok()?;
    let blobs = shaderx::blob::ShaderBlobs::read(&shader.blob).ok()?;
    let entries = shaderx::tree::platform_entries(t, shaderx::blob::PLATFORM_GLES3PLUS, &blobs).ok()?;
    let mut out = Vec::new();
    for (i, e) in entries.iter().enumerate() {
        out.extend(format!("{i}:").as_bytes());
        match e {
            None => out.extend(b"-"),
            Some(shaderx::blob::Slot::Program(p)) => {
                out.extend(&p.code);
                out.push(0);
                out.extend(p.keywords.join(" ").as_bytes());
            }
            Some(shaderx::blob::Slot::Params { data, .. }) => out.extend(data),
            Some(shaderx::blob::Slot::Raw(b)) => out.extend(b),
        }
        out.push(b'\n');
    }
    Some(out)
}

/// A ComputeShader's GLES3 variants (each kernel's name and its code), or None when it has none.
pub fn gles3_kernels_digest(t: &Value) -> Option<Vec<u8>> {
    let mut out = Vec::new();
    let mut any = false;
    for v in t.get("variants").and_then(Value::as_array).map(|v| v.as_slice()).unwrap_or(&[]) {
        if compute::int_of(v, "targetRenderer").ok()? != compute::RENDERER_GLES3 {
            continue;
        }
        any = true;
        for k in v.get("kernels").and_then(Value::as_array).map(|v| v.as_slice()).unwrap_or(&[]) {
            out.extend(k.get("name").and_then(Value::as_bytes).unwrap_or(&[]));
            out.push(0);
            for kv in compute::kernel_variants(k).ok()? {
                out.extend(kv.get("code").and_then(Value::as_bytes).unwrap_or(&[]));
                out.push(0);
            }
            out.push(b'\n');
        }
    }
    any.then_some(out)
}
