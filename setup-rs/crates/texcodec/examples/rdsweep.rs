//! Rate and distortion of (scale, ASTC block) settings for each texture, measured where the player
//! sees it: on the screen. A measurement for docs/quality.md ("Scale and block at equal memory"), not
//! part of the setup.
//!
//!   rdsweep <dir of full-size PMU_CPU_DUMP sources> <out.tsv> <quality> <view[,view...]> <scale:block>...
//!
//! <dir>: `<key>__<w>x<h>.src.rgba` (RGBA8) as `PMU_CPU_DUMP` writes them from a textures run at scale 1
//! (the textures as the game ships them, decoded); `<dir>/skip.txt` (optional): keys to leave out (text
//! atlases: they keep their own setting). <view>: screen pixels per source texel (a 2D game drawn for
//! 1080 lines on a 480-line screen: 0.444; Hollow Knight's 360-line world: 0.333). For each texture and
//! setting: the source scaled to the setting's size as the textures step scales (Pillow's Lanczos on
//! premultiplied alpha, `choose()`'s keep_max 64 / min_side 16), encoded as the step encodes (guided,
//! <quality>), decoded, then brought to the screen's size (Lanczos down, bilinear up as the GPU
//! magnifies) and compared with the source brought to the screen's size the same way, both over grey
//! (what a sprite shows over a background). Per row: bytes of the first level, screen SSE (RGB),
//! screen SSIM (luma, 8x8 windows a step of 4), the worst 8x8 screen tile's PSNR and the texel PSNR at
//! the setting's own size. RD_NOMIPS=1: textures without mipmaps, minified by bilinear sampling on the
//! screen (the reference stays the source scaled with Lanczos). RD_DUMP=<dir>: the screen pictures, side by
//! side (source, then each setting), one PPM per texture and view.
use std::io::Write;
use texcodec::astc::Encoder;
use texcodec::image::{downscale, Rgba};
use texcodec::texture::Settings;

fn bilinear(img: &Rgba, w: usize, h: usize) -> Rgba {
    // premultiplied, texel centres (GL_LINEAR, clamp to edge)
    let mut pm = img.clone();
    pm.premultiply();
    let mut out = Rgba::new(w, h);
    let (sw, sh) = (img.width as f64 / w as f64, img.height as f64 / h as f64);
    for y in 0..h {
        let fy = ((y as f64 + 0.5) * sh - 0.5).max(0.0);
        let y0 = (fy as usize).min(img.height - 1);
        let y1 = (y0 + 1).min(img.height - 1);
        let ty = fy - y0 as f64;
        for x in 0..w {
            let fx = ((x as f64 + 0.5) * sw - 0.5).max(0.0);
            let x0 = (fx as usize).min(img.width - 1);
            let x1 = (x0 + 1).min(img.width - 1);
            let tx = fx - x0 as f64;
            for c in 0..4 {
                let p = |xx: usize, yy: usize| pm.px[4 * (yy * img.width + xx) + c] as f64;
                let v = (p(x0, y0) * (1.0 - tx) + p(x1, y0) * tx) * (1.0 - ty)
                    + (p(x0, y1) * (1.0 - tx) + p(x1, y1) * tx) * ty;
                out.px[4 * (y * w + x) + c] = v.round().clamp(0.0, 255.0) as u8;
            }
        }
    }
    out.unpremultiply();
    out
}

fn to_screen(img: Rgba, w: usize, h: usize) -> Rgba {
    // RD_NOMIPS=1: a texture without mipmaps (textures.mips = "drop") is minified by bilinear sampling too
    let nomips = std::env::var_os("RD_NOMIPS").is_some();
    if img.width >= w && img.height >= h && !nomips {
        downscale(img, w, h).unwrap()
    } else {
        bilinear(&img, w, h)
    }
}

/// RGB over grey 128 (f64 per channel) and luma.
fn over_grey(img: &Rgba) -> (Vec<[f64; 3]>, Vec<f64>) {
    let mut rgb = Vec::with_capacity(img.width * img.height);
    let mut y = Vec::with_capacity(img.width * img.height);
    for p in img.px.chunks_exact(4) {
        let a = p[3] as f64 / 255.0;
        let c = [0, 1, 2].map(|i| p[i] as f64 * a + 128.0 * (1.0 - a));
        y.push(0.299 * c[0] + 0.587 * c[1] + 0.114 * c[2]);
        rgb.push(c);
    }
    (rgb, y)
}

fn ssim(a: &[f64], b: &[f64], w: usize, h: usize) -> f64 {
    let (c1, c2) = ((0.01f64 * 255.0).powi(2), (0.03f64 * 255.0).powi(2));
    let (win, step) = (8usize.min(w), 4usize);
    let winh = 8usize.min(h);
    let (mut sum, mut n) = (0.0, 0usize);
    let mut y = 0;
    while y + winh <= h {
        let mut x = 0;
        while x + win <= w {
            let (mut ma, mut mb, mut va, mut vb, mut cv) = (0.0, 0.0, 0.0, 0.0, 0.0);
            let k = (win * winh) as f64;
            for j in y..y + winh {
                for i in x..x + win {
                    ma += a[j * w + i];
                    mb += b[j * w + i];
                }
            }
            ma /= k;
            mb /= k;
            for j in y..y + winh {
                for i in x..x + win {
                    let (da, db) = (a[j * w + i] - ma, b[j * w + i] - mb);
                    va += da * da;
                    vb += db * db;
                    cv += da * db;
                }
            }
            va /= k - 1.0;
            vb /= k - 1.0;
            cv /= k - 1.0;
            sum += ((2.0 * ma * mb + c1) * (2.0 * cv + c2)) / ((ma * ma + mb * mb + c1) * (va + vb + c2));
            n += 1;
            x += step;
        }
        y += step;
    }
    if n == 0 { 1.0 } else { sum / n as f64 }
}

fn psnr(sse: f64, n: usize) -> f64 {
    if sse <= 0.0 { 99.0 } else { 10.0 * (255.0f64 * 255.0 * n as f64 / sse).log10() }
}

fn main() {
    let a: Vec<String> = std::env::args().collect();
    if a.len() < 6 {
        eprintln!("usage: rdsweep <dir> <out.tsv> <quality> <view[,view...]> <scale:block>...");
        std::process::exit(2);
    }
    let dir = std::path::Path::new(&a[1]);
    let quality = &a[3];
    let views: Vec<f64> = a[4].split(',').map(|v| v.parse().unwrap()).collect();
    let cands: Vec<(f64, u32)> = a[5..]
        .iter()
        .map(|c| {
            let (s, b) = c.split_once(':').unwrap();
            (s.parse().unwrap(), b.parse().unwrap())
        })
        .collect();
    let skip: Vec<String> = std::fs::read_to_string(dir.join("skip.txt"))
        .unwrap_or_default()
        .lines()
        .map(|l| l.trim().to_string())
        .filter(|l| !l.is_empty())
        .collect();
    let mut files: Vec<_> = std::fs::read_dir(dir)
        .unwrap()
        .filter_map(|e| e.ok().map(|e| e.path()))
        .filter(|p| p.to_string_lossy().ends_with(".src.rgba"))
        .collect();
    files.sort();
    let cfg = serde_json::json!({"quality": quality, "mode": "guided"});
    let s = Settings::from_config(Some(&cfg)).unwrap();
    let mut enc = Encoder::new(s.encoder().unwrap(), None).unwrap();
    let mut out = std::fs::File::create(&a[2]).unwrap();
    writeln!(out, "key\tview\tw\th\tscale\tblock\tcw\tch\tbytes\tscreen_px\tscreen_sse\tscreen_ssim\tworst_tile_psnr\ttexel_psnr").unwrap();
    for f in files {
        let name = f.file_name().unwrap().to_string_lossy().to_string();
        let stem = name.trim_end_matches(".src.rgba");
        let (key, dims) = stem.rsplit_once("__").unwrap();
        if skip.iter().any(|k| k == key) {
            continue;
        }
        let (w, h) = dims.split_once('x').map(|(w, h)| (w.parse::<usize>().unwrap(), h.parse::<usize>().unwrap())).unwrap();
        let px = std::fs::read(&f).unwrap();
        assert_eq!(px.len(), w * h * 4, "{name}");
        let src = Rgba { width: w, height: h, px };
        let screens: Vec<_> = views.iter().map(|&view| {
            let (vw, vh) = (((w as f64 * view).round() as usize).max(1), ((h as f64 * view).round() as usize).max(1));
            let (rrgb, ry) = over_grey(&downscale(src.clone(), vw, vh).unwrap());
            (view, vw, vh, rrgb, ry)
        }).collect();
        // RD_DUMP=<dir>: per texture and view a PPM of what the screen shows over grey, the source first,
        // then each setting in the order given, side by side
        let dump = std::env::var_os("RD_DUMP").map(std::path::PathBuf::from);
        let mut shots: Vec<Vec<Vec<[f64; 3]>>> = screens.iter().map(|s| vec![s.3.clone()]).collect();
        for &(sc, b) in &cands {
            // choose(): small ones keep their size
            let sc = if w.max(h) <= 64 || (w.min(h) as f64 * sc) < 16.0 { 1.0 } else { sc };
            let cw = ((w as f64 * sc).round_ties_even() as usize).max(1);
            let chh = ((h as f64 * sc).round_ties_even() as usize).max(1);
            let small = downscale(src.clone(), cw, chh).unwrap();
            let blocks = enc.encode_rows(&small.px, cw, chh, (b, b), None, None).unwrap();
            let bgra = texcodec::guide::decode_astc(&blocks, cw, chh, b as usize, b as usize).unwrap();
            let mut dec = Rgba { width: cw, height: chh, px: bgra };
            for p in dec.px.chunks_exact_mut(4) {
                p.swap(0, 2);
            }
            let (mut tse, mut tn) = (0.0, 0usize);
            for (p, q) in small.px.chunks_exact(4).zip(dec.px.chunks_exact(4)) {
                let used = if q[3] == 255 && p[3] == 255 { 3 } else { 4 };
                for c in 0..used {
                    let d = p[c] as f64 - q[c] as f64;
                    tse += d * d;
                    tn += 1;
                }
            }
            for (view, vw, vh, rrgb, ry) in &screens {
            let (view, vw, vh) = (*view, *vw, *vh);
            let scr = to_screen(dec.clone(), vw, vh);
            let (crgb, cy) = over_grey(&scr);
            if dump.is_some() {
                let i = screens.iter().position(|s| s.0 == view).unwrap();
                shots[i].push(crgb.clone());
            }
            let sse: f64 = rrgb.iter().zip(&crgb).map(|(p, q)| (0..3).map(|i| (p[i] - q[i]).powi(2)).sum::<f64>()).sum();
            let ss = ssim(ry, &cy, vw, vh);
            // worst 8x8 tile
            let mut worst = 99.0f64;
            let t = 8usize;
            let mut ty = 0;
            while ty < vh {
                let mut tx = 0;
                while tx < vw {
                    let (mut e, mut n) = (0.0, 0usize);
                    for j in ty..(ty + t).min(vh) {
                        for i in tx..(tx + t).min(vw) {
                            let (p, q) = (rrgb[j * vw + i], crgb[j * vw + i]);
                            e += (0..3).map(|k| (p[k] - q[k]).powi(2)).sum::<f64>();
                            n += 3;
                        }
                    }
                    worst = worst.min(psnr(e, n));
                    tx += t;
                }
                ty += t;
            }
            let bytes = cw.div_ceil(b as usize) * chh.div_ceil(b as usize) * 16;
            writeln!(out, "{key}\t{view}\t{w}\t{h}\t{sc}\t{b}x{b}\t{cw}\t{chh}\t{bytes}\t{}\t{sse:.1}\t{ss:.6}\t{worst:.2}\t{:.3}",
                vw * vh, psnr(tse, tn)).unwrap();
            }
        }
        if let Some(d) = &dump {
            std::fs::create_dir_all(d).unwrap();
            for (s, parts) in screens.iter().zip(&shots) {
                let (vw, vh, n) = (s.1, s.2, parts.len());
                let mut ppm = format!("P6\n{} {}\n255\n", vw * n + 4 * (n - 1), vh).into_bytes();
                for y in 0..vh {
                    for (i, p) in parts.iter().enumerate() {
                        if i > 0 {
                            ppm.extend([255u8; 12]);
                        }
                        for x in 0..vw {
                            ppm.extend(p[y * vw + x].map(|c| c.round().clamp(0.0, 255.0) as u8));
                        }
                    }
                }
                std::fs::write(d.join(format!("{key}__{}.ppm", s.0)), ppm).unwrap();
            }
        }
        eprintln!("{key} {w}x{h}");
    }
}
