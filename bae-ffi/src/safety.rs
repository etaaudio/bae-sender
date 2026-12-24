// SPDX-License-Identifier: MPL-2.0
// What could make an amp protect itself or hurt a speaker, for every style at its extremes: DC and content below
// 20 Hz that BAE makes itself, peaks, jumps when a setting changes, bad input. The tests' signals have nothing below
// 20 Hz (the changes excepted), so what is there is BAE's.   cargo test --release safety
// The table in docs/sound-checks.md:  cargo test --release safety_table -- --ignored --nocapture
use crate::dsp::{Band, Dsp, Feed, Guard, Sat, Settings, Shape, Stage, Through, STAGES};
use std::f64::consts::PI;

// The limits. On an amp that swings 40 V (100 W into 8 ohms) -55 dBFS is 0.07 V: an amp's own offset, where
// protection usually waits for a volt or more. They hold for every setting, with gain +20 dB and the clip guard
// off too; at ordinary ones DC is below -100.
pub const DC_MAX_DB: f64 = -55.0; // dBFS
pub const SUB_MAX_DB: f64 = -40.0; // dBFS, the loudest of 1..=15 Hz
pub const JUMP_SUB_MAX_DB: f64 = -20.0; // dBFS peak below about 5 Hz while a setting changes
pub const STEP_MAX: f64 = 3.0; // the largest sample-to-sample step then, against the 50 Hz tone's own

pub const LOUDNESS_MAX_DB: f64 = 0.6; // as in Chrome, whose maths this is: the Saturator against the clean sound, at -14 dBFS RMS

fn db(x: f64) -> f64 { 20.0 * (x.abs() + 1e-12).log10() }

pub const DRIVE: f32 = 12.0; // the most there is

fn bands(shape: Shape, drive_db: f32, mix: f32) -> Settings {
    Settings { sat: true, bands: [Band { shape, drive_db, mix }; 3], ..Settings::default() }
}
const SATS: [(&str, Sat); 4] = [("Soft", Sat::Soft), ("Hard", Sat::Hard), ("Asymmetric", Sat::Asym), ("Gentle", Sat::Gentle)];

// Each style at full drive: Harmonics' tubes, the Saturator with one shape in all three bands, and both stages at once.
pub fn styles() -> Vec<(&'static str, Settings)> {
    let tube = |t| Settings { harm: Some(t), drive_db: DRIVE, ..Settings::default() };
    let mut v = vec![("Off", Settings::default())];
    v.extend(["300B", "845", "6SN7", "12AU7", "Tape", "Vinyl"].into_iter().enumerate().map(|(i, n)| (n, tube(i))));
    v.extend(SATS.map(|(n, s)| (n, bands(Shape::Sat(s), DRIVE, 1.0))));
    v.push(("845 bands", bands(Shape::Tube(1), DRIVE, 1.0)));
    v.push(("845 + Asym.", Settings { harm: Some(1), drive_db: DRIVE, ..bands(Shape::Sat(Sat::Asym), DRIVE, 1.0) }));
    v
}
fn drive(s: Settings, db: f32) -> Settings { Settings { drive_db: db, bands: s.bands.map(|b| Band { drive_db: db, ..b }), ..s } }
fn mix(s: Settings, mix: f32) -> Settings { Settings { mix, bands: s.bands.map(|b| Band { mix, ..b }), ..s } }

// 0: 50 Hz. 1: 60 + 67 Hz (their difference is 7 Hz). 2: a narrow 100 Hz pulse without its mean, as lopsided as
// music gets. 3: 1000 + 1007 Hz.
fn signal(kind: usize, t: f64) -> f64 {
    let s = |f: f64| (2.0 * PI * f * t).sin();
    match kind {
        0 => 0.9 * s(50.0),
        1 => 0.45 * (s(60.0) + s(67.0)),
        2 => (1..=9).map(|k| 0.1 * (2.0 * PI * 100.0 * k as f64 * t).cos()).sum(),
        _ => 0.45 * (s(1000.0) + s(1007.0)),
    }
}

// (DC, loudest of 1..=15 Hz, peak) in dBFS over the last second of three.
fn measure(fs: f32, s: &Settings, kind: usize) -> (f64, f64, f64) {
    let mut d = Dsp::new(fs);
    d.set(s);
    d.reset();
    let n = fs as usize;
    let mut l: Vec<f32> = (0..3 * n).map(|i| signal(kind, i as f64 / fs as f64) as f32).collect();
    // one channel turned over for the side: all of it goes through there, and as much stays in the output's left
    let mut r: Vec<f32> = l.iter().map(|&v| if s.through == Through::Side { -v } else { v }).collect();
    for (a, b) in l.chunks_mut(512).zip(r.chunks_mut(512)) { d.process(a, b) }
    assert!(l.iter().chain(&r).all(|v| v.is_finite()));
    let peak = l.iter().fold(0f32, |m, v| m.max(v.abs())) as f64;
    // to about 4 kHz by averaging (the signals' 1 kHz must not fold onto their difference): only below 20 Hz matters
    let step = n / 4000;
    let slow: Vec<f64> = l[2 * n..].chunks_exact(step).map(|c| c.iter().map(|&v| v as f64).sum::<f64>() / step as f64).collect();
    let m = slow.len() as f64;
    let bin = |f: usize| {
        let (mut re, mut im) = (0.0, 0.0);
        for (i, v) in slow.iter().enumerate() { let p = 2.0 * PI * f as f64 * i as f64 / m; re += v * p.cos(); im += v * p.sin(); }
        (re * re + im * im).sqrt() / m * if f == 0 { 1.0 } else { 2.0 }
    };
    (db(bin(0)), db((1..=15).map(bin).fold(0.0, f64::max)), db(peak))
}

fn extremes(full: Settings) -> Vec<Settings> {
    let base = Settings { bmode_hz: 60.0, ..full };
    let mut v = vec![base, drive(base, 0.0), mix(base, 0.4),
        Settings { gain_db: 20.0, ..base }, Settings { gain_db: 20.0, guard: Guard::Off, ..base },
        Settings { bmode: true, bmode_db: 12.0, ..base }, Settings { bmode: true, bmode_db: -12.0, feed: Feed::Strong, ..base },
        Settings { gain_db: 20.0, bmode: true, guard: Guard::Cap, ..base },
        Settings { gain_db: 12.0, bmode: true, feed: Feed::Light, order: reversed(), ..base }];
    if base.sat { v.extend([Settings { xo: [60.0, 1000.0], ..base }, Settings { xo: [1000.0, 10000.0], ..base },
        Settings { through: Through::Mid, ..base }, Settings { through: Through::Side, gain_db: 20.0, ..base }]) }
    v
}
fn reversed() -> [Stage; 7] { let mut o = STAGES; o.reverse(); o }

fn os_at(fs: f32) -> usize { crate::os_for_rate(fs) }

#[test]
fn safety_dc_and_below_20_hz() {
    let bad: Vec<String> = std::thread::scope(|on| {
        let each: Vec<_> = styles().into_iter().map(|(name, style)| on.spawn(move || {
            let mut bad = vec![];
            for (n, s) in extremes(style).into_iter().enumerate() {
                for &fs in if n == 0 { &[48000.0, 192000.0, 768000.0][..] } else { &[48000.0][..] } {
                    for kind in 0..4 {
                        let (dc, sub, peak) = measure(fs, &Settings { os: os_at(fs), ..s }, kind);
                        if dc > DC_MAX_DB || sub > SUB_MAX_DB || peak > 0.0001 {
                            bad.push(format!("{name} setting {n} at {fs} signal {kind}: DC {dc:.1} sub {sub:.1} peak {peak:.2}"));
                        }
                    }
                }
            }
            bad
        })).collect();
        each.into_iter().flat_map(|h| h.join().unwrap()).collect()
    });
    assert!(bad.is_empty(), "{} over the limits:\n{}", bad.len(), bad.join("\n"));
}

// Every style to every other, drive, mix, crossfeed, B-Mode and gain, while a 50 Hz tone plays: the change may not
// leave a thump (peak of a 5 Hz low-pass) or a sample-to-sample step far past the sound's own.
fn change(fs: f32, a: &Settings, b: &Settings) -> (f64, f64) {
    let mut d = Dsp::new(fs);
    d.set(a);
    d.reset();
    let n = fs as usize;
    let mut out = vec![];
    for i in 0..(2 * n) / 480 {
        if i == n / 480 { d.set(b) }
        let mut l: Vec<f32> = (0..480).map(|j| signal(0, (i * 480 + j) as f64 / fs as f64) as f32).collect();
        let mut r = l.clone();
        d.process(&mut l, &mut r);
        out.extend(l);
    }
    let k = 2.0 * PI * 5.0 / fs as f64;
    let (mut p, mut q, mut top) = (0.0, 0.0, 0.0f64);
    for (i, v) in out.iter().enumerate() {
        p += (*v as f64 - p) * k;
        q += (p - q) * k;
        if i > n - 480 { top = top.max(q.abs()) }
    }
    let step = |r: std::ops::Range<usize>| out[r].windows(2).map(|w| (w[1] - w[0]).abs() as f64).fold(0.0, f64::max);
    let own = step(n / 2..n - 480).max(step(n + n / 2..2 * n - 480)).max(0.01); // 0.01: a full-scale 75 Hz tone's; less is no jump
    (db(top), step(n - 480..n + n / 4) / own)
}

fn changes() -> Vec<(String, Settings, Settings)> {
    let mut v = vec![];
    for (an, a) in styles() { for (bn, b) in styles() { if a != b { v.push((format!("{an} to {bn}"), a, b)) } } }
    let s = bands(Shape::Sat(Sat::Asym), DRIVE, 1.0);
    let c = Settings { harm: Some(1), drive_db: DRIVE, ..Settings::default() };
    let one = |i: usize, shape| { let mut b = s.bands; b[i].shape = shape; Settings { bands: b, ..s } };
    let bm = Settings { bmode: true, bmode_db: 12.0, bmode_hz: 60.0, bell_hz: 60.0, bell_db: 10.0, ..Settings::default() };
    for (n, a, b) in [("drive", s, drive(s, 0.0)), ("mix", s, mix(s, 0.0)), ("crossovers", Settings { xo: [60.0, 1000.0], ..s }, Settings { xo: [1000.0, 10000.0], ..s }),
        ("bass band", one(0, Shape::Off), s), ("mid band to a tube", s, one(1, Shape::Tube(0))), ("treble band", s, one(2, Shape::Sat(Sat::Hard))),
        ("845 drive", c, Settings { drive_db: 0.0, ..c }),
        ("gain", Settings { gain_db: -20.0, ..s }, Settings { gain_db: 20.0, ..s }),
        ("crossfeed", Settings { feed: Feed::Mono, ..s }, Settings { feed: Feed::Light, ..s }),
        ("crossfeed kind", Settings { feed: Feed::Custom, feed_us: 100.0, feed_hz: 2000.0, ..c }, Settings { feed: Feed::Strong, ..c }),
        ("B-Mode level", bm, Settings { bmode_db: -12.0, ..bm }), ("shelf to notch", bm, Settings { bell: true, ..bm }),
        ("guard", Settings { gain_db: 12.0, ..s }, Settings { gain_db: 12.0, guard: Guard::Off, ..s }),
        ("guard to gain limit", Settings { gain_db: 12.0, bmode: true, ..s }, Settings { gain_db: 12.0, bmode: true, guard: Guard::Cap, ..s })] {
        v.push((n.into(), a, b));
        v.push((format!("{n}, back"), b, a));
    }
    v
}

#[test]
fn safety_changes_leave_no_thump() {
    let bad: Vec<String> = changes().into_iter().filter_map(|(n, a, b)| {
        let (sub, step) = change(48000.0, &a, &b);
        (sub > JUMP_SUB_MAX_DB || step > STEP_MAX).then(|| format!("{n}: below 5 Hz {sub:.1} dBFS, step {step:.1} times the sound's own"))
    }).collect();
    assert!(bad.is_empty(), "{} jump:\n{}", bad.len(), bad.join("\n"));
}

// Sound starts and stops at a wave's top: no thump beyond the sound's own, and silence follows.
#[test]
fn safety_start_and_stop() {
    let fs = 48000.0;
    for (name, style) in styles() {
        for s in extremes(style) {
            let mut d = Dsp::new(fs);
            d.set(&s);
            d.reset();
            let on = |i: usize| (i / 24000) % 2 == 1;
            let mut l: Vec<f32> = (0..96000).map(|i| if on(i) { signal(2, i as f64 / fs as f64) as f32 } else { 0.0 }).collect();
            let mut r = l.clone();
            d.process(&mut l, &mut r);
            let k = 2.0 * PI * 5.0 / fs as f64;
            let (mut p, mut q, mut top) = (0.0, 0.0, 0.0f64);
            for v in &l { p += (*v as f64 - p) * k; q += (p - q) * k; top = top.max(q.abs()) }
            assert!(db(top) < JUMP_SUB_MAX_DB, "{name}: below 5 Hz {:.1} dBFS", db(top));
            let tail = l[71000..72000].iter().fold(0f32, |m, v| m.max(v.abs())) as f64; // 0.48 s after it stopped
            assert!(db(tail) < -80.0, "{name}: {:.1} dBFS half a second after the end", db(tail));
        }
    }
}

#[test]
#[ignore]
fn safety_table() {
    println!("| Style, full drive | DC | below 20 Hz | DC, gain +20 dB | below 20 Hz, gain +20 dB |\n|---|---|---|---|---|");
    for (name, style) in styles() {
        let (mut dc, mut sub) = (-240.0f64, -240.0f64);
        let mut usual = (-240.0f64, -240.0f64);
        for s in extremes(style) { for kind in 0..4 {
            let m = measure(48000.0, &s, kind);
            dc = dc.max(m.0); sub = sub.max(m.1);
            if s.gain_db == 0.0 { usual = (usual.0.max(m.0), usual.1.max(m.1)) }
        } }
        println!("| {name} | {:.0} | {:.0} | {dc:.0} | {sub:.0} |", usual.0, usual.1);
    }
    for fs in [192000.0, 768000.0, 1536000.0] {
        for (name, style) in styles().into_iter().filter(|s| ["Soft", "300B"].contains(&s.0)) {
            let s = Settings { bmode: true, bmode_hz: 20.0, ..style };
            let w = (0..4).map(|k| measure(fs, &Settings { os: os_at(fs), ..s }, k)).fold((-240.0f64, -240.0f64), |a, m| (a.0.max(m.0), a.1.max(m.1)));
            println!("| {name} with B-Mode, processed at {} kHz | {:.0} | {:.0} |", fs / 1000.0, w.0, w.1);
        }
    }
    let mut c: Vec<(f64, f64, String)> = changes().into_iter().map(|(n, a, b)| { let m = change(48000.0, &a, &b); (m.0, m.1, n) }).collect();
    c.sort_by(|a, b| b.0.total_cmp(&a.0));
    println!("worst below 5 Hz during a change: {:?}", &c[..3]);
    c.sort_by(|a, b| b.1.total_cmp(&a.1));
    println!("largest steps: {:?}", &c[..12]);
}

// How loud each bass note comes out against 1 kHz through the same style, dB.
fn bass(style: Settings, hz: f64) -> f64 {
    let level = |hz: f64| {
        let mut d = Dsp::new(48000.0);
        d.set(&Settings { guard: Guard::Off, gain_db: -12.0, ..style });
        d.reset();
        let mut l: Vec<f32> = (0..144000).map(|i| (0.9 * (2.0 * PI * hz * i as f64 / 48000.0).sin()) as f32).collect();
        let mut r = l.clone();
        d.process(&mut l, &mut r);
        let (mut re, mut im) = (0.0, 0.0);
        for (i, v) in l[96000..].iter().enumerate() { let p = 2.0 * PI * hz * i as f64 / 48000.0; re += *v as f64 * p.cos(); im += *v as f64 * p.sin(); }
        db((re * re + im * im).sqrt() / 24000.0)
    };
    level(hz) - level(1000.0)
}

// A tube model treats every note alike: taking the rumble out may not make bass louder or quieter. (The Saturator's
// bass has a band of its own, so there it differs by design.)
#[test]
fn safety_bass_keeps_its_level() {
    for (name, style) in styles().into_iter().filter(|(_, s)| !s.sat) {
        for hz in [30.0, 50.0, 80.0] {
            let d = bass(style, hz);
            println!("{name} {hz} Hz {d:+.2}");
            assert!(d.abs() < 0.3, "{name}: {hz} Hz comes out {d:+.2} dB against 1 kHz");
        }
    }
}

// With nothing to bend, Harmonics, the Saturator and the guard add no level at any pitch, whatever the crossovers and
// whichever of left, right, mid and side goes through: 0% mix, at every oversampling.
#[test]
fn safety_level_is_flat() {
    for (fs, os) in (0..=4).flat_map(|os| [(44100.0f64, os), (48000.0, os), (96000.0, os)]) {
        for (i, hz) in [50.0, 200.0, 1000.0, 3000.0, 6000.0, 10000.0, 15000.0, 18000.0].into_iter().enumerate() {
            let n = fs as usize / 2;
            let mut d = Dsp::new(fs as f32);
            let through = [Through::Stereo, Through::Mid, Through::Side][i % 3];
            d.set(&mix(Settings { harm: Some(0), xo: [[60.0, 1000.0], [250.0, 2500.0], [1000.0, 10000.0]][(i + os) % 3], through, os, ..bands(Shape::Tube(2), 0.0, 0.0) }, 0.0));
            d.reset();
            let mut l: Vec<f32> = (0..2 * n).map(|i| (0.1 * (2.0 * PI * hz * i as f64 / fs).sin()) as f32).collect();
            let mut r: Vec<f32> = l.iter().map(|v| 0.3 * v).collect();
            d.process(&mut l, &mut r);
            for (out, was) in [(&l, 0.1), (&r, 0.03)] {
                let (mut re, mut im) = (0.0, 0.0);
                for (i, v) in out[n..].iter().enumerate() { let p = 2.0 * PI * hz * i as f64 / fs; re += *v as f64 * p.cos(); im += *v as f64 * p.sin(); }
                let off = db((re * re + im * im).sqrt() * 2.0 / was / n as f64);
                assert!(off.abs() < 0.01, "{hz} Hz at {fs}, {}x, {through:?}: {off:+.3} dB", 1 << os);
            }
        }
    }
}

// The gain limit: gain stays at 0 dB or below and B-Mode makes all the room it can need, so nothing reaches the last limiter.
#[test]
fn gain_limit_needs_no_limiter() {
    for gain_db in [20.0, -6.0] {
        let mut d = Dsp::new(48000.0);
        d.set(&Settings { gain_db, bmode: true, bmode_hz: 60.0, guard: Guard::Cap, ..Settings::default() });
        d.reset();
        let clean: Vec<f32> = (0..96000).map(|i| (2.0 * PI * 30.0 * i as f64 / 48000.0).sin() as f32).collect();
        let (mut l, mut r) = (clean.clone(), clean);
        d.process(&mut l, &mut r);
        let peak = l[48000..].iter().fold(0f32, |m, v| m.max(v.abs())) as f64;
        assert!(db(peak) < gain_db.min(0.0) as f64 && db(peak) > gain_db.min(0.0) as f64 - 2.0 && d.guard_db() == 0.0, "{gain_db}: {:.2}", db(peak));
    }
}

// Loudness (ITU-R BS.1770's weighting at 48 kHz, one channel, no gate) in dB, and the peak, of one second after one.
fn loudness(x: &[f32]) -> (f64, f64) {
    let (mut a, mut b) = ([0.0f64; 4], [0.0f64; 4]);
    let (mut sum, mut peak) = (0.0, 0.0f64);
    for (i, &v) in x.iter().enumerate() {
        let u = v as f64;
        let y = 1.53512485958697 * u - 2.69169618940638 * a[0] + 1.19839281085285 * a[1] + 1.69065929318241 * a[2] - 0.73248077421585 * a[3];
        a = [u, a[0], y, a[2]];
        let z = y - 2.0 * b[0] + b[1] + 1.99004745483398 * b[2] - 0.99007225036621 * b[3];
        b = [y, b[0], z, b[2]];
        if i >= 48000 { sum += z * z; peak = peak.max(u.abs()) }
    }
    (10.0 * (sum / (x.len() - 48000) as f64).log10(), db(peak))
}

// Pink noise, about as music spreads over the pitches, at `rms` dBFS, peaks held to full scale.
fn pink(rms: f64) -> Vec<f32> {
    let (mut seed, mut b) = (0x2545F4914F6CDD1Du64, [0.0f64; 3]);
    let x: Vec<f64> = (0..4 * 48000).map(|_| {
        let w: f64 = (0..12).map(|_| { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; (seed >> 11) as f64 / (1u64 << 53) as f64 }).sum::<f64>() - 6.0;
        b = [0.99765 * b[0] + 0.0990460 * w, 0.963 * b[1] + 0.2965164 * w, 0.57 * b[2] + 1.0526913 * w];
        b[0] + b[1] + b[2] + 0.1848 * w
    }).collect();
    let now = (x.iter().map(|v| v * v).sum::<f64>() / x.len() as f64).sqrt();
    x.iter().map(|v| (v / now * 10f64.powf(rms / 20.0)).clamp(-1.0, 1.0) as f32).collect()
}

// How much louder the Saturator with one shape in every band is than the clean sound, in dB, and the peak in dBFS.
fn sat_loudness(sat: Sat, drive_db: f32, mix: f32, rms: f64) -> (f64, f64) {
    let clean = pink(rms);
    let mut d = Dsp::new(48000.0);
    d.set(&Settings { os: 3, ..bands(Shape::Sat(sat), drive_db, mix) });
    d.reset();
    let (mut l, mut r) = (clean.clone(), clean.clone());
    d.process(&mut l, &mut r);
    let (now, peak) = loudness(&l);
    (now - loudness(&clean).0, peak)
}

// Drive and Mix change the sound, not how loud it is, at a usual mastered level; and peaks stay under full scale.
#[test]
fn safety_saturators_keep_their_loudness() {
    let mut bad = vec![];
    for (name, sat) in SATS { for drive in [0.0, 6.0, 12.0] { for mix in [0.5, 1.0] {
        let (off, peak) = sat_loudness(sat, drive, mix, -14.0);
        if off.abs() > LOUDNESS_MAX_DB || peak > 0.0 { bad.push(format!("{name} +{drive} dB, mix {mix}: {off:+.2} dB, peak {peak:.1}")) }
    } } }
    assert!(bad.is_empty(), "{bad:#?}");
}

#[test]
#[ignore]
fn loudness_table() {
    println!("| Drive | Mix | quiet, -24 dBFS | usual, -14 | loud, -8 | highest peak |\n|---|---|---|---|---|---|");
    for (name, sat) in SATS { for drive in [0.0, 6.0, 12.0] { for mix in [0.5, 1.0] {
        let v = [-24.0, -14.0, -8.0].map(|rms| sat_loudness(sat, drive, mix, rms));
        println!("| {name} +{drive} dB | {:.0}% | {:+.1} | {:+.1} | {:+.1} | {:.1} |", mix * 100.0, v[0].0, v[1].0, v[2].0, v.iter().fold(-99f64, |m, x| m.max(x.1)));
    } } }
}
