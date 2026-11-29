//! Candidate ASTC guide tiers measured on the blocks a guide is for: the "hard" blocks of every level in a PMU_CPU_DUMP
//! folder (those fastest one-partition leaves above the guided pass's bound, 64 a 16 texels) encoded at each candidate
//! (astcenc quality:partition limit:2-partition index limit, `-` for none), timed, decoded, each block's squared error
//! kept; then, for tier sets given as lists of candidate numbers (cheapest first, the last the target), each block gets
//! the first tier at most as far from the pixels as the target's, as the guide recorder chooses: the time those blocks
//! take and the error.
//!
//!   tiersim <dump dir> <bw> <bh> <threads> <cand>... -- <set name>=<i,j,...>...
use std::time::Instant;
use texcodec::astc::{gather, Context};
use texcodec::guide::{decode_astc, Limits};

fn main() {
    let a: Vec<String> = std::env::args().collect();
    let dir = std::path::Path::new(&a[1]);
    let (bw, bh): (usize, usize) = (a[2].parse().unwrap(), a[3].parse().unwrap());
    let threads: usize = a[4].parse().unwrap();
    let sep = a.iter().position(|s| s == "--").unwrap();
    let cands: Vec<(f32, Limits)> = a[5..sep].iter().map(|c| {
        let p: Vec<&str> = c.split(':').collect();
        let o = |s: &str| if s == "-" { None } else { Some(s.parse().unwrap()) };
        (p[0].parse().unwrap(), Limits { partitions: o(p[1]), index2: o(p[2]) })
    }).collect();
    let sets: Vec<(String, Vec<usize>)> = a[sep + 1..].iter().map(|s| {
        let (n, l) = s.split_once('=').unwrap();
        (n.to_string(), l.split(',').map(|i| i.parse().unwrap()).collect())
    }).collect();
    // every block of every level, then the hard ones (fastest/1p over the bound)
    let mut sub_all: Vec<u8> = Vec::new();
    let cols = 256usize;
    let mut levels = Vec::new();
    for e in std::fs::read_dir(dir).unwrap().flatten() {
        let n = e.file_name().to_string_lossy().to_string();
        if let Some(stem) = n.strip_suffix(".src.rgba") {
            let (w, h) = stem.rsplit_once("__").unwrap().1.split_once('x').unwrap();
            let (w, h): (usize, usize) = (w.parse().unwrap(), h.parse().unwrap());
            if w >= bw && h >= bh { levels.push((std::fs::read(e.path()).unwrap(), w, h)); }
        }
    }
    let err = |enc: &[u8], sub: &[u8], n: usize, iw: usize, ih: usize| -> Vec<i64> {
        let dec = decode_astc(enc, iw, ih, bw, bh).unwrap();
        (0..n).map(|k| {
            let (ox, oy) = ((k % cols) * bw, (k / cols) * bh);
            let mut s = 0i64;
            for y in oy..oy + bh { for x in ox..ox + bw { let p = 4 * (y * iw + x);
                for (dc, sc) in [(2, 0), (1, 1), (0, 2), (3, 3)] { let d = dec[p + dc] as i64 - sub[p + sc] as i64; s += d * d; } } }
            s
        }).collect()
    };
    let bound = 64 * (bw * bh) as i64 / 16;
    let mut c0 = Context::new((bw as u32, bh as u32), 0.0, Limits { partitions: Some(1), index2: None }, &[], threads).unwrap();
    let mut nhard = 0usize;
    for (px, w, h) in &levels {
        let (bx, by) = (w.div_ceil(bw), h.div_ceil(bh));
        let rest: Vec<u8> = (0..(bx * by) as u32).flat_map(|b| b.to_le_bytes()).collect();
        let n = bx * by; let c = n.min(cols);
        let sub = gather(px, *w, *h, bw, bh, &rest, c);
        let (iw, ih) = (c * bw, n.div_ceil(c) * bh);
        let enc = c0.compress(&sub, iw, ih, (bw as u32, bh as u32)).unwrap();
        // (the error with this level's own column count)
        let dec = decode_astc(&enc, iw, ih, bw, bh).unwrap();
        for k in 0..n {
            let (ox, oy) = ((k % c) * bw, (k / c) * bh);
            let mut s = 0i64; let mut one = true; let first = [sub[4*(oy*iw+ox)], sub[4*(oy*iw+ox)+1], sub[4*(oy*iw+ox)+2], sub[4*(oy*iw+ox)+3]];
            for y in oy..oy + bh { for x in ox..ox + bw { let p = 4 * (y * iw + x);
                if sub[p..p+4] != first { one = false; }
                for (dc, sc) in [(2, 0), (1, 1), (0, 2), (3, 3)] { let d = dec[p + dc] as i64 - sub[p + sc] as i64; s += d * d; } } }
            if !one && s > bound {
                let b = (k as u32).to_le_bytes();
                let blk = gather(px, *w, *h, bw, bh, &b, 1);
                sub_all.extend_from_slice(&blk); // one block's texels, bw x bh rows
                nhard += 1;
            }
        }
    }
    // the hard blocks as one image of `cols` blocks across
    let n = nhard; let rows = n.div_ceil(cols); let (iw, ih) = (cols * bw, rows * bh);
    let mut img = vec![0u8; iw * ih * 4];
    for k in 0..rows * cols {
        let i = if k < n { k } else { 0 };
        let blk = &sub_all[i * bw * bh * 4..(i + 1) * bw * bh * 4];
        let (ox, oy) = ((k % cols) * bw, (k / cols) * bh);
        for j in 0..bh { let d = 4 * ((oy + j) * iw + ox); img[d..d + 4 * bw].copy_from_slice(&blk[4 * j * bw..4 * (j + 1) * bw]); }
    }
    println!("{} levels, {} hard blocks", levels.len(), n);
    let mut errs = Vec::new(); let mut secs = Vec::new();
    for (i, (q, l)) in cands.iter().enumerate() {
        let mut ctx = Context::new((bw as u32, bh as u32), *q, *l, &[], threads).unwrap();
        let t = Instant::now();
        let enc = ctx.compress(&img, iw, ih, (bw as u32, bh as u32)).unwrap();
        let s = t.elapsed().as_secs_f64();
        let e = err(&enc, &img, n, iw, ih);
        let tot: i64 = e.iter().sum();
        println!("cand {i} q{q} {:?} {:?}: {:.2} s ({:.1} us a block), sse {}", l.partitions, l.index2, s, 1e6 * s / n as f64, tot);
        errs.push(e); secs.push(s / n as f64);
    }
    for (name, set) in &sets {
        let tgt = *set.last().unwrap();
        let (mut t, mut sse) = (0.0, 0i64);
        let mut picks = vec![0usize; set.len()];
        for k in 0..n {
            let j = set.iter().position(|&c| c == tgt || errs[c][k] <= errs[tgt][k]).unwrap();
            picks[j] += 1; t += secs[set[j]]; sse += errs[set[j]][k];
        }
        println!("set {name}: {:.2} s, sse {} (target alone {:.2} s, sse {}); picks {:?}", t, sse, secs[tgt] * n as f64, errs[tgt].iter().sum::<i64>(), picks);
    }
}
