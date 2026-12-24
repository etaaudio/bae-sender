// SPDX-License-Identifier: MPL-2.0
// Aliasing: harmonics above half the rate that fold back into hearing as tones that aren't in the music. A full-scale
// tone goes through each style at full drive; whatever comes out between 20 Hz and 20 kHz that isn't one of its
// harmonics (or within 100 Hz of one) is counted, the loudest one, in dBFS.
// The tables in docs/sound-checks.md:  cargo test --release alias_table -- --ignored --nocapture
use crate::dsp::{Dsp, Harm, Sat, Settings};
use crate::safety::styles;
use std::f64::consts::PI;

// dBFS at the oversampling Auto picks. Full drive is a saturator at +24 dB, all but a square wave.
pub const ALIAS_MAX_DB: f64 = -57.0;
pub const ALIAS_MAX_12_DB: f64 = -70.0; // saturators at +12 dB, and the tubes

fn fft(re: &mut [f64], im: &mut [f64]) {
    let n = re.len();
    let mut j = 0;
    for i in 1..n {
        let mut b = n >> 1;
        while j & b != 0 { j ^= b; b >>= 1 }
        j |= b;
        if i < j { re.swap(i, j); im.swap(i, j) }
    }
    let mut len = 2;
    while len <= n {
        let w = -2.0 * PI / len as f64;
        for k in 0..len / 2 {
            let (s, c) = (w * k as f64).sin_cos();
            for a in (k..n).step_by(len) {
                let b = a + len / 2;
                let (r, i) = (re[b] * c - im[b] * s, re[b] * s + im[b] * c);
                (re[b], im[b]) = (re[a] - r, im[a] - i);
                re[a] += r;
                im[a] += i;
            }
        }
        len <<= 1;
    }
}

// The loudest thing between 20 Hz and 20 kHz that isn't a harmonic of the tone (near `hz`), dBFS and Hz.
pub fn worst(fs: f32, s: &Settings, hz: f64, amp: f64) -> (f64, f64) {
    let n = 1 << (14 + (fs / 47000.0).log2().floor() as u32); // about 3 Hz a bin at every rate
    let bin = ((hz * n as f64 / fs as f64) as usize) | 1; // odd: only every n-th harmonic folds onto another
    let mut d = Dsp::new(fs);
    d.set(s);
    d.reset();
    let mut l: Vec<f32> = (0..3 * n).map(|i| (amp * (2.0 * PI * ((bin * i) % n) as f64 / n as f64).sin()) as f32).collect();
    let mut r = l.clone();
    d.process(&mut l, &mut r);
    let mut re: Vec<f64> = l[2 * n..].iter().enumerate().map(|(i, &v)| { // Blackman-Harris: settling can't leak across
        let p = 2.0 * PI * i as f64 / n as f64;
        v as f64 * (0.35875 - 0.48829 * p.cos() + 0.14128 * (2.0 * p).cos() - 0.01168 * (3.0 * p).cos()) / 0.35875
    }).collect();
    let mut im = vec![0.0; n];
    fft(&mut re, &mut im);
    let at = |f: f64| (f * n as f64 / fs as f64) as usize;
    let near = at(100.0); // beside a harmonic it's the clip guard's level moving (hundredths of a dB), not aliasing
    let mut top = (0.0f64, 0);
    for k in at(20.0).max(5)..at(20000.0).min(n / 2) {
        let off = k % bin;
        if off.min(bin - off) < near { continue }
        let a = 2.0 * re[k].hypot(im[k]) / n as f64;
        if a > top.0 { top = (a, k) }
    }
    (20.0 * (top.0 + 1e-12).log10(), top.1 as f64 * fs as f64 / n as f64)
}

const TONES: [f64; 6] = [3000.0, 5000.0, 7000.0, 10000.0, 15000.0, 19000.0];

fn full(harm: Harm, os: usize) -> Settings {
    Settings { harm, os, drive_db: if matches!(harm, Harm::Sat(_)) { 24.0 } else { 5.0 }, hp_hz: 150.0, levels: [-20.0; 5], ..Settings::default() }
}

fn over_tones(fs: f32, s: &Settings) -> f64 { TONES.iter().map(|&t| worst(fs, s, t, 0.9).0).fold(-240.0, f64::max) }

#[test]
fn alias_stays_under_the_limit() {
    let bad: Vec<String> = std::thread::scope(|on| {
        let each: Vec<_> = styles().into_iter().map(|(name, harm)| on.spawn(move || {
            let mut bad = vec![];
            for fs in [44100.0, 48000.0, 96000.0, 192000.0, 384000.0] {
                let s = full(harm, crate::os_for_rate(fs));
                for (s, max) in [(s, if matches!(harm, Harm::Sat(_)) { ALIAS_MAX_DB } else { ALIAS_MAX_12_DB }), (Settings { drive_db: s.drive_db.min(12.0), ..s }, ALIAS_MAX_12_DB)] {
                    for t in TONES {
                        let (a, f) = worst(fs, &s, t, 0.9);
                        if a > max { bad.push(format!("{name} +{} dB at {fs}: {t} Hz makes {f:.0} Hz at {a:.1} dBFS", s.drive_db)) }
                    }
                }
            }
            bad
        })).collect();
        each.into_iter().flat_map(|h| h.join().unwrap()).collect()
    });
    assert!(bad.is_empty(), "{} over:\n{}", bad.len(), bad.join("\n"));
}

#[test]
#[ignore]
fn alias_table() {
    let rows: Vec<String> = std::thread::scope(|on| {
        let mut each = vec![];
        for fs in [44100.0f32, 48000.0, 96000.0, 192000.0, 384000.0, 768000.0] {
            for os in 0..=4 {
                if fs * (1 << os) as f32 > 1_600_000.0 { continue }
                each.push(on.spawn(move || {
                    let v: Vec<String> = styles().into_iter().skip(1).map(|(_, h)| format!("{:.0}", over_tones(fs, &full(h, os)))).collect();
                    format!("| {} kHz | {}x{} | {} |", fs / 1000.0, 1 << os, if crate::os_for_rate(fs) == os { " (Auto)" } else { "" }, v.join(" | "))
                }));
            }
        }
        each.into_iter().map(|h| h.join().unwrap()).collect()
    });
    println!("| Rate | Oversampling | {} |", styles().into_iter().skip(1).map(|s| s.0).collect::<Vec<_>>().join(" | "));
    rows.iter().for_each(|r| println!("{r}"));
    let g = Settings { gain_db: 20.0, os: crate::os_for_rate(48000.0), ..Settings::default() };
    println!("clip guard alone, gain +20 dB, 48 kHz: {:.0}", over_tones(48000.0, &g));
    let s = Settings { drive_db: 12.0, ..full(Harm::Sat(Sat::Hard), crate::os_for_rate(48000.0)) };
    println!("Hard at +12 dB, 48 kHz, Auto: {:.0}", over_tones(48000.0, &s));
}
