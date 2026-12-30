//! A WEM (Wwise's RIFF media): its format, and its data as the player's pak holds it: Wwise Vorbis
//! rebuilt as standard Ogg Vorbis (ww2ogg's method, no decoding; its pages packed again, ogg.rs),
//! IMA ADPCM and PCM as they are.
use std::io::Cursor;

use crate::rd::{Rd, Result};

#[derive(Clone, Debug, Default)]
pub struct Wem {
    pub format: u16,
    pub channels: u16,
    pub rate: u32,
    pub block_align: u16,
    pub bits: u16,
    pub fmt_size: u32,
    /// the data chunk: offset, size
    pub data: (usize, usize),
    /// loop start, end (exclusive), in samples
    pub loop_: Option<(u32, u32)>,
    /// Vorbis: the sample count in the header
    pub vorbis_samples: Option<u32>,
    /// the markers (cue points) in position order: the "cue " chunk, labels from LIST/adtl/labl
    pub markers: Vec<Marker>,
}

/// A marker in the media (Wwise's AK_Marker callback: uIdentifier, uPosition, strLabel).
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Marker {
    pub id: u32,
    /// in samples (per channel) from the start
    pub pos: u32,
    /// empty when the marker has none
    pub label: String,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Codec {
    Vorbis,
    Adpcm,
    PtAdpcm,
    Pcm,
}

impl Codec {
    pub fn name(self) -> &'static str {
        match self {
            Codec::Vorbis => "vorbis",
            Codec::Adpcm => "adpcm",
            Codec::PtAdpcm | Codec::Pcm => "pcm",
        }
    }
}

pub fn parse(b: &[u8]) -> Result<Wem> {
    let r = &mut Rd::new(b);
    if r.take(4)? != b"RIFF" {
        return Err("not a RIFF WEM (RIFX and others are not read)".into());
    }
    r.u32()?;
    if r.take(4)? != b"WAVE" {
        return Err("not a WAVE".into());
    }
    let mut w = Wem::default();
    let mut have_fmt = false;
    let mut have_data = false;
    let mut labels: Vec<(u32, String)> = Vec::new();
    while r.left() >= 8 {
        let id: [u8; 4] = r.take(4)?.try_into().unwrap();
        let size = r.u32()? as usize;
        let at = r.p;
        let body = if size <= r.left() {
            &b[at..at + size]
        } else {
            &b[at..]
        };
        match &id {
            b"fmt " => {
                let f = &mut Rd::new(body);
                w.format = f.u16()?;
                w.channels = f.u16()?;
                w.rate = f.u32()?;
                f.u32()?;
                w.block_align = f.u16()?;
                w.bits = f.u16()?;
                w.fmt_size = size as u32;
                if w.format == 0xFFFF && size == 0x42 {
                    let v = &mut Rd::new(body.get(0x18..).ok_or("a short fmt chunk")?);
                    w.vorbis_samples = Some(v.u32()?);
                }
                have_fmt = true;
            }
            b"vorb" => {
                w.vorbis_samples = Some(Rd::new(body).u32()?);
            }
            b"smpl" => {
                let s = &mut Rd::new(body);
                if body.len() >= 0x34 {
                    s.skip(0x1c)?;
                    let n = s.u32()?;
                    s.skip(4 + 4)?;
                    let kind = s.u32()?;
                    let (a, e) = (s.u32()?, s.u32()?);
                    if n == 1 && kind == 0 {
                        w.loop_ = Some((a, e.saturating_add(1)));
                    }
                }
            }
            b"cue " => {
                // per point: id, position, chunk "data", chunk start, block start, sample offset;
                // Wwise's position is the sample (the offsets are 0)
                let c = &mut Rd::new(body);
                let n = c.u32()? as usize;
                for _ in 0..n.min(c.left() / 24) {
                    let id = c.u32()?;
                    let pos = c.u32()?;
                    c.skip(16)?;
                    w.markers.push(Marker {
                        id,
                        pos,
                        label: String::new(),
                    });
                }
            }
            b"LIST" if body.starts_with(b"adtl") => {
                // sub-chunks, each padded to an even size; labl: the point's id, a NUL-ended string
                let l = &mut Rd::new(&body[4..]);
                while l.left() >= 8 {
                    let sid = l.take(4)?;
                    let n = l.u32()? as usize;
                    let sb = l.take(n.min(l.left()))?;
                    if sid == b"labl" && sb.len() >= 4 {
                        let id = Rd::new(sb).u32()?;
                        let t = &sb[4..];
                        let t = &t[..t.iter().position(|&x| x == 0).unwrap_or(t.len())];
                        labels.push((id, String::from_utf8_lossy(t).into_owned()));
                    }
                    l.skip((n & 1).min(l.left()))?;
                }
            }
            b"data" => {
                if size > r.left() {
                    return Err(format!(
                        "data chunk of {size} bytes past the end ({} left): a prefetch?",
                        r.left()
                    ));
                }
                w.data = (at, size);
                have_data = true;
            }
            _ => {}
        }
        if size > r.left() {
            break;
        }
        r.skip(size)?;
    }
    if !have_fmt || !have_data {
        return Err("no fmt or data chunk".into());
    }
    if w.channels == 0 {
        return Err("no channels".into());
    }
    for m in &mut w.markers {
        if let Some((_, t)) = labels.iter().find(|l| l.0 == m.id) {
            m.label = t.clone();
        }
    }
    w.markers.sort_by_key(|m| (m.pos, m.id));
    Ok(w)
}

impl Wem {
    pub fn codec(&self) -> Result<Codec> {
        match self.format {
            0xFFFF => Ok(Codec::Vorbis),
            0x0002 if self.bits == 4 && self.block_align as u32 == 0x24 * self.channels as u32 => {
                Ok(Codec::Adpcm)
            }
            0x8311
                if self.channels > 0
                    && self.block_align as u32 % self.channels as u32 == 0
                    && (self.block_align as u32 / self.channels as u32) >= 6 =>
            {
                Ok(Codec::PtAdpcm)
            }
            0x0001 | 0xFFFE if self.bits == 16 => Ok(Codec::Pcm),
            f => Err(format!(
                "codec 0x{f:04x} ({} bits, block {}) is not one the player reads",
                self.bits, self.block_align
            )),
        }
    }

    /// Samples per channel: from the header (Vorbis) or the data's size.
    pub fn samples(&self) -> Result<u64> {
        let size = self.data.1 as u64;
        let ch = self.channels as u64;
        Ok(match self.codec()? {
            Codec::Vorbis => self
                .vorbis_samples
                .ok_or("no sample count in the Vorbis header")? as u64,
            Codec::Adpcm => {
                let ba = self.block_align as u64;
                let mut n = size / ba * 64;
                let rest = size % ba;
                if rest > 4 * ch {
                    n += (rest - 4 * ch) * 2 / ch;
                }
                n
            }
            Codec::PtAdpcm => {
                let ba = self.block_align as u64;
                let fs = ba / ch;
                let spf = 2 + (fs - 5) * 2;
                let mut n = (size / ba) * spf;
                let rest = size % ba;
                let rch = rest / ch;
                if rch >= 5 {
                    n += 2 + (rch - 5) * 2;
                }
                n
            }
            Codec::Pcm => size / (2 * ch),
        })
    }
}

/// Wwise 2019.1+ Platinum ADPCM (`0x8311`) lookup table `[index][nibble] -> (step, next_index)`.
const PTADPCM_TABLE: [[(i32, u8); 16]; 16] = [
    [
        (-14, 2), (-10, 2), (-7, 1), (-5, 1), (-3, 0), (-2, 0), (-1, 0), (0, 0),
        (0, 0), (1, 0), (2, 0), (3, 0), (5, 1), (7, 1), (10, 2), (14, 2),
    ],
    [
        (-28, 3), (-20, 3), (-14, 2), (-10, 2), (-7, 1), (-5, 1), (-3, 1), (-1, 0),
        (1, 0), (3, 1), (5, 1), (7, 1), (10, 2), (14, 2), (20, 3), (28, 3),
    ],
    [
        (-56, 4), (-40, 4), (-28, 3), (-20, 3), (-14, 2), (-10, 2), (-6, 2), (-2, 1),
        (2, 1), (6, 2), (10, 2), (14, 2), (20, 3), (28, 3), (40, 4), (56, 4),
    ],
    [
        (-112, 5), (-80, 5), (-56, 4), (-40, 4), (-28, 3), (-20, 3), (-12, 3), (-4, 2),
        (4, 2), (12, 3), (20, 3), (28, 3), (40, 4), (56, 4), (80, 5), (112, 5),
    ],
    [
        (-224, 6), (-160, 6), (-112, 5), (-80, 5), (-56, 4), (-40, 4), (-24, 4), (-8, 3),
        (8, 3), (24, 4), (40, 4), (56, 4), (80, 5), (112, 5), (160, 6), (224, 6),
    ],
    [
        (-448, 7), (-320, 7), (-224, 6), (-160, 6), (-112, 5), (-80, 5), (-48, 5), (-16, 4),
        (16, 4), (48, 5), (80, 5), (112, 5), (160, 6), (224, 6), (320, 7), (448, 7),
    ],
    [
        (-896, 8), (-640, 8), (-448, 7), (-320, 7), (-224, 6), (-160, 6), (-96, 6), (-32, 5),
        (32, 5), (96, 6), (160, 6), (224, 6), (320, 7), (448, 7), (640, 8), (896, 8),
    ],
    [
        (-1792, 9), (-1280, 9), (-896, 8), (-640, 8), (-448, 7), (-320, 7), (-192, 7), (-64, 6),
        (64, 6), (192, 7), (320, 7), (448, 7), (640, 8), (896, 8), (1280, 9), (1792, 9),
    ],
    [
        (-3584, 10), (-2560, 10), (-1792, 9), (-1280, 9), (-896, 8), (-640, 8), (-384, 8), (-128, 7),
        (128, 7), (384, 8), (640, 8), (896, 8), (1280, 9), (1792, 9), (2560, 10), (3584, 10),
    ],
    [
        (-7168, 11), (-5120, 11), (-3584, 10), (-2560, 10), (-1792, 9), (-1280, 9), (-768, 9), (-256, 8),
        (256, 8), (768, 9), (1280, 9), (1792, 9), (2560, 10), (3584, 10), (5120, 11), (7168, 11),
    ],
    [
        (-14336, 11), (-10240, 11), (-7168, 11), (-5120, 11), (-3584, 10), (-2560, 10), (-1536, 10), (-512, 9),
        (512, 9), (1536, 10), (2560, 10), (3584, 10), (5120, 11), (7168, 11), (10240, 11), (14336, 11),
    ],
    [
        (-28672, 11), (-20480, 11), (-14336, 11), (-10240, 11), (-7168, 11), (-5120, 11), (-3072, 11), (-1024, 10),
        (1024, 10), (3072, 11), (5120, 11), (7168, 11), (10240, 11), (14336, 11), (20480, 11), (28672, 11),
    ],
    [(0, 0); 16],
    [(0, 0); 16],
    [(0, 0); 16],
    [(0, 0); 16],
];

fn decode_ptadpcm(data: &[u8], ch: usize, block_align: usize, out: &mut Vec<u8>) {
    let fs = block_align / ch;
    let spf = 2 + (fs - 5) * 2;
    let nblocks = data.len() / block_align;
    let rest = data.len() % block_align;
    let rch = rest / ch;
    let tail_samples = if rch >= 5 { 2 + (rch - 5) * 2 } else { 0 };
    out.reserve((nblocks * spf + tail_samples) * ch * 2);
    let mut chbuf = vec![0i16; ch * spf];
    let decode_block = |blk: &[u8], fsz: usize, ns: usize, chbuf: &mut [i16], out: &mut Vec<u8>| {
        for c in 0..ch {
            let f = &blk[c * fsz..(c + 1) * fsz];
            let mut h2 = i16::from_le_bytes([f[0], f[1]]) as i32;
            let mut h1 = i16::from_le_bytes([f[2], f[3]]) as i32;
            let mut idx = (f[4] as usize).min(12);
            let dst = &mut chbuf[c * ns..(c + 1) * ns];
            dst[0] = h2 as i16;
            dst[1] = h1 as i16;
            for i in 0..ns - 2 {
                let b = f[5 + (i >> 1)];
                let nib = if (i & 1) == 0 { b & 0x0f } else { b >> 4 } as usize;
                let (step, next) = PTADPCM_TABLE[idx][nib];
                idx = next as usize;
                let s = (step + 2 * h1 - h2).clamp(-32768, 32767);
                dst[2 + i] = s as i16;
                h2 = h1;
                h1 = s;
            }
        }
        for i in 0..ns {
            for c in 0..ch {
                out.extend_from_slice(&chbuf[c * ns + i].to_le_bytes());
            }
        }
    };
    for bi in 0..nblocks {
        decode_block(
            &data[bi * block_align..(bi + 1) * block_align],
            fs,
            spf,
            &mut chbuf,
            out,
        );
    }
    if tail_samples > 0 {
        decode_block(
            &data[nblocks * block_align..nblocks * block_align + rch * ch],
            rch,
            tail_samples,
            &mut chbuf,
            out,
        );
    }
}

/// The media's bytes as the pak holds them. Vorbis needs the codebook libraries of the game's
/// Wwise (codebooks.rs); with several, the first whose stream decodes (its headers and first
/// packets) is taken.
pub fn convert(
    wem: &[u8],
    w: &Wem,
    out: &mut Vec<u8>,
    libs: &[crate::codebooks::Library],
) -> Result<()> {
    out.clear();
    match w.codec()? {
        Codec::Adpcm | Codec::Pcm => {
            out.extend_from_slice(&wem[w.data.0..w.data.0 + w.data.1]);
            Ok(())
        }
        Codec::PtAdpcm => {
            decode_ptadpcm(
                &wem[w.data.0..w.data.0 + w.data.1],
                w.channels as usize,
                w.block_align as usize,
                out,
            );
            Ok(())
        }
        Codec::Vorbis => {
            let mut last = String::from("no codebooks (the game's Wwise library)");
            for lib in libs {
                let cb =
                    ww2ogg::CodebookLibrary::from_bytes(&lib.packed).map_err(|e| e.to_string())?;
                out.clear();
                let r = ww2ogg::WwiseRiffVorbis::new(Cursor::new(wem), cb)
                    .and_then(|mut c| c.generate_ogg(&mut *out));
                match r {
                    Ok(()) => {
                        *out = crate::ogg::repack(out)?;
                        if libs.len() == 1 || plays(out, 16) {
                            return Ok(());
                        }
                        last = format!("does not decode with the codebooks of {}", lib.source);
                    }
                    Err(e) => last = e.to_string(),
                }
            }
            Err(format!("Vorbis: {last}"))
        }
    }
}

/// Whether a Vorbis stream's headers and first `n` audio packets decode (lewton).
fn plays(ogg: &[u8], n: usize) -> bool {
    use lewton::{audio, header};
    let Ok((p, _)) = crate::ogg::packets(ogg) else {
        return false;
    };
    if p.len() < 3 {
        return false;
    }
    let Ok(id) = header::read_header_ident(&p[0].0) else {
        return false;
    };
    let Ok(setup) =
        header::read_header_setup(&p[2].0, id.audio_channels, (id.blocksize_0, id.blocksize_1))
    else {
        return false;
    };
    let mut pwr = audio::PreviousWindowRight::new();
    p[3..]
        .iter()
        .take(n)
        .all(|(pk, _)| audio::read_audio_packet(&id, &setup, pk, &mut pwr).is_ok())
}

/// Decodes an Ogg Vorbis stream's packets one after another (lewton) and gives the samples per
/// channel they make before a decoder trims the end to the stream's length, its channel count, its
/// last page's granule position (that length) and a long block's size: Wwise's streams end with up
/// to a long block past their length, which a decoder drops (libvorbis and stb_vorbis give exactly
/// the length; lewton's own Ogg reader trims by its own packet split, which differs at a long block
/// followed by short ones, hence the packets here).
pub fn decode_count(ogg: &[u8]) -> Result<(u64, u16, u64, u64)> {
    use lewton::{audio, header};
    let (p, _) = crate::ogg::packets(ogg)?;
    if p.len() < 3 {
        return Err("no Vorbis headers".into());
    }
    let e = |x: &dyn std::fmt::Display| format!("lewton: {x}");
    let id = header::read_header_ident(&p[0].0).map_err(|x| e(&x))?;
    header::read_header_comment(&p[1].0).map_err(|x| e(&x))?;
    let setup =
        header::read_header_setup(&p[2].0, id.audio_channels, (id.blocksize_0, id.blocksize_1))
            .map_err(|x| e(&x))?;
    let mut pwr = audio::PreviousWindowRight::new();
    let mut n = 0u64;
    for (pk, _) in &p[3..] {
        let d: Vec<Vec<i16>> =
            audio::read_audio_packet(&id, &setup, pk, &mut pwr).map_err(|x| e(&x))?;
        n += d.first().map_or(0, |c| c.len() as u64);
    }
    Ok((
        n,
        id.audio_channels as u16,
        last_granule(ogg)?,
        1u64 << id.blocksize_1,
    ))
}

/// The granule position of an Ogg stream's last page.
pub fn last_granule(ogg: &[u8]) -> Result<u64> {
    let (mut i, mut g) = (0usize, None);
    while i + 27 <= ogg.len() {
        if &ogg[i..i + 4] != b"OggS" {
            return Err(format!("no Ogg page at {i}"));
        }
        let ns = ogg[i + 26] as usize;
        let len: usize = ogg
            .get(i + 27..i + 27 + ns)
            .ok_or("a truncated Ogg page")?
            .iter()
            .map(|&x| x as usize)
            .sum();
        g = Some(u64::from_le_bytes(ogg[i + 6..i + 14].try_into().unwrap()));
        i += 27 + ns + len;
    }
    if i != ogg.len() {
        return Err("a truncated Ogg stream".into());
    }
    g.ok_or_else(|| "no Ogg pages".into())
}
