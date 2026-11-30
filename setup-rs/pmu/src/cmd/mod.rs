//! One module a command; each `run(args) -> ExitCode` takes the arguments after the command's name.
use std::process::ExitCode;

mod android_data;
mod arch_check;
mod apk;
mod apk_asmpatch;
mod argp;
mod contribute;
mod convert;
mod devtest;
mod diagnose;
mod il2cpp;
mod jitwarm_seed;
mod jnitrace;
mod lazy;
mod macpkg;
mod patch_obb;
mod player;
mod port;
mod port_auto;
mod route;
mod slim_donor;
mod unpack;
mod version;
mod video;
mod winbcl;
mod wwise;
mod fmod;
mod zip_extract;

/// The commands this binary has, as the setup scripts name them.
pub const NAMES: &[&str] = &[
    "macpkg",
    "zip-extract",
    "player",
    "patch-obb",
    "convert",
    "journal-files",
    "android-data",
    "version",
    "unpack",
    "winbcl",
    "route",
    "apk",
    "il2cpp",
    "wwise",
    "fmod",
    "video",
    "apk-asmpatch",
    "lazy",
    "jnitrace",
    "jitwarm-seed",
    "arch-check",
    "port",
    "slim-donor",
    "diagnose",
    "contribute",
    "test",
];

/// Runs a command, or None when it is not ported yet.
pub fn run(name: &str, args: &[String]) -> Option<ExitCode> {
    match name {
        "macpkg" => Some(macpkg::run(args)),
        "zip-extract" => Some(zip_extract::run(args)),
        "player" => Some(player::run(args)),
        "patch-obb" => Some(patch_obb::run(args)),
        "convert" => Some(convert::run(args)),
        "journal-files" => Some(convert::journal_files(args)),
        "android-data" => Some(android_data::run(args)),
        "version" => Some(version::run(args)),
        "unpack" => Some(unpack::run(args)),
        "winbcl" => Some(winbcl::run(args)),
        "route" => Some(route::run(args)),
        "apk" => Some(apk::run(args)),
        "il2cpp" => Some(il2cpp::run(args)),
        "wwise" => Some(wwise::run(args)),
        "fmod" => Some(fmod::run(args)),
        "video" => Some(video::run(args)),
        "apk-asmpatch" => Some(apk_asmpatch::run(args)),
        "lazy" => Some(lazy::run(args)),
        "jnitrace" => Some(jnitrace::run(args)),
        "jitwarm-seed" => Some(jitwarm_seed::run(args)),
        "arch-check" => Some(arch_check::run(args)),
        "port" => Some(port::run(args)),
        "slim-donor" => Some(slim_donor::run(args)),
        "diagnose" => Some(diagnose::run(args)),
        "contribute" => Some(contribute::run(args)),
        "test" => Some(devtest::run(args)),
        _ => None,
    }
}

/// A pkgzip command's end as the Python's: its message on stderr and its exit status (1, or 3 for
/// an incomplete installer or copy).
fn status(cmd: &str, r: pkgzip::Result<()>) -> ExitCode {
    match r {
        Ok(()) => ExitCode::SUCCESS,
        Err(e @ pkgzip::Error::Fail(_)) => {
            eprintln!("pmu {cmd}: error: {e}");
            ExitCode::from(e.status())
        }
        Err(e) => {
            eprintln!("{e}");
            ExitCode::from(e.status())
        }
    }
}
