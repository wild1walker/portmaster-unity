//! The time of each ASTC guide tier (guide::TIERS) over the same blocks: every level in a PMU_CPU_DUMP folder
//! (`*.src.rgba`, the encoder's input) encoded at each tier, timed; with the guide's tier shares this says which
//! tiers astc-encoder's time is in (setup-speed.md, "ASTC guides for every port").
//!
//!   tiercost <dump dir> <block w> <block h> [threads]
use std::time::Instant;
use texcodec::astc::Context;
use texcodec::guide::TIERS;

fn main() {
    let a: Vec<String> = std::env::args().collect();
    let dir = std::path::Path::new(&a[1]);
    let block: (u32, u32) = (a[2].parse().unwrap(), a[3].parse().unwrap());
    let threads: usize = a.get(4).map_or(4, |t| t.parse().unwrap());
    let mut imgs = Vec::new();
    for e in std::fs::read_dir(dir).unwrap().flatten() {
        let n = e.file_name().to_string_lossy().to_string();
        if let Some(stem) = n.strip_suffix(".src.rgba") {
            let dims = stem.rsplit_once("__").unwrap().1;
            let (w, h) = dims.split_once('x').unwrap();
            let (w, h): (usize, usize) = (w.parse().unwrap(), h.parse().unwrap());
            if w >= block.0 as usize && h >= block.1 as usize {
                imgs.push((std::fs::read(e.path()).unwrap(), w, h));
            }
        }
    }
    let blocks: usize = imgs.iter().map(|(_, w, h)| w.div_ceil(block.0 as usize) * h.div_ceil(block.1 as usize)).sum();
    println!("{} levels, {} blocks", imgs.len(), blocks);
    for (i, (preset, lim)) in TIERS.iter().enumerate() {
        let q = texcodec::astc::preset(preset).unwrap();
        let mut ctx = Context::new(block, q, *lim, &[], threads).unwrap();
        let t = Instant::now();
        for (px, w, h) in &imgs {
            ctx.compress(px, *w, *h, block).unwrap();
        }
        let s = t.elapsed().as_secs_f64();
        println!("tier {i} {preset} partitions {:?} index2 {:?}: {:.2} s, {:.2} us a block", lim.partitions, lim.index2, s, 1e6 * s / blocks as f64);
    }
}
