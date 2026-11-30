//! The picture check of every run: the run's pictures against the baseline run's of the same name
//! (shot.req / UA_FRAME_HASH_SHOTS PPMs, the game's own fixed-frame PNGs, UA_FRAME_HASH lists). A
//! picture passes when it is the same pixel for pixel, or when every differing pixel lies inside one
//! of the port's masks (a known animated spot) within its limits; anything else fails the run, whose
//! numbers are then dropped. UA_PIC's fixed-frame shots (`pic-<frame>.ppm`, any Unity game: its clock fixed until
//! they are taken) are also masked where the baseline's own runs (A1, A2, ...) differ from each other: those
//! pixels are animated by something the fixed clock does not reach (a video, particles), so only the rest is
//! compared; a shot whose A runs differ in more than a quarter of it is not compared (unstable).
use std::collections::BTreeMap;
use std::fs;
use std::path::Path;

#[derive(Debug, Clone, PartialEq)]
pub struct Image {
    pub w: usize,
    pub h: usize,
    /// RGB, row by row
    pub rgb: Vec<u8>,
}

/// A known spot that may differ: pictures whose name contains `name`, the box [x0, x1) x [y0, y1),
/// at most `max_pixels` pixels off by at most `max_diff`.
#[derive(Debug, Clone, PartialEq)]
pub struct Mask {
    pub name: String,
    pub x0: usize,
    pub y0: usize,
    pub x1: usize,
    pub y1: usize,
    pub max_diff: u8,
    pub max_pixels: usize,
}

/// `name:x0,y0,x1,y1,max_diff,max_pixels`
pub fn parse_mask(s: &str) -> Result<Mask, String> {
    let (name, rest) = s.split_once(':').ok_or(format!("mask {s:?}: name:x0,y0,x1,y1,max_diff,max_pixels"))?;
    let v: Vec<usize> = rest.split(',').map(|x| x.trim().parse::<usize>()).collect::<Result<_, _>>().map_err(|e| format!("mask {s:?}: {e}"))?;
    let [x0, y0, x1, y1, d, n] = v[..] else { return Err(format!("mask {s:?}: six numbers")) };
    Ok(Mask { name: name.into(), x0, y0, x1, y1, max_diff: d.min(255) as u8, max_pixels: n })
}

pub fn read_ppm(b: &[u8]) -> Result<Image, String> {
    // P6 <w> <h> <max>\n<bytes>, comments allowed
    let mut fields = Vec::new();
    let mut i = 0;
    while fields.len() < 4 {
        while i < b.len() && b[i].is_ascii_whitespace() {
            i += 1;
        }
        if i < b.len() && b[i] == b'#' {
            while i < b.len() && b[i] != b'\n' {
                i += 1;
            }
            continue;
        }
        let s = i;
        while i < b.len() && !b[i].is_ascii_whitespace() {
            i += 1;
        }
        if s == i {
            return Err("ppm: short header".into());
        }
        fields.push(String::from_utf8_lossy(&b[s..i]).to_string());
    }
    i += 1;
    if fields[0] != "P6" || fields[3] != "255" {
        return Err(format!("ppm: {} max {} (P6, 255 only)", fields[0], fields[3]));
    }
    let w: usize = fields[1].parse().map_err(|_| "ppm: width")?;
    let h: usize = fields[2].parse().map_err(|_| "ppm: height")?;
    let rgb = b.get(i..i + w * h * 3).ok_or("ppm: short data")?.to_vec();
    Ok(Image { w, h, rgb })
}

fn be32(b: &[u8]) -> usize {
    u32::from_be_bytes([b[0], b[1], b[2], b[3]]) as usize
}

/// 8-bit RGB, RGBA, grey or grey+alpha PNG, not interlaced (what Unity's EncodeToPNG and picdiff write).
pub fn read_png(b: &[u8]) -> Result<Image, String> {
    if !b.starts_with(b"\x89PNG\r\n\x1a\n") {
        return Err("png: no signature".into());
    }
    let (mut i, mut w, mut h, mut ch) = (8, 0, 0, 0);
    let mut idat = Vec::new();
    while i + 8 <= b.len() {
        let n = be32(&b[i..]);
        let kind = &b[i + 4..i + 8];
        let d = b.get(i + 8..i + 8 + n).ok_or("png: short chunk")?;
        match kind {
            b"IHDR" => {
                w = be32(d);
                h = be32(&d[4..]);
                if d[8] != 8 || d[12] != 0 {
                    return Err("png: 8-bit, not interlaced only".into());
                }
                ch = match d[9] {
                    0 => 1,
                    2 => 3,
                    4 => 2,
                    6 => 4,
                    t => return Err(format!("png: colour type {t}")),
                };
            }
            b"IDAT" => idat.extend_from_slice(d),
            b"IEND" => break,
            _ => {}
        }
        i += 12 + n;
    }
    let raw = miniz_oxide::inflate::decompress_to_vec_zlib(&idat).map_err(|e| format!("png: {e:?}"))?;
    let stride = w * ch;
    if raw.len() < h * (stride + 1) {
        return Err("png: short data".into());
    }
    let mut px = vec![0u8; h * stride];
    for y in 0..h {
        let f = raw[y * (stride + 1)];
        let src = &raw[y * (stride + 1) + 1..(y + 1) * (stride + 1)];
        for x in 0..stride {
            let a = if x >= ch { px[y * stride + x - ch] as i32 } else { 0 };
            let up = if y > 0 { px[(y - 1) * stride + x] as i32 } else { 0 };
            let c = if x >= ch && y > 0 { px[(y - 1) * stride + x - ch] as i32 } else { 0 };
            let pred = match f {
                0 => 0,
                1 => a,
                2 => up,
                3 => (a + up) / 2,
                4 => {
                    let p = a + up - c;
                    let (pa, pb, pc) = ((p - a).abs(), (p - up).abs(), (p - c).abs());
                    if pa <= pb && pa <= pc {
                        a
                    } else if pb <= pc {
                        up
                    } else {
                        c
                    }
                }
                _ => return Err(format!("png: filter {f}")),
            };
            px[y * stride + x] = (src[x] as i32 + pred) as u8;
        }
    }
    let mut rgb = Vec::with_capacity(w * h * 3);
    for p in px.chunks(ch) {
        match ch {
            1 | 2 => rgb.extend_from_slice(&[p[0], p[0], p[0]]),
            _ => rgb.extend_from_slice(&p[..3]),
        }
    }
    Ok(Image { w, h, rgb })
}

pub fn read_image(path: &Path) -> Result<Image, String> {
    let b = fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
    if b.starts_with(b"P6") {
        read_ppm(&b)
    } else {
        read_png(&b)
    }
}

#[derive(Debug, Clone, PartialEq)]
pub enum Verdict {
    Same,
    /// inside a mask: n pixels, at most d
    Masked(usize, u8),
    Differs(String),
}

/// The pixels the baseline's own runs differ in, for one fixed-frame shot (dilated by 2 pixels), and their share.
#[derive(Debug, Clone, PartialEq)]
pub struct AutoMask {
    pub w: usize,
    pub h: usize,
    pub bits: Vec<bool>,
    pub share: f64,
}

/// A shot whose baseline runs differ in more than this share of it is not compared.
pub const UNSTABLE: f64 = 0.25;

/// For each `pic-*` shot of `base`: where any of `others` (the other baseline runs) differs from it.
pub fn auto_masks(dir: &Path, base: &str, others: &[String]) -> BTreeMap<String, AutoMask> {
    let mut out = BTreeMap::new();
    for p in pictures(dir, base).into_iter().filter(|p| p.starts_with("pic-") && !p.ends_with(".txt")) {
        let Ok(a) = read_image(&dir.join(format!("{base}-{p}"))) else { continue };
        let mut bits = vec![false; a.w * a.h];
        for o in others {
            let Ok(b) = read_image(&dir.join(format!("{o}-{p}"))) else { continue };
            if (b.w, b.h) != (a.w, a.h) {
                bits.iter_mut().for_each(|x| *x = true);
                continue;
            }
            for (i, (x, y)) in a.rgb.chunks(3).zip(b.rgb.chunks(3)).enumerate() {
                if x != y {
                    bits[i] = true;
                }
            }
        }
        // (dilated: an animated edge moves a pixel or two between runs)
        let mut d = bits.clone();
        for y in 0..a.h {
            for x in 0..a.w {
                if bits[y * a.w + x] {
                    for yy in y.saturating_sub(2)..(y + 3).min(a.h) {
                        for xx in x.saturating_sub(2)..(x + 3).min(a.w) {
                            d[yy * a.w + xx] = true;
                        }
                    }
                }
            }
        }
        let n = d.iter().filter(|x| **x).count();
        out.insert(p, AutoMask { w: a.w, h: a.h, share: n as f64 / (a.w * a.h).max(1) as f64, bits: d });
    }
    out
}

#[cfg(test)]
pub fn compare(name: &str, a: &Image, b: &Image, masks: &[Mask]) -> Verdict {
    compare_auto(name, a, b, masks, None)
}

pub fn compare_auto(name: &str, a: &Image, b: &Image, masks: &[Mask], auto: Option<&AutoMask>) -> Verdict {
    if (a.w, a.h) != (b.w, b.h) {
        return Verdict::Differs(format!("size {}x{} vs {}x{}", a.w, a.h, b.w, b.h));
    }
    let auto = auto.filter(|m| (m.w, m.h) == (a.w, a.h));
    let mut off = Vec::new();
    let mut hidden = (0usize, 0u8);
    for (i, (p, q)) in a.rgb.chunks(3).zip(b.rgb.chunks(3)).enumerate() {
        let d = p.iter().zip(q).map(|(x, y)| x.abs_diff(*y)).max().unwrap_or(0);
        if d > 0 {
            if auto.is_some_and(|m| m.bits[i]) {
                hidden = (hidden.0 + 1, hidden.1.max(d));
                continue;
            }
            off.push((i % a.w, i / a.w, d));
        }
    }
    if off.is_empty() {
        return if hidden.0 > 0 { Verdict::Masked(hidden.0, hidden.1) } else { Verdict::Same };
    }
    let maxd = off.iter().map(|x| x.2).max().unwrap();
    for m in masks.iter().filter(|m| name.contains(&m.name)) {
        if off.len() <= m.max_pixels && off.iter().all(|&(x, y, d)| m.x0 <= x && x < m.x1 && m.y0 <= y && y < m.y1 && d <= m.max_diff) {
            return Verdict::Masked(off.len(), maxd);
        }
    }
    let (x0, y0) = (off.iter().map(|x| x.0).min().unwrap(), off.iter().map(|x| x.1).min().unwrap());
    let (x1, y1) = (off.iter().map(|x| x.0).max().unwrap(), off.iter().map(|x| x.1).max().unwrap());
    Verdict::Differs(format!(
        "{} pixels ({:.2} %), max {maxd}, box ({x0},{y0})-({x1},{y1})",
        off.len(),
        100.0 * off.len() as f64 / (a.w * a.h) as f64
    ))
}

/// UA_FRAME_HASH lists (`<frame> <hash>` lines): the frames both have whose hashes differ.
pub fn compare_hashes(a: &str, b: &str) -> Vec<u64> {
    let parse = |s: &str| -> std::collections::BTreeMap<u64, String> {
        s.lines()
            .filter_map(|l| {
                let mut it = l.split_whitespace();
                Some((it.next()?.parse().ok()?, it.next()?.to_string()))
            })
            .collect()
    };
    let (a, b) = (parse(a), parse(b));
    a.iter().filter(|(f, h)| b.get(f).is_some_and(|g| g != *h)).map(|(f, _)| *f).collect()
}

/// A run's pictures (files `<run>-<picture>` in `dir`) against the baseline run's.
#[derive(Debug, Default, Clone, PartialEq)]
pub struct PicResult {
    pub compared: usize,
    pub same: usize,
    pub masked: usize,
    /// fixed-frame shots not compared: the baseline's runs differ in more than UNSTABLE of them
    pub unstable: usize,
    pub failures: Vec<String>,
}

impl PicResult {
    pub fn passed(&self) -> bool {
        self.failures.is_empty()
    }
    pub fn text(&self) -> String {
        if self.compared == 0 {
            return "none".into();
        }
        if self.passed() {
            let un = if self.unstable > 0 { format!(", {} unstable", self.unstable) } else { String::new() };
            if self.masked > 0 {
                format!("same {}/{} ({} masked{un})", self.same + self.masked, self.compared, self.masked)
            } else {
                format!("same {}/{}{}", self.same, self.compared, if un.is_empty() { String::new() } else { format!(" ({})", &un[2..]) })
            }
        } else {
            format!("DIFFERS {}/{}", self.failures.len(), self.compared)
        }
    }
}

pub fn pictures(dir: &Path, run: &str) -> Vec<String> {
    let pre = format!("{run}-");
    let mut v: Vec<String> = fs::read_dir(dir)
        .map(|rd| {
            rd.flatten()
                .filter_map(|e| e.file_name().to_str().map(String::from))
                .filter(|n| n.starts_with(&pre) && (n.ends_with(".ppm") || n.ends_with(".png") || n.ends_with("frames.txt")))
                .map(|n| n[pre.len()..].to_string())
                .collect()
        })
        .unwrap_or_default();
    v.sort();
    v
}

#[cfg(test)]
pub fn check_run(dir: &Path, base: &str, run: &str, masks: &[Mask]) -> PicResult {
    check_run_auto(dir, base, run, masks, &BTreeMap::new())
}

pub fn check_run_auto(dir: &Path, base: &str, run: &str, masks: &[Mask], auto: &BTreeMap<String, AutoMask>) -> PicResult {
    let mut r = PicResult::default();
    let want = pictures(dir, base);
    let have = pictures(dir, run);
    for p in &want {
        r.compared += 1;
        if !have.contains(p) {
            r.failures.push(format!("{p}: missing"));
            continue;
        }
        let (pa, pb) = (dir.join(format!("{base}-{p}")), dir.join(format!("{run}-{p}")));
        if p.ends_with("frames.txt") {
            let d = compare_hashes(&fs::read_to_string(pa).unwrap_or_default(), &fs::read_to_string(pb).unwrap_or_default());
            if d.is_empty() {
                r.same += 1;
            } else {
                r.failures.push(format!("{p}: {} frames differ (first {})", d.len(), d[0]));
            }
            continue;
        }
        let am = auto.get(p);
        if am.is_some_and(|m| m.share > UNSTABLE) {
            r.unstable += 1;
            r.masked += 1;
            continue;
        }
        match (read_image(&pa), read_image(&pb)) {
            (Ok(a), Ok(b)) => match compare_auto(p, &a, &b, masks, am) {
                Verdict::Same => r.same += 1,
                Verdict::Masked(..) => r.masked += 1,
                Verdict::Differs(why) => r.failures.push(format!("{p}: {why}")),
            },
            (Err(e), _) | (_, Err(e)) => r.failures.push(format!("{p}: {e}")),
        }
    }
    r
}

#[cfg(test)]
mod tests {
    use super::*;

    fn img(w: usize, h: usize, f: impl Fn(usize, usize) -> [u8; 3]) -> Image {
        let mut rgb = Vec::new();
        for y in 0..h {
            for x in 0..w {
                rgb.extend_from_slice(&f(x, y));
            }
        }
        Image { w, h, rgb }
    }

    fn ppm(i: &Image) -> Vec<u8> {
        let mut v = format!("P6\n# made\n{} {}\n255\n", i.w, i.h).into_bytes();
        v.extend_from_slice(&i.rgb);
        v
    }

    /// A PNG with each row's filter chosen in turn (0-4), so the decoder's filters are all checked.
    fn png(i: &Image, alpha: bool) -> Vec<u8> {
        let ch = if alpha { 4 } else { 3 };
        let px: Vec<u8> = i.rgb.chunks(3).flat_map(|p| if alpha { vec![p[0], p[1], p[2], 255] } else { p.to_vec() }).collect();
        let stride = i.w * ch;
        let mut raw = Vec::new();
        for y in 0..i.h {
            let f = (y % 5) as u8;
            raw.push(f);
            for x in 0..stride {
                let a = if x >= ch { px[y * stride + x - ch] as i32 } else { 0 };
                let up = if y > 0 { px[(y - 1) * stride + x] as i32 } else { 0 };
                let c = if x >= ch && y > 0 { px[(y - 1) * stride + x - ch] as i32 } else { 0 };
                let pred = match f {
                    0 => 0,
                    1 => a,
                    2 => up,
                    3 => (a + up) / 2,
                    _ => {
                        let p = a + up - c;
                        let (pa, pb, pc) = ((p - a).abs(), (p - up).abs(), (p - c).abs());
                        if pa <= pb && pa <= pc {
                            a
                        } else if pb <= pc {
                            up
                        } else {
                            c
                        }
                    }
                };
                raw.push((px[y * stride + x] as i32 - pred) as u8);
            }
        }
        let z = miniz_oxide::deflate::compress_to_vec_zlib(&raw, 6);
        let chunk = |t: &[u8], d: &[u8]| {
            let mut c = (d.len() as u32).to_be_bytes().to_vec();
            c.extend_from_slice(t);
            c.extend_from_slice(d);
            c.extend_from_slice(&[0, 0, 0, 0]); // (the CRC is not checked)
            c
        };
        let mut ihdr = (i.w as u32).to_be_bytes().to_vec();
        ihdr.extend_from_slice(&(i.h as u32).to_be_bytes());
        ihdr.extend_from_slice(&[8, if alpha { 6 } else { 2 }, 0, 0, 0]);
        let mut v = b"\x89PNG\r\n\x1a\n".to_vec();
        v.extend(chunk(b"IHDR", &ihdr));
        v.extend(chunk(b"IDAT", &z));
        v.extend(chunk(b"IEND", &[]));
        v
    }

    fn picture() -> Image {
        img(13, 11, |x, y| [(x * 19 + y * 7) as u8, (x * y * 3) as u8, (255 - x * 11) as u8])
    }

    #[test]
    fn ppm_and_png_read_back() {
        let i = picture();
        assert_eq!(read_ppm(&ppm(&i)).unwrap(), i);
        assert_eq!(read_png(&png(&i, false)).unwrap(), i);
        assert_eq!(read_png(&png(&i, true)).unwrap(), i);
        assert!(read_png(b"nope").is_err());
    }

    #[test]
    fn compare_with_masks() {
        let a = picture();
        let mut b = a.clone();
        assert_eq!(compare("lvl-f300.png", &a, &b, &[]), Verdict::Same);
        b.rgb[(5 * 13 + 6) * 3] ^= 1; // one pixel at (6,5), off by 1
        let m = parse_mask("lvl:5,4,8,7,1,8").unwrap();
        assert_eq!(compare("lvl-f300.png", &a, &b, &[m.clone()]), Verdict::Masked(1, 1));
        assert!(matches!(compare("other-f300.png", &a, &b, &[m.clone()]), Verdict::Differs(_)));
        b.rgb[0] = b.rgb[0].wrapping_add(40); // outside the box
        match compare("lvl-f300.png", &a, &b, &[m]) {
            Verdict::Differs(w) => assert!(w.starts_with("2 pixels") && w.contains("max 40") && w.contains("box (0,0)-(6,5)"), "{w}"),
            v => panic!("{v:?}"),
        }
        assert!(parse_mask("x:1,2,3").is_err());
    }

    /// UA_PIC's shots: the A runs' differences masked for the other runs; a 1-pixel change elsewhere caught; a shot
    /// the A runs disagree on mostly (a video) not compared
    #[test]
    fn baseline_masks_for_fixed_frame_shots() {
        let d = std::env::temp_dir().join(format!("pmu-test-auto-{}", std::process::id()));
        let _ = fs::remove_dir_all(&d);
        fs::create_dir_all(&d).unwrap();
        let i = img(40, 30, |x, y| [(x * 5) as u8, (y * 7) as u8, 9]);
        let mut anim = i.clone(); // (A2: a small spot animates, around (10,10))
        for y in 9..12 {
            for x in 9..12 {
                anim.rgb[(y * 40 + x) * 3] ^= 0x40;
            }
        }
        let video = img(40, 30, |x, y| [(x * y) as u8, 200, (x + y) as u8]);
        for (run, a, v) in [("A1", &i, &i), ("A2", &anim, &video)] {
            fs::write(d.join(format!("{run}-pic-300.ppm")), ppm(a)).unwrap();
            fs::write(d.join(format!("{run}-pic-600.ppm")), ppm(v)).unwrap();
        }
        let am = auto_masks(&d, "A1", &["A2".to_string()]);
        assert_eq!(am.len(), 2);
        assert!((am["pic-300.ppm"].share - 49.0 / 1200.0).abs() < 1e-9, "{}", am["pic-300.ppm"].share);
        assert!(am["pic-600.ppm"].share > UNSTABLE);
        // B1: the same picture with the spot animating another way: passes; B2: one pixel elsewhere off by 1: caught
        let mut b1 = i.clone();
        b1.rgb[(10 * 40 + 11) * 3 + 1] ^= 0x10;
        let mut b2 = i.clone();
        b2.rgb[(25 * 40 + 30) * 3 + 2] ^= 1;
        for (run, a) in [("B1", &b1), ("B2", &b2)] {
            fs::write(d.join(format!("{run}-pic-300.ppm")), ppm(a)).unwrap();
            fs::write(d.join(format!("{run}-pic-600.ppm")), ppm(&video)).unwrap();
        }
        let r1 = check_run_auto(&d, "A1", "B1", &[], &am);
        let r2 = check_run_auto(&d, "A1", "B2", &[], &am);
        let a2 = check_run_auto(&d, "A1", "A2", &[], &am);
        let strict = check_run(&d, "A1", "B1", &[]);
        let _ = fs::remove_dir_all(&d);
        assert!(r1.passed() && r1.unstable == 1 && r1.text() == "same 2/2 (2 masked, 1 unstable)", "{r1:?} {}", r1.text());
        assert!(!r2.passed() && r2.failures[0].starts_with("pic-300.ppm: 1 pixels") && r2.failures[0].contains("box (30,25)-(30,25)"), "{r2:?}");
        assert!(a2.passed(), "{a2:?}");
        assert!(!strict.passed(), "without the masks the spot fails");
    }

    #[test]
    fn frame_hash_lists() {
        assert_eq!(compare_hashes("1 aa\n2 bb\n3 cc\n", "1 aa\n2 bx\n4 dd\n"), vec![2]);
    }

    #[test]
    fn a_run_against_its_baseline() {
        let d = std::env::temp_dir().join(format!("pmu-test-pic-{}", std::process::id()));
        let _ = fs::remove_dir_all(&d);
        fs::create_dir_all(&d).unwrap();
        let i = picture();
        let mut j = i.clone();
        j.rgb[3] = 0;
        fs::write(d.join("A1-shot-1.ppm"), ppm(&i)).unwrap();
        fs::write(d.join("A1-lvl-f300.png"), png(&i, true)).unwrap();
        fs::write(d.join("B1-shot-1.ppm"), ppm(&i)).unwrap();
        fs::write(d.join("B1-lvl-f300.png"), png(&j, true)).unwrap();
        fs::write(d.join("A2-shot-1.ppm"), ppm(&i)).unwrap();
        let b1 = check_run(&d, "A1", "B1", &[]);
        let a2 = check_run(&d, "A1", "A2", &[]);
        let a1 = check_run(&d, "A1", "A1", &[]);
        let _ = fs::remove_dir_all(&d);
        assert_eq!((b1.compared, b1.same, b1.failures.len()), (2, 1, 1));
        assert!(b1.failures[0].starts_with("lvl-f300.png: 1 pixels"));
        assert_eq!(b1.text(), "DIFFERS 1/2");
        assert_eq!(a2.failures, vec!["lvl-f300.png: missing".to_string()]);
        assert!(a1.passed() && a1.text() == "same 2/2");
        assert_eq!(PicResult::default().text(), "none");
    }
}
