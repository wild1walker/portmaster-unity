//! `wwise::run` on made-up banks (version 128) written byte by byte here: every object type step 1
//! reads, ADPCM and PCM media in the bank and a streamed one beside it, an object that does not read
//! (left out), a bank of another version (refused), the reference check. (Vorbis needs Wwise's
//! encoder: it is checked on a game's banks, docs/wwise-player.md.)
use serde_json::Value;
use std::path::{Path, PathBuf};

#[derive(Default)]
struct B(Vec<u8>);
impl B {
    fn u8(&mut self, x: u8) -> &mut Self {
        self.0.push(x);
        self
    }
    fn u16(&mut self, x: u16) -> &mut Self {
        self.0.extend_from_slice(&x.to_le_bytes());
        self
    }
    fn u32(&mut self, x: u32) -> &mut Self {
        self.0.extend_from_slice(&x.to_le_bytes());
        self
    }
    fn f32(&mut self, x: f32) -> &mut Self {
        self.u32(x.to_bits())
    }
    fn f64(&mut self, x: f64) -> &mut Self {
        self.0.extend_from_slice(&x.to_le_bytes());
        self
    }
    fn bytes(&mut self, b: &[u8]) -> &mut Self {
        self.0.extend_from_slice(b);
        self
    }
}

/// NodeBaseParams: no effects, the bus and parent, props (id, f32 or int bits), one ranged
/// pitch, no positioning or aux, a limit, optional state group (group, state, State object), one
/// volume RTPC when `rtpc`.
fn base(
    b: &mut B,
    bus: u32,
    parent: u32,
    props: &[(u8, u32)],
    state: Option<(u32, u32, u32)>,
    rtpc: Option<u32>,
) {
    b.u8(0).u8(0).u8(0).u32(bus).u32(parent).u8(0);
    b.u8(props.len() as u8);
    for p in props {
        b.u8(p.0);
    }
    for p in props {
        b.u32(p.1);
    }
    b.u8(1).u8(0x02).f32(-50.0).f32(50.0); // ranged pitch
    b.u8(0); // positioning: none
    b.u8(0); // aux: none
    b.u8(1).u8(0).u16(3).u8(0).u8(0); // adv settings: limit 3, kill newest
    b.u8(0); // state props
    match state {
        Some((g, s, inst)) => {
            b.u8(1).u32(g).u8(0).u8(1).u32(s).u32(inst);
        }
        None => {
            b.u8(0);
        }
    }
    match rtpc {
        Some(id) => {
            b.u16(1).u32(id).u8(0).u8(2).u8(0).u32(77).u8(2).u16(2);
            b.f32(0.0).f32(-1.0).u32(4).f32(100.0).f32(0.0).u32(4);
        }
        None => {
            b.u16(0);
        }
    }
}

/// NodeBaseParams with nothing but a parent and the positioning bytes `pos`.
fn base_pos(b: &mut B, parent: u32, pos: &[u8]) {
    b.u8(0).u8(0).u8(0).u32(0).u32(parent).u8(0);
    b.u8(0).u8(0); // no props, no ranged props
    b.bytes(pos);
    b.u8(0); // aux: none
    b.u8(0).u8(0).u16(0).u8(0).u8(0); // adv settings: no limit
    b.u8(0).u8(0).u16(0); // no state props, states or RTPCs
}

fn obj(h: &mut Vec<(u8, Vec<u8>)>, t: u8, id: u32, body: B) {
    let mut v = id.to_le_bytes().to_vec();
    v.extend(body.0);
    h.push((t, v));
}

fn music_head(b: &mut B, parent: u32, children: &[u32]) {
    b.u8(0);
    base(b, 0, parent, &[], None, None);
    b.u32(children.len() as u32);
    for c in children {
        b.u32(*c);
    }
    b.f64(500.0).f64(0.0).f32(120.0).u8(4).u8(4).u8(0).u32(0); // meter, no stingers
}

fn rule(b: &mut B) {
    b.u32(1).u32(u32::MAX).u32(1).u32(u32::MAX); // any -> any
    b.u32(250).u32(4).u32(0).u32(7).u32(0).u8(1); // src: fade out 250, exit cue
    b.u32(100).u32(4).u32(0).u32(0).u32(0).u16(0).u8(1).u8(0); // dst: fade in 100
    b.u8(0);
}

fn wem_adpcm(ch: u16, blocks: usize, loop_: Option<(u32, u32)>) -> Vec<u8> {
    let mut f = B::default();
    f.u16(2)
        .u16(ch)
        .u32(32000)
        .u32(0)
        .u16(0x24 * ch)
        .u16(4)
        .u16(2)
        .u16(64);
    let mut d = B::default();
    for i in 0..blocks * ch as usize {
        d.u16(i as u16).u8(10).u8(0).bytes(&[0x17; 32]);
    }
    riff(&f.0, &d.0, loop_)
}

/// A Wwise Vorbis WEM's header (fmt 0xFFFF of 0x42 bytes, its sample count) over made-up data.
fn wem_vorbis() -> Vec<u8> {
    let mut f = B::default();
    f.u16(0xFFFF)
        .u16(1)
        .u32(44100)
        .u32(0)
        .u16(0)
        .u16(0)
        .u16(0x30)
        .u16(0)
        .u32(4);
    f.u32(1000).bytes(&[0; 0x42 - 0x1c]);
    riff(&f.0, &[0x5a; 64], None)
}

/// Made-up codebooks in Wwise's packed form, `n` back to back (each: one dimension, two entries
/// of length 1, no lookup: 4 bytes), between other bytes: a stand-in for a game's Wwise library.
fn wwise_library(n: usize) -> Vec<u8> {
    let mut b: Vec<u8> = (0..999u32).map(|i| (i * 7 + 3) as u8).collect();
    for _ in 0..n {
        b.extend_from_slice(&[0x21, 0x00, 0x08, 0x00]);
    }
    b.extend((0..500u32).map(|i| (i * 13) as u8));
    b
}

fn wem_pcm(ch: u16, frames: usize) -> Vec<u8> {
    wem_pcm_cues(ch, frames, &[])
}

/// PCM with markers: (id, position, label) in the file's order.
fn wem_pcm_cues(ch: u16, frames: usize, cues: &[(u32, u32, &str)]) -> Vec<u8> {
    let mut f = B::default();
    f.u16(0xFFFE)
        .u16(ch)
        .u32(48000)
        .u32(0)
        .u16(2 * ch)
        .u16(16)
        .u16(6)
        .u16(0)
        .u32(3);
    riff_cues(&f.0, &vec![0x11; frames * 2 * ch as usize], None, cues)
}

fn riff(fmt: &[u8], data: &[u8], loop_: Option<(u32, u32)>) -> Vec<u8> {
    riff_cues(fmt, data, loop_, &[])
}

/// As Wwise writes markers: a "cue " chunk, then LIST/adtl with a labl per labelled point (each
/// sub-chunk padded to an even size), before the data.
fn riff_cues(
    fmt: &[u8],
    data: &[u8],
    loop_: Option<(u32, u32)>,
    cues: &[(u32, u32, &str)],
) -> Vec<u8> {
    let mut c = B::default();
    c.bytes(b"WAVEfmt ").u32(fmt.len() as u32).bytes(fmt);
    if let Some((a, e)) = loop_ {
        let mut s = B::default();
        s.bytes(&[0; 0x1c])
            .u32(1)
            .u32(0)
            .u32(0)
            .u32(0)
            .u32(a)
            .u32(e)
            .u32(0)
            .u32(0);
        c.bytes(b"smpl").u32(s.0.len() as u32).bytes(&s.0);
    }
    if !cues.is_empty() {
        let mut q = B::default();
        q.u32(cues.len() as u32);
        for &(id, pos, _) in cues {
            q.u32(id).u32(pos).bytes(b"data").u32(0).u32(0).u32(0);
        }
        c.bytes(b"cue ").u32(q.0.len() as u32).bytes(&q.0);
        let mut l = B::default();
        l.bytes(b"adtl");
        for &(id, _, t) in cues.iter().filter(|x| !x.2.is_empty()) {
            let n = 4 + t.len() + 1;
            l.bytes(b"labl")
                .u32(n as u32)
                .u32(id)
                .bytes(t.as_bytes())
                .u8(0);
            if n % 2 == 1 {
                l.u8(0);
            }
        }
        c.bytes(b"LIST").u32(l.0.len() as u32).bytes(&l.0);
    }
    c.bytes(b"data").u32(data.len() as u32).bytes(data);
    let mut r = B::default();
    r.bytes(b"RIFF").u32(c.0.len() as u32).bytes(&c.0);
    r.0
}

fn bank(
    path: &Path,
    version: u32,
    id: u32,
    media: &[(u32, Vec<u8>)],
    hirc: &[(u8, Vec<u8>)],
    stmg: Option<Vec<u8>>,
) {
    let mut b = B::default();
    b.bytes(b"BKHD")
        .u32(20)
        .u32(version)
        .u32(id)
        .u32(0)
        .u32(0)
        .u32(1138);
    if !media.is_empty() {
        let mut didx = B::default();
        let mut data = B::default();
        for (mid, w) in media {
            while data.0.len() % 16 != 0 {
                data.u8(0);
            }
            didx.u32(*mid).u32(data.0.len() as u32).u32(w.len() as u32);
            data.bytes(w);
        }
        b.bytes(b"DIDX").u32(didx.0.len() as u32).bytes(&didx.0);
        b.bytes(b"DATA").u32(data.0.len() as u32).bytes(&data.0);
    }
    let mut h = B::default();
    h.u32(hirc.len() as u32);
    for (t, body) in hirc {
        h.u8(*t).u32(body.len() as u32).bytes(body);
    }
    b.bytes(b"HIRC").u32(h.0.len() as u32).bytes(&h.0);
    if let Some(s) = stmg {
        b.bytes(b"STMG").u32(s.len() as u32).bytes(&s);
    }
    std::fs::write(path, b.0).unwrap();
}

fn tmp(name: &str) -> PathBuf {
    let d = std::env::temp_dir().join(format!("wwise-test-{name}-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&d);
    std::fs::create_dir_all(d.join("banks")).unwrap();
    d
}

const MASTER: u32 = 3803692087;
const MUSIC_BUS: u32 = 1000;
const STATE_GROUP: u32 = 500;
const STATE_A: u32 = 501;
const SWITCH_GROUP: u32 = 600;
const SW_A: u32 = 601;
const SW_B: u32 = 602;

fn init_bank(dir: &Path) {
    let mut h = Vec::new();
    let mut b = B::default();
    b.u32(0).u32(0); // master: no parent, its device
    b.u8(1).u8(0x00).f32(-2.0); // props: volume -2
    b.u8(0).u8(0); // positioning, aux
    b.u8(0).u16(0).u32(0).u8(0); // bits, max instances, channel config, HDR
    b.u32(0).f32(0.0).u32(0); // recovery, max duck, no ducks
    b.u8(0).u32(0).u8(0).u8(0); // fx none, fx 0, share set, attachment
    b.u16(0); // rtpc
    b.u8(0).u8(0); // state chunk
    obj(&mut h, 8, MASTER, b);
    let mut b = B::default();
    b.u32(MASTER).u8(2).u8(0x00).u8(0x05).f32(-3.0).f32(-1.5);
    b.u8(0).u8(0).u8(0).u16(0).u32(0).u8(0).u32(0).f32(0.0);
    b.u32(1).u32(MASTER).f32(-6.0).u32(100).u32(200).u8(4).u8(0); // a duck
    b.u8(1).u8(0).u8(0).u32(99).u8(1).u8(0); // one effect
    b.u32(0).u8(0).u8(0);
    b.u16(1)
        .u32(4242)
        .u8(0)
        .u8(0)
        .u8(0x05)
        .u32(1)
        .u8(0)
        .u16(1)
        .f32(0.0)
        .f32(-3.0)
        .u32(9); // bus volume rtpc
    b.u8(0)
        .u8(1)
        .u32(STATE_GROUP)
        .u8(0)
        .u8(1)
        .u32(STATE_A)
        .u32(900);
    obj(&mut h, 8, MUSIC_BUS, b);
    let mut b = B::default();
    b.u16(2).u16(0).u16(2).f32(-12.0).f32(100.0); // State object: volume -12, pitch 100
    obj(&mut h, 1, 900, b);
    let mut s = B::default();
    s.f32(-80.0).u16(100).u16(50);
    s.u32(1)
        .u32(STATE_GROUP)
        .u32(300)
        .u32(1)
        .u32(0)
        .u32(STATE_A)
        .u32(1000);
    s.u32(1)
        .u32(SWITCH_GROUP)
        .u32(4242)
        .u8(0)
        .u32(2)
        .f32(0.0)
        .u32(SW_A)
        .u32(9)
        .f32(50.0)
        .u32(SW_B)
        .u32(9);
    s.u32(1).u32(4242).f32(25.0).u32(0).f32(0.0).f32(0.0).u8(0);
    s.u32(0); // acoustic textures
    bank(
        &dir.join("banks/Init.bnk"),
        128,
        1355168291,
        &[],
        &h,
        Some(s.0),
    );
}

/// The SFX bank: an event playing a switch of a random container (weights) and a sequence, a
/// layer, an actor-mixer, a streamed sound; a music event: playlist -> segment -> track; a stop,
/// a set-state, a bus volume action; one object that does not read.
fn sfx_bank(dir: &Path, broken: bool) {
    let mut h = Vec::new();
    let sound = |h: &mut Vec<(u8, Vec<u8>)>,
                 id: u32,
                 media: u32,
                 parent: u32,
                 stream: u8,
                 props: &[(u8, u32)]| {
        let mut b = B::default();
        b.u32(0x0002_0001).u8(stream).u32(media).u32(0).u8(0);
        base(&mut b, 0, parent, props, None, None);
        obj(h, 2, id, b);
    };
    let mut b = B::default();
    b.u16(2).u16(0).u16(2).f32(-12.0).f32(100.0); // the State object the mixer's state uses
    obj(&mut h, 1, 900, b);
    // mixer 10 (bus master, vol -1) > switch 20 > random 30 (sounds 31, 32) / sequence 40 (sound 41)
    let mut b = B::default();
    base(
        &mut b,
        MASTER,
        0,
        &[(0x00, (-1.0f32).to_bits())],
        Some((STATE_GROUP, STATE_A, 900)),
        Some(4242),
    );
    b.u32(1).u32(20);
    obj(&mut h, 7, 10, b);
    let mut b = B::default();
    base(&mut b, 0, 10, &[], None, None);
    b.u8(0)
        .u32(SWITCH_GROUP)
        .u32(SW_A)
        .u8(1)
        .u32(2)
        .u32(30)
        .u32(40);
    b.u32(2).u32(SW_A).u32(1).u32(30).u32(SW_B).u32(1).u32(40);
    b.u32(1).u32(30).u8(0).u8(0).u32(0).u32(0);
    obj(&mut h, 6, 20, b);
    let mut b = B::default();
    base(&mut b, 0, 20, &[(0x02, 120.0f32.to_bits())], None, None);
    b.u16(1)
        .u16(0)
        .u16(0)
        .f32(1000.0)
        .f32(0.0)
        .f32(0.0)
        .u16(1)
        .u8(0)
        .u8(1)
        .u8(0)
        .u8(0x01 | 0x02);
    b.u32(2)
        .u32(31)
        .u32(32)
        .u16(2)
        .u32(31)
        .u32(70_000)
        .u32(32)
        .u32(30_000);
    obj(&mut h, 5, 30, b);
    sound(
        &mut h,
        31,
        1001,
        30,
        0,
        &[(0x3A, 0), (0x3B, 0.25f32.to_bits())],
    );
    sound(&mut h, 32, 1002, 30, 0, &[(0x00, (-6.0f32).to_bits())]);
    let mut b = B::default();
    base(&mut b, 0, 20, &[], None, None);
    b.u16(0)
        .u16(0)
        .u16(0)
        .f32(500.0)
        .f32(0.0)
        .f32(0.0)
        .u16(0)
        .u8(3)
        .u8(0)
        .u8(1)
        .u8(0x08);
    b.u32(2)
        .u32(41)
        .u32(42)
        .u16(2)
        .u32(42)
        .u32(50_000)
        .u32(41)
        .u32(50_000);
    obj(&mut h, 5, 40, b);
    sound(&mut h, 41, 1003, 40, 0, &[]);
    sound(&mut h, 42, 2000, 40, 2, &[]); // streamed: 2000.wem beside the banks
    let mut b = B::default();
    base(&mut b, 0, 10, &[], None, None);
    b.u32(1).u32(41).u32(0).u8(0);
    obj(&mut h, 9, 50, b);
    // music: playlist 60 > segment 70 > track 80 (media 1002 at 100 ms)
    let mut b = B::default();
    music_head(&mut b, 0, &[70]);
    b.u32(1);
    rule(&mut b);
    b.u32(2);
    b.u32(0)
        .u32(1)
        .u32(1)
        .u32(0)
        .u16(0)
        .u16(0)
        .u16(0)
        .u32(100_000)
        .u16(0)
        .u8(0)
        .u8(0);
    b.u32(70)
        .u32(2)
        .u32(0)
        .u32(0)
        .u16(2)
        .u16(0)
        .u16(0)
        .u32(100_000)
        .u16(0)
        .u8(0)
        .u8(0);
    obj(&mut h, 13, 60, b);
    let mut b = B::default();
    music_head(&mut b, 60, &[80]);
    b.f64(2000.0)
        .u32(2)
        .u32(43573010)
        .f64(10.0)
        .u32(0)
        .u32(1539036744)
        .f64(1900.0)
        .u32(5)
        .bytes(b"exit!");
    obj(&mut h, 10, 70, b);
    let mut b = B::default();
    b.u8(0).u32(1).u32(0x0002_0001).u8(0).u32(1002).u32(0).u8(0);
    b.u32(1)
        .u32(0)
        .u32(1002)
        .f64(100.0)
        .f64(0.0)
        .f64(-5.0)
        .f64(1500.0)
        .u32(1);
    b.u32(0);
    base(&mut b, MUSIC_BUS, 70, &[], None, None);
    b.u8(0).u32(0);
    obj(&mut h, 11, 80, b);
    // music switch 90: state group -> playlist 60, any -> nothing
    let mut b = B::default();
    music_head(&mut b, 0, &[60]);
    b.u32(0).u8(1).u32(1).u32(STATE_GROUP).u8(1).u32(36).u8(0);
    b.u32(0).u16(1).u16(2).u16(50).u16(100);
    b.u32(0).u32(0).u16(50).u16(100);
    b.u32(STATE_A).u32(60).u16(50).u16(100);
    obj(&mut h, 12, 90, b);
    // actions and events
    let action = |h: &mut Vec<(u8, Vec<u8>)>,
                  id: u32,
                  ty: u16,
                  target: u32,
                  bus: bool,
                  tail: &dyn Fn(&mut B)| {
        let mut b = B::default();
        b.u16(ty)
            .u32(target)
            .u8(bus as u8)
            .u8(1)
            .u8(0x0F)
            .u32(30)
            .u8(0);
        tail(&mut b);
        obj(h, 3, id, b);
    };
    action(&mut h, 100, 0x0403, 10, false, &|b| {
        b.u8(4).u32(393239870);
    });
    action(&mut h, 101, 0x0403, 90, false, &|b| {
        b.u8(4).u32(393239870);
    });
    action(&mut h, 102, 0x0103, 60, false, &|b| {
        b.u8(6).u8(0).u8(1).u32(41).u8(0);
    });
    action(&mut h, 103, 0x1204, STATE_A, false, &|b| {
        b.u32(STATE_GROUP).u32(STATE_A);
    });
    action(&mut h, 104, 0x0C03, MUSIC_BUS, true, &|b| {
        b.u8(4).u8(2).f32(-4.5).f32(0.0).f32(0.0).u8(0);
    });
    action(&mut h, 105, 0x0E03, MUSIC_BUS, true, &|b| {
        b.u8(4).u8(2).f32(-4.5).f32(0.0).f32(0.0).u8(0);
    });
    let mut b = B::default();
    b.u8(2).u32(100).u32(105);
    obj(&mut h, 4, 7000, b);
    let mut b = B::default();
    b.u8(4).u32(101).u32(102).u32(103).u32(104);
    obj(&mut h, 4, 7001, b);
    if broken {
        let mut b = B::default();
        b.u32(0x0002_0001).u8(0); // a sound cut short
        obj(&mut h, 2, 666, b);
    }
    let media = vec![
        (1001, wem_adpcm(1, 3, Some((10, 99)))),
        (
            1002,
            wem_pcm_cues(
                2,
                100,
                &[(1, 60, "end"), (2, 0, "Tempo: 120.0"), (3, 30, "")],
            ),
        ),
        (1003, wem_adpcm(2, 2, None)),
        (1004, wem_vorbis()),
    ];
    bank(&dir.join("banks/SFX.bnk"), 128, 393239870, &media, &h, None);
    std::fs::write(dir.join("banks/2000.wem"), wem_adpcm(1, 1, None)).unwrap();
}

fn load(p: &Path) -> Value {
    serde_json::from_slice(&std::fs::read(p).unwrap()).unwrap()
}

#[test]
fn madeup_banks() {
    let d = tmp("madeup");
    init_bank(&d);
    sfx_bank(&d, true);
    let mut log = Vec::new();
    let s = wwise::run(
        &d.join("banks"),
        &d.join("out"),
        &wwise::Opts {
            check: true,
            ..Default::default()
        },
        &mut |l| log.push(l.to_string()),
    )
    .unwrap();
    // no Wwise library near the made-up banks: the Vorbis media is left out, the rest converts
    assert_eq!(s.problems.len(), 2, "{:?}", s.problems);
    assert!(s.problems[0].contains("object 666"), "{:?}", s.problems);
    assert!(
        s.problems[1].contains("1 Vorbis media left out (those sounds stay silent): no codebooks"),
        "{:?}",
        s.problems
    );
    assert_eq!(s.check_failures, 0, "{:?}", s.problems);
    assert!(
        log[0].starts_with("Vorbis codebooks: no Plugins folder"),
        "{log:?}"
    );
    assert!(
        log[1].starts_with("Init.bnk (version 128): 0 media"),
        "{log:?}"
    );
    assert!(
        log[2].contains("4 media (0 vorbis, 3 adpcm, 1 pcm")
            && log[2].contains("1 vorbis left out (no codebooks)"),
        "{log:?}"
    );
    assert!(
        log[3].contains("2 events") && log[3].contains("0 unresolved"),
        "{log:?}"
    );

    let init = load(&d.join("out/Init.uaww.json"));
    assert_eq!(init["bank"]["id"], "1355168291");
    assert_eq!(init["buses"][MASTER.to_string()]["vol"], -2.0);
    let mb = &init["buses"][MUSIC_BUS.to_string()];
    assert_eq!(mb["parent"], MASTER.to_string());
    assert_eq!(mb["vol"], -4.5);
    assert_eq!(
        mb["states"][STATE_GROUP.to_string()][STATE_A.to_string()]["vol"],
        -12.0
    );
    assert_eq!(init["rtpc"]["4242"][0]["target"], MUSIC_BUS.to_string());
    assert_eq!(
        init["rtpc"]["4242"][0]["curve"][0],
        serde_json::json!([0.0, -3.0, 9])
    );
    let df = &init["defaults"];
    assert_eq!(df["rtpc"]["4242"], 25.0);
    assert_eq!(df["state_groups"][STATE_GROUP.to_string()]["fade_ms"], 300);
    assert_eq!(
        df["switch_rtpc"][SWITCH_GROUP.to_string()]["curve"][1],
        serde_json::json!([50.0, SW_B.to_string()])
    );

    let sfx = load(&d.join("out/SFX.uaww.json"));
    let n = &sfx["nodes"];
    let m = &n["10"];
    assert_eq!(
        (m["type"].as_str(), m["bus"].as_str(), m["vol"].as_f64()),
        (Some("mixer"), Some("3803692087"), Some(-1.0))
    );
    assert_eq!(m["limit"], 3);
    assert_eq!(m["limit_newest"], true);
    assert_eq!(m["rand_pitch"], serde_json::json!([-50.0, 50.0]));
    assert_eq!(
        m["states"][STATE_GROUP.to_string()][STATE_A.to_string()]["pitch"],
        100.0
    );
    assert_eq!(sfx["rtpc"]["4242"][0]["scaling"], "db");
    let sw = &n["20"];
    assert_eq!(sw["type"], "switch");
    assert_eq!(sw["map"][SW_B.to_string()], serde_json::json!(["40"]));
    assert_eq!(sw["default"], SW_A.to_string());
    assert_eq!(sw["continuous"], true);
    let r = &n["30"];
    assert_eq!(r["type"], "random");
    assert_eq!(r["children"], serde_json::json!(["31", "32"]));
    assert_eq!(r["weights"], serde_json::json!([70.0, 30.0]));
    assert_eq!(
        (
            r["pitch"].as_f64(),
            r["avoid_repeat"].as_u64(),
            r["shuffle"].as_bool()
        ),
        (Some(120.0), Some(1), Some(true))
    );
    assert_eq!(r["reset"], true);
    let q = &n["40"];
    assert_eq!(q["type"], "sequence");
    assert_eq!(q["children"], serde_json::json!(["42", "41"]));
    assert_eq!(
        (
            q["continuous"].as_bool(),
            q["loop"].as_u64(),
            q["transition"].as_str()
        ),
        (Some(true), Some(0), Some("delay"))
    );
    assert_eq!(q["transition_ms"], 500.0);
    assert_eq!(n["31"]["loop"], 0);
    assert_eq!(n["31"]["delay_ms"], 250.0);
    assert_eq!(n["32"]["vol"], -6.0);
    assert_eq!(n["42"]["media"], "2000");
    assert_eq!(n["50"]["type"], "layer");
    let pl = &n["60"];
    assert_eq!(pl["type"], "playlist");
    assert_eq!(
        pl["items"],
        serde_json::json!({"kind": "sequence", "loop": 0, "children": [{"segment": "70", "loop": 2}]})
    );
    assert_eq!(
        pl["rules"][0],
        serde_json::json!({"src": ["-1"], "dst": ["-1"], "fade_out_ms": 250, "fade_in_ms": 100, "sync": 7})
    );
    let sg = &n["70"];
    assert_eq!(
        (
            sg["duration_ms"].as_f64(),
            sg["entry_ms"].as_f64(),
            sg["exit_ms"].as_f64()
        ),
        (Some(2000.0), Some(10.0), Some(1900.0))
    );
    let tr = &n["80"];
    assert_eq!(
        tr["clips"],
        serde_json::json!([{"media": "1002", "at_ms": 100.0, "begin_ms": 0.0, "end_ms": -5.0, "src_ms": 1500.0}])
    );
    assert_eq!(tr["bus"], MUSIC_BUS.to_string());
    let ms = &n["90"];
    assert_eq!(
        ms["args"],
        serde_json::json!([{"group": STATE_GROUP.to_string(), "state": true}])
    );
    assert_eq!(
        ms["tree"],
        serde_json::json!({"0": "0", STATE_A.to_string(): "60"})
    );
    assert!(n.get("666").is_none());

    let e = &sfx["events"];
    assert_eq!(
        e["7000"][0],
        serde_json::json!({"action": "play", "type": 0x0403, "target": "10", "delay_ms": 30.0, "bank": "393239870"})
    );
    assert_eq!(e["7000"][1]["action"], "other");
    let e1 = &e["7001"];
    assert_eq!(
        e1[1],
        serde_json::json!({"action": "stop", "type": 0x0103, "target": "60", "object": true, "except": ["41"], "curve": 6, "delay_ms": 30.0})
    );
    assert_eq!(
        e1[2],
        serde_json::json!({"action": "set_state", "type": 0x1204, "group": STATE_GROUP.to_string(), "value": STATE_A.to_string(), "delay_ms": 30.0})
    );
    assert_eq!(e1[3]["action"], "set_bus_volume");
    assert_eq!(
        (
            e1[3]["amount"].as_f64(),
            e1[3]["meaning"].as_str(),
            e1[3]["bus"].as_bool()
        ),
        (Some(-4.5), Some("offset"), Some(true))
    );

    // the media: ADPCM's data as it is, PCM's, the streamed one from its .wem; 16-byte aligned
    let md = &sfx["media"];
    let pak = std::fs::read(d.join("out/SFX.uaww.pak")).unwrap();
    let a = &md["1001"];
    assert_eq!(
        (
            a["codec"].as_str(),
            a["samples"].as_u64(),
            a["block_align"].as_u64()
        ),
        (Some("adpcm"), Some(3 * 64), Some(36))
    );
    assert_eq!(a["loop"], serde_json::json!([10, 100]));
    let a2 = &md["1003"];
    assert_eq!(
        (
            a2["channels"].as_u64(),
            a2["samples"].as_u64(),
            a2["len"].as_u64()
        ),
        (Some(2), Some(2 * 64), Some(2 * 72))
    );
    let p = &md["1002"];
    assert_eq!(
        (
            p["codec"].as_str(),
            p["samples"].as_u64(),
            p["rate"].as_u64()
        ),
        (Some("pcm"), Some(100), Some(48000))
    );
    let (off, len) = (
        p["off"].as_u64().unwrap() as usize,
        p["len"].as_u64().unwrap() as usize,
    );
    assert!(pak[off..off + len].iter().all(|&x| x == 0x11));
    // its markers in position order, a label where it has one; none where the WEM has none
    assert_eq!(
        p["markers"],
        serde_json::json!([[2, 0, "Tempo: 120.0"], [3, 30], [1, 60, "end"]])
    );
    assert!(md["1001"].get("markers").is_none());
    assert_eq!(md["2000"]["samples"], 64);
    for v in md.as_object().unwrap().values() {
        assert_eq!(v["off"].as_u64().unwrap() % 16, 0);
    }
    let first = md["1001"]["off"].as_u64().unwrap() as usize;
    assert_eq!(&pak[first..first + 4], &[0, 0, 10, 0]);

    // the same banks again: the same bytes
    let s2 = wwise::run(
        &d.join("banks"),
        &d.join("out2"),
        &wwise::Opts::default(),
        &mut |_| {},
    )
    .unwrap();
    assert_eq!(s2.problems.len(), 2);
    for f in ["SFX.uaww.json", "SFX.uaww.pak", "Init.uaww.json"] {
        assert_eq!(
            std::fs::read(d.join("out").join(f)).unwrap(),
            std::fs::read(d.join("out2").join(f)).unwrap(),
            "{f}"
        );
    }
    let _ = std::fs::remove_dir_all(&d);
}

#[test]
fn check_finds_what_is_missing() {
    let d = tmp("missing");
    sfx_bank(&d, false); // no Init: its buses are missing
    std::fs::remove_file(d.join("banks/2000.wem")).unwrap();
    let s = wwise::run(
        &d.join("banks"),
        &d.join("out"),
        &wwise::Opts {
            check: true,
            ..Default::default()
        },
        &mut |_| {},
    )
    .unwrap();
    assert!(
        s.problems.iter().any(|p| p.contains("streamed media 2000")),
        "{:?}",
        s.problems
    );
    assert!(
        s.problems
            .iter()
            .any(|p| p.contains("media 2000 not found")),
        "{:?}",
        s.problems
    );
    assert!(
        s.problems.iter().any(|p| p.contains("bus 1000 not found")),
        "{:?}",
        s.problems
    );
    assert!(s.check_failures >= 3);
    let _ = std::fs::remove_dir_all(&d);
}

#[test]
fn positioning_and_attenuations() {
    let d = tmp("positioning");
    let mut h = Vec::new();
    // attenuation 950: dry volume curve 0, wet curve 1, an RTPC; 951: a cone, dry volume curve
    // 1 after a low-pass curve; 952: no volume curve
    let mut b = B::default();
    b.u8(0).bytes(&[0, 1, 0xff, 0xff, 0xff, 0xff, 0xff]).u8(2);
    b.u8(2).u16(2).f32(0.0).f32(0.0).u32(4);
    b.f32(10.0).f32(-1.0).u32(4);
    b.u8(2).u16(2).f32(0.0).f32(-0.5).u32(4);
    b.f32(10.0).f32(-1.0).u32(4);
    b.u16(1).u32(77).u8(0).u8(2).u8(0).u32(5).u8(0).u16(2);
    b.f32(0.0).f32(0.0).u32(4).f32(100.0).f32(1.0).u32(4);
    obj(&mut h, 14, 950, b);
    let mut b = B::default();
    b.u8(1).f32(90.0).f32(180.0).f32(-6.0).f32(0.0).f32(0.0);
    b.bytes(&[1, 0xff, 0xff, 0, 0xff, 0xff, 0xff]).u8(2);
    b.u8(0).u16(2).f32(0.0).f32(0.0).u32(4);
    b.f32(30.0).f32(50.0).u32(4);
    b.u8(2).u16(3).f32(0.0).f32(0.0).u32(9);
    b.f32(5.0).f32(0.0).u32(4);
    b.f32(30.0).f32(-1.0).u32(4).u16(0);
    obj(&mut h, 14, 951, b);
    let mut b = B::default();
    b.u8(0).bytes(&[0xff; 7]).u8(0).u16(0);
    obj(&mut h, 14, 952, b);
    // mixer 10: 3D, placed by the game, attenuation 950; its sounds: 11 its positioning, 12 its
    // own 2D, 13 its own 3D with attenuation 951; mixer 20: a 3D path with attenuation 950
    let game3d = |bits3d: u8, att: u32| {
        let mut p = B::default();
        p.u8(0x13).u8(bits3d).u32(att);
        p.0
    };
    let mut b = B::default();
    base_pos(&mut b, 0, &game3d(0x72, 950));
    b.u32(3).u32(11).u32(12).u32(13);
    obj(&mut h, 7, 10, b);
    for (id, pos) in [(11, vec![0x00]), (12, vec![0x07]), (13, game3d(0x71, 951))] {
        let mut b = B::default();
        b.u32(0x0002_0001).u8(0).u32(1001).u32(0).u8(0);
        base_pos(&mut b, 10, &pos);
        obj(&mut h, 2, id, b);
    }
    let mut path = B::default();
    path.u8(0x13).u8(0x32).u32(950).u8(0).u32(0);
    path.u32(1).f32(1.0).f32(2.0).f32(3.0).u32(500);
    path.u32(1).u32(0).u32(1).f32(0.0).f32(0.0).f32(0.0);
    let mut b = B::default();
    base_pos(&mut b, 0, &path.0);
    b.u32(0);
    obj(&mut h, 7, 20, b);
    bank(
        &d.join("banks/Pos.bnk"),
        128,
        77,
        &[(1001, wem_pcm(1, 10))],
        &h,
        None,
    );
    let s = wwise::run(
        &d.join("banks"),
        &d.join("out"),
        &wwise::Opts::default(),
        &mut |_| {},
    )
    .unwrap();
    assert!(s.problems.is_empty(), "{:?}", s.problems);
    let j = load(&d.join("out/Pos.uaww.json"));
    let n = &j["nodes"];
    assert_eq!(n["10"]["att"], "950");
    assert!(n["11"].get("att").is_none());
    assert_eq!(n["12"]["att"], "0");
    assert_eq!(n["13"]["att"], "951");
    assert_eq!(n["20"]["att"], "0");
    let a = &j["attenuations"];
    assert_eq!(
        a["950"],
        serde_json::json!({"scaling": "db", "curve": [[0.0, 0.0, 4], [10.0, -1.0, 4]]})
    );
    assert_eq!(
        a["951"],
        serde_json::json!({"scaling": "db", "curve": [[0.0, 0.0, 9], [5.0, 0.0, 4], [30.0, -1.0, 4]]})
    );
    assert!(a.get("952").is_none());
    let _ = std::fs::remove_dir_all(&d);
}

#[test]
fn other_versions_are_refused() {
    let d = tmp("version");
    bank(&d.join("banks/Init.bnk"), 134, 1, &[], &[], None);
    match wwise::run(
        &d.join("banks"),
        &d.join("out"),
        &wwise::Opts::default(),
        &mut |_| {},
    ) {
        Err(wwise::Error::Unsupported(e)) => {
            assert!(e.contains("version 134 (Wwise 2019.1)"), "{e}")
        }
        r => panic!("{r:?}"),
    }
    assert!(!d.join("out").exists());
    std::fs::write(d.join("banks/Init.bnk"), b"RIFF....").unwrap();
    assert!(matches!(
        wwise::run(
            &d.join("banks"),
            &d.join("out"),
            &wwise::Opts::default(),
            &mut |_| {}
        ),
        Err(wwise::Error::Fail(_))
    ));
    let _ = std::fs::remove_dir_all(&d);
}

#[test]
fn vorbis_codebooks_from_the_games_library() {
    // the game's Wwise library in the Plugins folder above the banks: its codebooks are found
    // (and given to ww2ogg, which then stops at the made-up Vorbis data: that media is left out)
    let d = tmp("codebooks");
    sfx_bank(&d, false);
    let lib = d.join("Plugins/x86_64/libAkSoundEngine.so");
    std::fs::create_dir_all(lib.parent().unwrap()).unwrap();
    std::fs::write(&lib, wwise_library(70)).unwrap();
    std::fs::write(d.join("Plugins/x86_64/libAkFlanger.so"), wwise_library(80)).unwrap();
    let mut log = Vec::new();
    let s = wwise::run(
        &d.join("banks"),
        &d.join("out"),
        &wwise::Opts::default(),
        &mut |l| log.push(l.to_string()),
    )
    .unwrap();
    assert!(
        log[0].starts_with(&format!(
            "Vorbis codebooks: 70 from {} (at 0x3e7; sha256 ",
            lib.display()
        )),
        "{log:?}"
    );
    assert!(
        s.problems
            .iter()
            .any(|p| p.contains("media 1004 left out: Vorbis: ")),
        "{:?}",
        s.problems
    );
    assert!(
        !s.problems.iter().any(|p| p.contains("no codebooks")),
        "{:?}",
        s.problems
    );
    // --wwise-lib: a library without codebooks (too short a run) gives none
    std::fs::write(&lib, wwise_library(10)).unwrap();
    let mut log = Vec::new();
    let o = wwise::Opts {
        wwise_lib: Some(lib.clone()),
        ..Default::default()
    };
    let s = wwise::run(&d.join("banks"), &d.join("out"), &o, &mut |l| {
        log.push(l.to_string())
    })
    .unwrap();
    assert!(
        log[0].starts_with("Vorbis codebooks: none found in "),
        "{log:?}"
    );
    assert!(
        s.problems
            .iter()
            .any(|p| p.contains("1 Vorbis media left out")),
        "{:?}",
        s.problems
    );
    let _ = std::fs::remove_dir_all(&d);
}

/// Synthetic Wwise 2019.1+ Platinum ADPCM (`0x8311`) WEM: `ch` channels, `fs` bytes per channel
/// per block (`fs >= 6`), `blocks` full blocks, plus optional short tail (`tail_fs` >= 5).
fn wem_ptadpcm(ch: u16, fs: usize, blocks: usize, tail_fs: Option<usize>) -> Vec<u8> {
    let ba = (fs as u16) * ch;
    let mut f = B::default();
    f.u16(0x8311)
        .u16(ch)
        .u32(48000)
        .u32(0)
        .u16(ba)
        .u16(4)
        .u16(0);
    let mut d = B::default();
    let push_block = |d: &mut B, fsz: usize| {
        for c in 0..ch as usize {
            // h2 = 100, h1 = 100, idx = 0, nibbles = 0x77 (step 0, next idx 0) => constant 100
            let v: i16 = 100 + (c as i16) * 50;
            d.u16(v as u16).u16(v as u16).u8(0);
            for _ in 5..fsz {
                d.u8(0x77);
            }
        }
    };
    for _ in 0..blocks {
        push_block(&mut d, fs);
    }
    if let Some(tfs) = tail_fs {
        push_block(&mut d, tfs);
    }
    riff(&f.0, &d.0, None)
}

#[test]
fn v135_and_v145_banks_and_media_dir() {
    // Wwise 2019.2 (v135): positioning via ATTENUATION_ID (0x46), aux reflectionsAuxBus,
    // Track clip eventID, RTPC 0x2B (BusVolume)
    {
        let d = tmp("v135");
        let mut h = Vec::new();
        // Attenuation (v135: 7 curve uses, no bIsHeightSpreadEnabled)
        let mut att = B::default();
        att.u8(0).bytes(&[0, 255, 255, 255, 255, 255, 255]).u8(1);
        att.u8(2).u16(2).f32(0.0).f32(1.0).u32(4).f32(50.0).f32(0.0).u32(4);
        att.u16(0);
        obj(&mut h, 14, 900, att);
        // Sound referencing ATTENUATION_ID=900 and RTPC 0x2B (BusVolume)
        let mut snd = B::default();
        snd.u32(0x00040001).u8(0).u32(2001).u32(100).u8(0); // source (non-streamed, loose in Media/)
        snd.u8(0).u8(0).u8(0).u32(0).u32(0).u8(0); // fx, override, bus, parent, prio
        snd.u8(1).u8(0x46).u32(900); // props: ATTENUATION_ID = 900
        snd.u8(0); // ranged props
        snd.u8(0x03).u8(0x08); // positioning: override + 3D + pos_type=0 + enable_att (bit 3)
        snd.u8(0).u32(0); // aux + reflectionsAuxBus (v135+)
        snd.u8(0).u8(0).u16(0).u8(0).u8(0); // adv
        snd.u8(0).u8(0); // state props, states
        snd.u16(1).u32(700).u8(0).u8(0x2B).u8(0).u32(1).u8(2).u16(2);
        snd.f32(0.0).f32(0.0).u32(4).f32(1.0).f32(-1.0).u32(4);
        obj(&mut h, 2, 200, snd);
        // Music track with v133+ eventID per clip
        let mut trk = B::default();
        trk.u8(0).u32(1);
        trk.u32(0x00040001).u8(0).u32(2001).u32(100).u8(0);
        trk.u32(1).u32(0).u32(2001).u32(0); // sub, media, eventID (v133+)
        trk.f64(0.0).f64(0.0).f64(0.0).f64(500.0);
        trk.u32(1).u32(0); // subtracks, no clip automation
        trk.u8(0).u8(0).u8(0).u32(0).u32(0).u8(0); // base: fx, override, bus, parent, prio
        trk.u8(0).u8(0).u8(0).u8(0).u32(0); // props, ranged, pos, aux + reflectionsAuxBus
        trk.u8(0).u8(0).u16(0).u8(0).u8(0).u8(0).u8(0).u16(0); // adv, states, rtpcs
        trk.u8(0).u32(0); // normal track, look-ahead
        obj(&mut h, 11, 210, trk);
        std::fs::create_dir_all(d.join("banks/Media")).unwrap();
        std::fs::write(d.join("banks/Media/2001.wem"), wem_pcm(1, 128)).unwrap();
        bank(&d.join("banks/SFX.bnk"), 135, 111, &[], &h, None);
        let o = wwise::Opts {
            check: true,
            ..Default::default()
        };
        let s = wwise::run(&d.join("banks"), &d.join("out"), &o, &mut |_| {}).unwrap();
        assert!(s.problems.is_empty(), "{:?}", s.problems);
        let j: Value = serde_json::from_str(&std::fs::read_to_string(d.join("out/SFX.uaww.json")).unwrap()).unwrap();
        assert_eq!(j["bank"]["bank_version"], 135);
        assert_eq!(j["bank"]["wwise"], "2019.2");
        assert_eq!(j["nodes"]["200"]["att"], "900");
        assert_eq!(j["rtpc"]["700"][0]["prop"], "volume");
        assert!(j["media"]["2001"].is_object());
        let _ = std::fs::remove_dir_all(&d);
    }

    // Wwise 2022.1 (v145): STMG uFilterBehavior, metadata chunks, Attenuation 19 slots,
    // Action bankType, Segment NUL-terminated marker string, Media/*.wem deduplicated via Init
    {
        let d = tmp("v145");
        let mut ih = Vec::new();
        let mut b = B::default();
        b.u32(0).u32(0); // master bus
        b.u8(0).u8(0).u8(0).u32(0); // props, pos, aux + reflectionsAuxBus
        b.u8(0).u16(0).u32(0).u8(0).u32(0).f32(0.0).u32(0);
        b.u8(0).u32(0).u8(0).u8(0); // fx, fx0, share set, override attachment
        b.u8(0); // metadata count (v137+, has_override=false on Bus)
        b.u16(0).u8(0).u8(0); // rtpc, states
        obj(&mut ih, 8, MASTER, b);
        let mut stmg = B::default();
        stmg.u16(0).f32(-80.0).u16(64).u16(16).u32(0).u32(0).u32(0).u32(0);
        bank(&d.join("banks/Init.bnk"), 145, 1, &[], &ih, Some(stmg.0));

        let mut sh = Vec::new();
        // Attenuation (v145: bIsHeightSpreadEnabled + 19 use slots)
        let mut att = B::default();
        att.u8(0).u8(0).bytes(&[0, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255]).u8(1);
        att.u8(2).u16(2).f32(0.0).f32(1.0).u32(4).f32(20.0).f32(0.0).u32(4);
        att.u16(0);
        obj(&mut sh, 14, 901, att);
        // Play Action (v145: trailing u32 bankType)
        let mut act = B::default();
        act.u16(0x0403).u32(300).u8(0).u8(0).u8(0).u8(4).u32(2).u32(0);
        obj(&mut sh, 3, 301, act);
        // Event
        let mut ev = B::default();
        ev.u8(1).u32(301);
        obj(&mut sh, 4, 302, ev);
        // Sound referencing Media/3001.wem (v145: metadata chunk after fx)
        let mut snd = B::default();
        snd.u32(0x00040001).u8(1).u32(3001).u32(100).u8(0); // streamed
        snd.u8(0).u8(0).u8(0).u8(0).u8(0).u32(MASTER).u32(0).u8(0); // fx, metadata(override+0), override_att, bus, parent, prio
        snd.u8(0).u8(0).u8(0).u8(0).u32(0); // props, ranged, pos, aux + reflectionsAuxBus
        snd.u8(0).u8(0).u16(0).u8(0).u8(0).u8(0).u8(0).u16(0);
        obj(&mut sh, 2, 300, snd);
        // Segment with NUL-terminated marker string (v137+)
        let mut seg = B::default();
        seg.u8(0); // music flags
        seg.u8(0).u8(0).u8(0).u8(0).u8(0).u32(MASTER).u32(0).u8(0); // fx, metadata, override_att, bus, parent, prio
        seg.u8(0).u8(0).u8(0).u8(0).u32(0);
        seg.u8(0).u8(0).u16(0).u8(0).u8(0).u8(0).u8(0).u16(0);
        seg.u32(0).f64(500.0).f64(0.0).f32(120.0).u8(4).u8(4).u8(0).u32(0); // children, meter, stingers
        seg.f64(4000.0).u32(1).u32(43573010).f64(250.0).bytes(b"Entry\0");
        obj(&mut sh, 10, 310, seg);

        std::fs::create_dir_all(d.join("banks/Media")).unwrap();
        std::fs::write(d.join("banks/Media/3001.wem"), wem_pcm(2, 64)).unwrap();
        bank(&d.join("banks/SFX.bnk"), 145, 2, &[], &sh, None);

        let o = wwise::Opts {
            check: true,
            ..Default::default()
        };
        let s = wwise::run(&d.join("banks"), &d.join("out"), &o, &mut |_| {}).unwrap();
        assert!(s.problems.is_empty(), "{:?}", s.problems);
        let init_j: Value = serde_json::from_str(&std::fs::read_to_string(d.join("out/Init.uaww.json")).unwrap()).unwrap();
        let sfx_j: Value = serde_json::from_str(&std::fs::read_to_string(d.join("out/SFX.uaww.json")).unwrap()).unwrap();
        assert_eq!(sfx_j["bank"]["bank_version"], 145);
        assert_eq!(sfx_j["bank"]["wwise"], "2022.1");
        assert_eq!(sfx_j["nodes"]["310"]["entry_ms"], 250.0);
        // Shared Media/3001.wem packed once into Init, not duplicated in SFX
        assert!(init_j["media"]["3001"].is_object());
        assert!(sfx_j["media"].get("3001").is_none());
        let _ = std::fs::remove_dir_all(&d);
    }
}

#[test]
fn platinum_adpcm_0x8311_decodes_to_pcm() {
    let d = tmp("ptadpcm");
    let mono = wem_ptadpcm(1, 13, 2, Some(7)); // 2 * (2 + 8*2) + (2 + 2*2) = 42 samples
    let stereo = wem_ptadpcm(2, 9, 3, None);   // 3 * (2 + 4*2) = 30 samples per channel
    let mut h = Vec::new();
    for (nid, mid) in [(400u32, 4001u32), (401, 4002)] {
        let mut snd = B::default();
        snd.u32(0x00040001).u8(0).u32(mid).u32(100).u8(0);
        base(&mut snd, 0, 0, &[], None, None);
        obj(&mut h, 2, nid, snd);
    }
    bank(
        &d.join("banks/PT.bnk"),
        128,
        55,
        &[(4001, mono), (4002, stereo)],
        &h,
        None,
    );
    let o = wwise::Opts {
        check: true,
        ..Default::default()
    };
    let s = wwise::run(&d.join("banks"), &d.join("out"), &o, &mut |_| {}).unwrap();
    assert!(s.problems.is_empty(), "{:?}", s.problems);
    let j: Value = serde_json::from_str(&std::fs::read_to_string(d.join("out/PT.uaww.json")).unwrap()).unwrap();
    assert_eq!(j["media"]["4001"]["codec"], "pcm");
    assert_eq!(j["media"]["4001"]["samples"], 42);
    assert_eq!(j["media"]["4001"]["len"], 42 * 2);
    assert_eq!(j["media"]["4002"]["codec"], "pcm");
    assert_eq!(j["media"]["4002"]["samples"], 30);
    assert_eq!(j["media"]["4002"]["len"], 30 * 4);
    let pak = std::fs::read(d.join("out/PT.uaww.pak")).unwrap();
    let off = j["media"]["4002"]["off"].as_u64().unwrap() as usize;
    let first_l = i16::from_le_bytes([pak[off], pak[off + 1]]);
    let first_r = i16::from_le_bytes([pak[off + 2], pak[off + 3]]);
    let last_l = i16::from_le_bytes([pak[off + 29 * 4], pak[off + 29 * 4 + 1]]);
    let last_r = i16::from_le_bytes([pak[off + 29 * 4 + 2], pak[off + 29 * 4 + 3]]);
    assert_eq!((first_l, first_r, last_l, last_r), (100, 150, 100, 150));
    let _ = std::fs::remove_dir_all(&d);
}
