//! vshader <unity_builtin_extra> <out> [bt709]: the file's Hidden/VideoDecodeAndroid (an earlier setup's)
//! made again from this version's video_decode_android.shader, the rest as it is: for trying a shader
//! change on an installed port (put the file back into its APK by hand).
use std::sync::Arc;
use unityfs::serialized::SerializedFile;
use unityfs::source::{FileSource, SharedSource};

pub fn run(args: &[String]) -> Result<(), String> {
    let (src, out) = match args {
        [a, b, ..] => (a, b),
        _ => return Err("usage: vshader <unity_builtin_extra> <out> [bt709]".into()),
    };
    let bt709 = args.get(2).map(|s| s == "bt709").unwrap_or(false);
    let db = Arc::new(unityfs::tpk::ClassDb::default_db().map_err(|e| e.to_string())?);
    let file: SharedSource = Arc::new(FileSource::open(src).map_err(|e| format!("{src}: {e}"))?);
    let mut sf = SerializedFile::open("unity_builtin_extra", file, Some(db), None).map_err(|e| e.to_string())?;
    let pid = androiddata::video::rebuild_in_builtin_extra(&mut sf, bt709)
        .map_err(|e| format!("{e:?}"))?
        .ok_or("no Hidden/VideoDecodeAndroid and Hidden/VideoDecode in it")?;
    let bytes = sf.save().map_err(|e| e.to_string())?;
    std::fs::write(out, &bytes).map_err(|e| format!("{out}: {e}"))?;
    println!("{out}: Hidden/VideoDecodeAndroid (path id {pid}) rebuilt ({}), {} bytes", if bt709 { "BT.709" } else { "BT.601" }, bytes.len());
    Ok(())
}
