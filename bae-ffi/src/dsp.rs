// SPDX-License-Identifier: MPL-2.0
// BAE. Copyright (C) 2026 ETA Audio LLC.
//
// Copied from bae-vst v0.1.0 (commit 2a6eefd858fb9b8553c65f977f18617b11f4201e). eta-bae owns this copy;
// carry sound fixes across by hand. Recorded changes from the original:
//   1. this header;
//   2. pub fn guard_db(), the peak guard's current gain reduction in dB;
//   3. safe output: NoRumble after Harmonics and after the clip guard, Limiter at the very end;
//   4. every change glides: a new Harmonics curve fades in over the old one, B-Mode's modes and
//      level and the crossfeed's amounts move over milliseconds. src/safety.rs checks 3 and 4;
//   5. less aliasing: curves are averaged between samples (Table::between), and the clip guard's second
//      clip at the base rate is gone (Limiter does its work). src/alias.rs checks it;
//   6. BAE for Chrome 5.3's chain: the saturators are a stage of their own in three bands, the stages run in any
//      order, the clip guard can be a gain limit instead. Custom harmonics are gone.
//
// dsp.rs: the extension's Tone chain (page.js buildChain/tune), sample by sample, no host types.
// Harmonics, the Saturator and the clip guard's soft clip run oversampled, 1x to 16x, through cascaded
// polyphase IIR half-band filters (near-zero latency, so nothing is reported to the host).

use crate::conv::{Conv, Ir, Shaping};
use std::f64::consts::PI;

pub const N: usize = 4097; // points per curve, as in tube.js
const SPAN: f32 = 2.0; // tube.js TUBE_SPAN, checked by tools/gen-curves.mjs
const CURVES: &[u8] = include_bytes!("curves.bin");
const BEEF_OVER_DB: f32 = 2.0;
const GUARD_RATIO: f32 = 20.0;
const GUARD_CEILING_DB: f32 = -0.3;
const RUMBLE_HZ: f64 = 20.0;
const FADE_S: f32 = 0.03; // stage on/off fade, as the extension's glide
const MAX_OS: usize = 4; // log2: 16x

#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Sat { Soft, Hard, Asym, Gentle }

#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Shape { Off, Tube(usize), Sat(Sat) } // Tube: index into curves.bin (300B, 845, 6SN7, 12AU7, tape, vinyl)

// One of the Saturator's bands.
#[derive(Clone, Copy, PartialEq, Debug)]
pub struct Band { pub shape: Shape, pub drive_db: f32, pub mix: f32 }

// What goes through the Saturator's bands: left and right, or only the mid (L+R) or side (L-R), the other passing clean.
#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Through { Stereo, Mid, Side }

#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Guard { Off, Limiter, Cap } // Cap: no limiter, but gain and B-Mode stay where nothing can clip

// The stages, in page.js's order.
#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Stage { Beef, Tube, Sat, Feed, Conv, Pad, Guard }
pub const STAGES: [Stage; 7] = [Stage::Beef, Stage::Tube, Stage::Sat, Stage::Feed, Stage::Conv, Stage::Pad, Stage::Guard];

#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Feed { Off, Light, Medium, Strong, Custom, Mono, Resistor }

#[derive(Clone, Copy, PartialEq, Debug)]
pub struct Settings {
    pub gain_db: f32,
    pub bmode: bool,
    pub bmode_hz: f32,
    pub bmode_db: f32,
    // B-Mode's second mode: a peaking filter (a notch when it cuts), with its own centre, gain and Q.
    pub bell: bool,
    pub bell_hz: f32, // 10..40000, held below 0.45 of the rate
    pub bell_db: f32, // -10..10
    pub bell_q: f32,  // 0.1..20
    pub harm: Option<usize>, // the tube, as Shape::Tube
    pub drive_db: f32,       // 0..12
    pub mix: f32,            // 0..1
    pub sat: bool,
    pub bands: [Band; 3], // bass, mid, treble
    pub xo: [f32; 2],     // the crossovers between them, Hz
    pub through: Through,
    pub feed: Feed,
    pub feed_db: f32,
    pub feed_hz: f32,
    pub feed_us: f32,
    pub feed_res: f32,
    pub feed_src: f32,
    pub conv: bool, // only with a response: Dsp::load
    pub conv_mix: f32,  // 0..1
    pub conv_trim: f32, // dB on the wet sound, -24..12
    pub guard: Guard,
    pub order: [Stage; 7],
    pub os: usize, // log2 of the oversampling factor, 0..=4
}

impl Default for Settings {
    fn default() -> Self {
        Settings {
            gain_db: 0.0, bmode: false, bmode_hz: 20.0, bmode_db: 12.0,
            bell: false, bell_hz: 1000.0, bell_db: -6.0, bell_q: 2.0,
            harm: None, drive_db: 0.0, mix: 1.0,
            sat: false, bands: [Band { shape: Shape::Sat(Sat::Asym), drive_db: 6.0, mix: 1.0 }, Band { shape: Shape::Sat(Sat::Soft), drive_db: 3.0, mix: 1.0 },
                Band { shape: Shape::Off, drive_db: 0.0, mix: 1.0 }], xo: [250.0, 2500.0], through: Through::Stereo,
            feed: Feed::Off, feed_db: 6.0, feed_hz: 700.0, feed_us: 280.0, feed_res: 6.0, feed_src: 0.0, conv: false, conv_mix: 1.0, conv_trim: 0.0,
            guard: Guard::Limiter, order: STAGES, os: 2,
        }
    }
}

// ---- curves -------------------------------------------------------------------------------

fn tube_point(tube: usize, i: usize) -> f32 {
    let at = (tube * N + i) * 4;
    f32::from_le_bytes(CURVES[at..at + 4].try_into().unwrap())
}

// harmonics.js saturatorCurve: drive built in, over its own peak.
fn saturator(sat: Sat, x: f64) -> f64 {
    match sat {
        Sat::Soft => x.tanh(),
        Sat::Hard => x.clamp(-1.0, 1.0),
        Sat::Asym => (x + 0.35).tanh() - 0.35f64.tanh(),
        Sat::Gentle => if x.abs() >= 1.5 { x.signum() } else { x - 4.0 * x * x * x / 27.0 },
    }
}

fn saturator_curve(sat: Sat, drive_db: f32, y: &mut [f32]) {
    let f = |x: f64| saturator(sat, x);
    let k = 10f64.powf(drive_db as f64 / 20.0);
    let peak = f(k).abs().max(f(-k).abs());
    for (i, out) in y.iter_mut().enumerate() {
        *out = (f(k * SPAN as f64 * (2.0 * i as f64 / (N - 1) as f64 - 1.0)) / peak) as f32;
    }
}

// harmonics.js satMakeup: the gain that keeps a saturator as loud as the clean sound, whatever the drive and mix.
// Worked out once from the curve, not from the music: noise at -16 dBFS RMS, music mastered to a usual -14
// without its bass (which stays clean), comes out as strong as it went in (without its DC, which is taken out later).
fn saturator_makeup(sat: Sat, drive_db: f32, mix: f32) -> f64 {
    let k = 10f64.powf(drive_db as f64 / 20.0);
    let f = |x: f64| saturator(sat, x);
    let peak = f(k).abs().max(f(-k).abs());
    let (sigma, m) = (10f64.powf(-16.0 / 20.0), mix as f64);
    let (mut w, mut mean, mut power) = (0.0, 0.0, 0.0);
    for i in -400..=400 {
        let z = i as f64 / 100.0;
        let p = (-z * z / 2.0).exp();
        let y = m * f(k * sigma * z) / peak + (1.0 - m) * sigma * z;
        w += p;
        mean += p * y;
        power += p * y * y;
    }
    sigma / (power / w - (mean / w).powi(2)).sqrt()
}

// harmonics.js bandCurve: a band's shape over -SPAN..SPAN, its drive and mix in it, so there is no dry path to comb against.
pub fn band_curve(band: &Band, y: &mut [f32]) {
    let x = |i: usize| SPAN * (2.0 * i as f32 / (N - 1) as f32 - 1.0);
    let mut g = 1.0;
    match band.shape {
        Shape::Off => { y.iter_mut().enumerate().for_each(|(i, v)| *v = x(i)); return }
        Shape::Sat(sat) => {
            saturator_curve(sat, band.drive_db, y);
            g = saturator_makeup(sat, band.drive_db, band.mix) as f32;
        }
        Shape::Tube(t) => { // gain k into the curve, held past its ends, 1/k after
            let k = 10f32.powf(band.drive_db / 20.0);
            for (i, v) in y.iter_mut().enumerate() {
                let at = ((k * x(i) / SPAN + 1.0) / 2.0 * (N - 1) as f32).clamp(0.0, (N - 1) as f32);
                let j = (at as usize).min(N - 2);
                *v = (tube_point(t, j) + (tube_point(t, j + 1) - tube_point(t, j)) * (at - j as f32)) / k;
            }
        }
    }
    y.iter_mut().enumerate().for_each(|(i, v)| *v = g * (band.mix * *v + (1.0 - band.mix) * x(i)));
}

// page.js SOFT_CLIP: straight to -1.5 dB, then bends towards the ceiling; input -4..4.
fn soft_clip_curve(y: &mut [f32]) {
    let knee = 10f32.powf(-1.5 / 20.0);
    let top = 10f32.powf(GUARD_CEILING_DB / 20.0);
    for (i, out) in y.iter_mut().enumerate() {
        let x = 4.0 * (2.0 * i as f32 / (N - 1) as f32 - 1.0);
        let a = x.abs();
        *out = if a <= knee { x } else { x.signum() * (knee + (top - knee) * ((a - knee) / (top - knee)).tanh()) };
    }
}

// A WaveShaperNode's table: u in -1..1 across it, clamped at the ends, linear between points. With its integral,
// so a curve can be averaged over the line from one sample to the next instead of read at each: what would fold
// back from around the sample rate mostly cancels (first-order antiderivative antialiasing).
struct Table { y: Vec<f32>, area: Vec<f64> } // area: the integral up to each point, in points

impl Table {
    fn new() -> Self { Table { y: vec![0.0; N], area: vec![0.0; N] } }
    // After `y` changes.
    fn integrate(&mut self) {
        for i in 1..N { self.area[i] = self.area[i - 1] + 0.5 * (self.y[i - 1] as f64 + self.y[i] as f64) }
    }
    #[inline]
    fn at(&self, v: f64) -> f64 {
        if v <= 0.0 { return self.y[0] as f64 }
        if v >= (N - 1) as f64 { return self.y[N - 1] as f64 }
        let i = v as usize;
        let (a, b) = (self.y[i] as f64, self.y[i + 1] as f64);
        a + (v - i as f64) * (b - a)
    }
    #[inline]
    fn upto(&self, v: f64) -> f64 {
        if v <= 0.0 { return v * self.y[0] as f64 }
        let i = v as usize;
        if i >= N - 1 { return self.area[N - 1] + (v - (N - 1) as f64) * self.y[N - 1] as f64 }
        let (a, b, t) = (self.y[i] as f64, self.y[i + 1] as f64, v - i as f64);
        self.area[i] + t * (a + 0.5 * t * (b - a))
    }
    // The curve at u, for a sound that was at u0 a sample ago. Only what the curve adds (it less a straight line of
    // slope `line`) is averaged, so the sound itself isn't dulled or moved in time.
    #[inline]
    fn between(&self, u0: f32, u: f32, line: f32) -> f32 {
        const HALF: f64 = 0.5 * (N - 1) as f64;
        let (v0, v) = ((u0 as f64 + 1.0) * HALF, (u as f64 + 1.0) * HALF);
        let d = v - v0;
        let y = if d.abs() < 1e-3 { self.at(0.5 * (v + v0)) } else { (self.upto(v) - self.upto(v0)) / d };
        (y + 0.5 * (u as f64 - u0 as f64) * line as f64) as f32
    }
}

// ---- oversampling -------------------------------------------------------------------------

// Polyphase IIR half-band coefficients (Laurent de Soras' hiir design: elliptic, two allpass paths).
fn halfband_coefs(attenuation_db: f64, transition: f64) -> Vec<f32> {
    let mut k = ((1.0 - transition * 2.0) * PI / 4.0).tan();
    k *= k;
    let kk = (1.0 - k * k).powf(0.25);
    let e = 0.5 * (1.0 - kk) / (1.0 + kk);
    let e4 = e.powi(4);
    let q = e * (1.0 + e4 * (2.0 + e4 * (15.0 + 150.0 * e4)));
    let a = 10f64.powf(-attenuation_db / 10.0);
    let a = a / (1.0 - a);
    let mut order = ((a * a / 16.0).ln() / q.ln()).ceil() as usize;
    if order % 2 == 0 { order += 1 }
    order = order.max(3);
    (1..=(order - 1) / 2)
        .map(|c| {
            let (mut num, mut i, mut sign) = (0.0, 0.0f64, 1.0);
            loop {
                let term = q.powf(i * (i + 1.0)) * ((i * 2.0 + 1.0) * c as f64 * PI / order as f64).sin() * sign;
                num += term;
                sign = -sign;
                i += 1.0;
                if term.abs() <= 1e-100 { break }
            }
            let (mut den, mut i, mut sign) = (0.0, 1.0f64, -1.0);
            loop {
                let term = q.powf(i * i) * (i * 2.0 * c as f64 * PI / order as f64).cos() * sign;
                den += term;
                sign = -sign;
                i += 1.0;
                if term.abs() <= 1e-100 { break }
            }
            let ww = num * q.powf(0.25) / (den + 0.5);
            let ww2 = ww * ww;
            let x = ((1.0 - ww2 * k) * (1.0 - ww2 / k)).sqrt() / (1.0 + ww2);
            ((1.0 - x) / (1.0 + x)) as f32
        })
        .collect()
}

type St = [f32; 2]; // left and right side by side: two independent chains the CPU runs at once

// One allpass section on both channels: y = c (x - y1) + x1.
#[inline(always)]
fn section(s: &mut St, c: f32, x1: &mut St, y1: &mut St) {
    for ch in 0..2 {
        let y = (s[ch] - y1[ch]) * c + x1[ch];
        x1[ch] = s[ch];
        y1[ch] = y;
        s[ch] = y;
    }
}

#[derive(Clone)]
struct Halfband { c: Vec<f32>, ux: Vec<St>, uy: Vec<St>, dx: Vec<St>, dy: Vec<St> }

impl Halfband {
    fn new(c: Vec<f32>) -> Self {
        let z = vec![[0.0; 2]; c.len()];
        Halfband { c, ux: z.clone(), uy: z.clone(), dx: z.clone(), dy: z }
    }
    fn reset(&mut self) {
        for v in [&mut self.ux, &mut self.uy, &mut self.dx, &mut self.dy] { v.fill([0.0; 2]) }
    }
    // Both paths per step too: even coefficients on path a, odd on b (hiir's layout).
    #[inline]
    fn up(&mut self, x: St) -> (St, St) {
        let (mut a, mut b) = (x, x);
        let n = self.c.len();
        let mut i = 0;
        while i + 1 < n {
            section(&mut a, self.c[i], &mut self.ux[i], &mut self.uy[i]);
            section(&mut b, self.c[i + 1], &mut self.ux[i + 1], &mut self.uy[i + 1]);
            i += 2;
        }
        if i < n { section(&mut a, self.c[i], &mut self.ux[i], &mut self.uy[i]) }
        (a, b)
    }
    #[inline]
    fn down(&mut self, x0: St, x1: St) -> St {
        let (mut a, mut b) = (x1, x0);
        let n = self.c.len();
        let mut i = 0;
        while i + 1 < n {
            section(&mut a, self.c[i], &mut self.dx[i], &mut self.dy[i]);
            section(&mut b, self.c[i + 1], &mut self.dx[i + 1], &mut self.dy[i + 1]);
            i += 2;
        }
        if i < n { section(&mut a, self.c[i], &mut self.dx[i], &mut self.dy[i]) }
        [0.5 * (a[0] + b[0]), 0.5 * (a[1] + b[1])]
    }
}

// Up to 16x, stereo. The first stage is steep (base rate passband); later ones are relaxed,
// since everything they must reject folds above the base band.
#[derive(Clone)]
struct Oversampler { st: Vec<Halfband> }

impl Oversampler {
    // Steeper at high rates: harmonics fill the band up to its edge there, and what the filter lets by just past it
    // would mix back down. Below, only sound above 20 kHz would gain, for more delay near it.
    fn new(fs: f32) -> Self {
        let first = Halfband::new(halfband_coefs(100.0, if fs < 88_000.0 { 0.04 } else { 0.005 }));
        let rest = Halfband::new(halfband_coefs(100.0, 0.1));
        Oversampler { st: vec![first, rest.clone(), rest.clone(), rest] }
    }
    fn reset(&mut self) { self.st.iter_mut().for_each(Halfband::reset) }
    // How many samples late low notes come out at 2^k (the filters' delay there), from an impulse. Allocates.
    fn delay(&self, k: usize) -> f64 {
        let mut o = self.clone();
        o.reset();
        let (mut sum, mut at) = (0.0, 0.0);
        for n in 0..4096 {
            let y = o.run([if n == 0 { 1.0 } else { 0.0 }; 2], k, |x| x)[0] as f64;
            sum += y;
            at += y * n as f64;
        }
        at / sum
    }
    // One stereo sample up 2^k times, `f` on each, back down.
    #[inline]
    fn run(&mut self, x: St, k: usize, mut f: impl FnMut(St) -> St) -> St {
        if k == 0 { return f(x) }
        let (mut a, mut b) = ([[0f32; 2]; 1 << MAX_OS], [[0f32; 2]; 1 << MAX_OS]);
        a[0] = x;
        let mut len = 1;
        for s in 0..k {
            for i in 0..len {
                (b[2 * i], b[2 * i + 1]) = self.st[s].up(a[i]);
            }
            len *= 2;
            std::mem::swap(&mut a, &mut b);
        }
        for v in &mut a[..len] { *v = f(*v) }
        for s in (0..k).rev() {
            len /= 2;
            for i in 0..len { a[i] = self.st[s].down(a[2 * i], a[2 * i + 1]) }
        }
        a[0]
    }
}

// ---- small pieces -------------------------------------------------------------------------

// page.js beefShelf: first-order shelf, exactly `db` at `hz`, levelling off BEEF_OVER_DB further down.
fn shelf_coefs(fs: f64, hz: f64, db: f64) -> ([f64; 3], [f64; 3]) {
    let amount = db.abs();
    let top = 10f64.powf((amount + BEEF_OVER_DB as f64) / 20.0);
    let at = 10f64.powf(amount / 10.0);
    let pole = hz * ((at - 1.0) / (top * top - at)).sqrt();
    let kp = (PI * pole / fs).tan();
    let kz = (PI * pole * top / fs).tan();
    let (lift, flat) = ([1.0 + kz, kz - 1.0, 0.0], [1.0 + kp, kp - 1.0, 0.0]);
    if db > 0.0 { (lift, flat) } else { (flat, lift) }
}

// Audio EQ cookbook peaking filter: `db` at `hz`, its width set by q (bandwidth hz / q).
fn bell_coefs(fs: f64, hz: f64, db: f64, q: f64) -> ([f64; 3], [f64; 3]) {
    let a = 10f64.powf(db / 40.0);
    let w = 2.0 * PI * hz / fs;
    let alpha = w.sin() / (2.0 * q);
    let c = w.cos();
    ([1.0 + alpha * a, -2.0 * c, 1.0 - alpha * a], [1.0 + alpha / a, -2.0 * c, 1.0 - alpha / a])
}

// A biquad (or first order: b2 = a2 = 0) in f64, transposed direct form II. f64: a 10 Hz notch at a 768 kHz
// processing rate has poles a hair from 1, which f32 can't place or run cleanly. New coefficients glide in: all
// in-between ones are stable too (a biquad's stable a1, a2 are a triangle, with nothing outside between two in it).
#[derive(Clone, Copy, Default)]
struct Bq64 { c: [f64; 5], to: [f64; 5], left: u32, z1: f64, z2: f64 }

impl Bq64 {
    fn set(&mut self, b: [f64; 3], a: [f64; 3]) {
        self.to = [b[0] / a[0], b[1] / a[0], b[2] / a[0], a[1] / a[0], a[2] / a[0]];
        self.c = self.to;
        self.left = 0;
    }
    // Over `n` samples instead, if the filter is in use.
    fn glide(&mut self, b: [f64; 3], a: [f64; 3], n: u32) {
        if self.z1 == 0.0 && self.z2 == 0.0 { return self.set(b, a) }
        let was = (self.c, self.to, self.left);
        self.set(b, a);
        if self.to == was.1 { (self.c, _, self.left) = was } else { self.c = was.0; self.left = n }
    }
    fn reset(&mut self) { (self.z1, self.z2, self.c, self.left) = (0.0, 0.0, self.to, 0) }
    #[inline]
    fn run(&mut self, x: f32) -> f32 { self.run64(x as f64) as f32 }
    #[inline]
    fn run64(&mut self, x: f64) -> f64 {
        if self.left > 0 {
            for (c, to) in self.c.iter_mut().zip(self.to) { *c += (to - *c) / self.left as f64 }
            self.left -= 1;
        }
        let [b0, b1, b2, a1, a2] = self.c;
        let y = b0 * x + self.z1;
        self.z1 = b1 * x - a1 * y + self.z2;
        self.z2 = b2 * x - a2 * y;
        y
    }
}

// Audio EQ cookbook low-pass or high-pass, Q 1/sqrt(2) (page.js: Q -3.0103 dB).
fn pass_coefs(fs: f64, hz: f64, high: bool) -> ([f64; 3], [f64; 3]) {
    let w = 2.0 * PI * hz / fs;
    let alpha = w.sin() / (2.0 * std::f64::consts::FRAC_1_SQRT_2);
    let c = w.cos();
    let b = if high { (1.0 + c) / 2.0 } else { (1.0 - c) / 2.0 };
    ([b, if high { -2.0 * b } else { 2.0 * b }, b], [1.0 + alpha, -2.0 * c, 1.0 - alpha])
}

// A curve that bends one side of the wave more than the other makes DC, and the difference between two
// notes, which can lie below hearing: both can make an amp protect itself. A 6th-order high-pass at 20 Hz
// (Chrome's is 4th: there is no +20 dB of gain after it).
// After Harmonics and the Saturator it takes the whole stage: only what the stage added, and the filter's turn of phase at 50 Hz would
// change how loud driven bass is. The clip guard adds little, so there it's only that, and no peak moves.
#[derive(Clone, Copy)]
struct NoRumble([[Bq64; 3]; 2]);

impl NoRumble {
    fn new(fs: f32) -> Self {
        let w = 2.0 * PI * RUMBLE_HZ / fs as f64;
        let c = w.cos();
        let f = [0.517638090205041, std::f64::consts::FRAC_1_SQRT_2, 1.931851652578137].map(|q| { // Butterworth's three pairs
            let alpha = w.sin() / (2.0 * q);
            let mut f = Bq64::default();
            f.set([(1.0 + c) / 2.0, -(1.0 + c), (1.0 + c) / 2.0], [1.0 + alpha, -2.0 * c, 1.0 - alpha]);
            f
        });
        NoRumble([f; 2])
    }
    fn reset(&mut self) { self.0.iter_mut().flatten().for_each(Bq64::reset) }
    #[inline]
    fn run(&mut self, ch: usize, x: f64) -> f32 {
        self.0[ch].iter_mut().fold(x, |x, f| f.run64(x)) as f32
    }
}

// The last thing before the output: nothing over full scale leaves, whatever the settings (what does is cut flat
// further on, and a lopsided wave cut flat is DC). Turns down at once, holds for 0.2 s so the
// level does not wobble with the wave or a slow beat, then lets go. At or under full scale it changes nothing
// (with the clip guard on, its ceiling).
struct Limiter { g: f32, hold: u32, hold_for: u32, rel: f32 }

impl Limiter {
    fn new(fs: f32) -> Self { Limiter { g: 1.0, hold: 0, hold_for: (0.2 * fs) as u32, rel: 1.0 - (-1.0 / (0.3 * fs)).exp() } }
    #[inline]
    fn run(&mut self, x: f32, y: f32, top: f32) -> (f32, f32) {
        let peak = x.abs().max(y.abs());
        if peak * self.g > top {
            self.g = top / peak;
            self.hold = self.hold_for;
        } else if self.hold > 0 {
            self.hold -= 1;
        } else if self.g < 1.0 {
            self.g += (1.0 - self.g) * self.rel;
            if self.g > 0.99999 { self.g = 1.0 }
        }
        if self.g == 1.0 { (x, y) } else { ((x * self.g).clamp(-top, top), (y * self.g).clamp(-top, top)) }
    }
}

#[derive(Clone, Copy)]
struct Fade { w: f32, on: bool, step: f32 }

impl Fade {
    #[inline]
    fn idle(&self) -> bool { !self.on && self.w == 0.0 }
    #[inline]
    fn tick(&mut self) -> f32 {
        self.w = if self.on { (self.w + self.step).min(1.0) } else { (self.w - self.step).max(0.0) };
        self.w
    }
}

// A curve in use: the sound times drive_in goes in, what comes out is times makeup. A straight one isn't run.
struct Curve { table: Table, drive_in: f32, makeup: f32, line: bool }

// Harmonics' curve or a Saturator band's, and the one before it while a new one fades in over it.
struct Shaper { now: Curve, old: Curve, swap: Fade, key: Option<Band>, was: St } // was: the sound a sample ago

impl Shaper {
    fn new(fade: Fade) -> Self {
        let c = || Curve { table: Table::new(), drive_in: 1.0 / SPAN, makeup: 1.0, line: true };
        Shaper { now: c(), old: c(), swap: Fade { on: true, w: 1.0, ..fade }, key: None, was: [0.0; 2] }
    }
    fn fading(&self) -> bool { self.swap.w < 1.0 }
    // Heads for `band`: at once if the stage is silent. `whole`: a tube reads its table directly, drive ahead of it.
    fn aim(&mut self, band: Band, whole: bool, heard: bool) {
        if self.key == Some(band) { return }
        std::mem::swap(&mut self.now, &mut self.old);
        let k = if whole { 10f32.powf(band.drive_db / 20.0) } else { 1.0 };
        self.now.drive_in = k / SPAN;
        self.now.makeup = 1.0 / k;
        self.now.line = band.shape == Shape::Off;
        band_curve(&Band { drive_db: if whole { 0.0 } else { band.drive_db }, ..band }, &mut self.now.table.y);
        self.now.table.integrate();
        self.key = Some(band);
        self.swap.w = if heard { 0.0 } else { 1.0 };
    }
    #[inline]
    fn run(&mut self, x: St, n: f32) -> St {
        let was = std::mem::replace(&mut self.was, x);
        let f = |c: &Curve, ch: usize| if c.line { x[ch] } else { c.table.between(was[ch] * c.drive_in, x[ch] * c.drive_in, SPAN) * c.makeup };
        [0, 1].map(|ch| if n >= 1.0 { f(&self.now, ch) } else { let o = f(&self.old, ch); o + n * (f(&self.now, ch) - o) })
    }
}

const RING: usize = 1024; // crossfeed delay line; 700 us fits up to ~1.4 MHz

// ---- the chain ----------------------------------------------------------------------------

pub struct Dsp {
    fs: f32,
    last: Option<Settings>,
    want: Option<Settings>, // the newest settings, while a change of curve is still fading in
    glide: f32,
    os: usize,
    order: [Stage; 7],
    // B-Mode
    bmode: Fade,
    pre: f32,
    pre_to: f32,
    shelf: [Bq64; 2],
    bell: [Bq64; 2],
    use_bell: Fade,
    // Harmonics
    harm: Fade,
    tube: Shaper,
    added: NoRumble,
    hos: Oversampler,
    // Saturator
    sat: Fade,
    bands: [Shaper; 3],
    xo: [[Bq64; 2]; 2], // the low-pass and the high-pass, each per channel
    through: Through,
    sat_added: NoRumble,
    sos: Oversampler,
    // Crossfeed
    feed: Fade,
    direct: f32,
    cross: f32,
    lp_a: f32,
    feed_to: [f32; 4], // direct, cross, lp_a, delay: where they are heading
    lp: [f32; 2],
    ring: [Vec<f32>; 2],
    wpos: usize,
    delay: f32,
    // Convolution
    conv: Option<Box<Conv>>,
    conv_rumble: NoRumble,
    // Gain
    gain: f32,
    gain_to: f32,
    // Clip guard
    guard: Fade,
    clip: Table,
    clip_was: St, // its input a sample ago
    gos: Oversampler,
    thr: f32,
    env: f32,
    att: f32,
    rel: f32,
    held: [f32; 2],
    held_for: u32,
    hold: u32,
    slow_g: f32,
    slow_k: f32,
    guarded: NoRumble,
    lag: f64,               // the guard's oversampler is this many samples late: what it's compared with waits as long
    waits: [[f64; 2]; 64],
    wait_at: usize,
    deep: [f64; 2],         // and only its low end counts: a one-pole low-pass
    deep_k: f64,
    limiter: Limiter,
    top: f32, // the clip guard's ceiling
}

impl Dsp {
    pub fn new(fs: f32) -> Self {
        let fade = Fade { w: 0.0, on: false, step: 1.0 / (FADE_S * fs) };
        let mut clip = Table::new();
        soft_clip_curve(&mut clip.y);
        clip.integrate();
        let mut d = Dsp {
            fs, last: None, want: None, glide: 1.0 - (-1.0 / (0.01 * fs)).exp(), os: 2, order: STAGES,
            bmode: fade, pre: 1.0, pre_to: 1.0, shelf: [Bq64::default(); 2], bell: [Bq64::default(); 2], use_bell: fade,
            harm: fade, tube: Shaper::new(fade), added: NoRumble::new(fs), hos: Oversampler::new(fs),
            sat: fade, bands: [0; 3].map(|_| Shaper::new(fade)), xo: [[Bq64::default(); 2]; 2], through: Through::Stereo, sat_added: NoRumble::new(fs), sos: Oversampler::new(fs),
            feed: fade, direct: 1.0, cross: 0.0, lp_a: 0.0, feed_to: [1.0, 0.0, 0.0, 0.0], lp: [0.0; 2],
            ring: [vec![0.0; RING], vec![0.0; RING]], wpos: 0, delay: 0.0,
            conv: None, conv_rumble: NoRumble::new(fs),
            gain: 1.0, gain_to: 1.0,
            guard: fade, clip, clip_was: [0.0; 2], gos: Oversampler::new(fs), thr: 1.0, env: 0.0,
            att: 1.0 - (-1.0 / (0.001 * fs)).exp(), rel: 1.0 - (-1.0 / (0.1 * fs)).exp(),
            held: [0.0; 2], held_for: 0, hold: ((0.0025 * fs) as u32).max(1), slow_g: 1.0, slow_k: 1.0 - (-1.0 / (0.5 * fs)).exp(), guarded: NoRumble::new(fs),
            lag: 0.0, waits: [[0.0; 2]; 64], wait_at: 0, deep: [0.0; 2], deep_k: 1.0 - (-2.0 * PI * 500.0 / fs as f64).exp(), limiter: Limiter::new(fs), top: 10f32.powf(GUARD_CEILING_DB / 20.0),
        };
        d.lag = d.gos.delay(d.os);
        d.set(&Settings::default());
        d
    }

    // eta-bae change 2: the clip guard's current gain reduction in dB (0 when it isn't acting).
    pub fn guard_db(&self) -> f32 { self.env }

    // What only a new Dsp can change without a jump: s with the oversampling, order and mid/side this one runs.
    pub fn as_built(&self, s: Settings) -> Settings { Settings { os: self.os, order: self.order, through: self.through, conv: self.conv.is_some(), ..s } }

    pub fn os(&self) -> usize { self.os }

    // Convolution with `ir`, before it plays: only a new Dsp can take one without a jump.
    pub fn load(&mut self, ir: &Ir, shaping: Shaping) {
        self.conv = Some(Box::new(Conv::new(self.fs as f64, ir, shaping)));
        if let Some(s) = self.last.take() { self.set(&Settings { conv: true, ..s }) }
    }

    // After this many samples of silence Convolution is over too.
    pub fn tail(&self) -> usize { self.conv.as_ref().map_or(0, |c| c.tail()) }

    // A change of curve that can be heard is still fading in.
    fn fading(&self) -> bool { self.harm.w > 0.0 && self.tube.fading() || self.sat.w > 0.0 && self.bands.iter().any(Shaper::fading) }

    pub fn reset(&mut self) {
        let last = self.want.take().or(self.last.take());
        let conv = self.conv.take();
        *self = Dsp::new(self.fs);
        self.conv = conv;
        if let Some(s) = last { self.set(&s) }
        self.snap();
    }

    // Jump every fade and the gain to where it is heading (start of playback: nothing to click).
    fn snap(&mut self) {
        for f in [&mut self.bmode, &mut self.use_bell, &mut self.harm, &mut self.sat, &mut self.feed, &mut self.guard] { f.w = if f.on { 1.0 } else { 0.0 } }
        self.gain = self.gain_to;
        self.pre = self.pre_to;
        if let Some(c) = &mut self.conv { [c.mix, c.trim] = c.to }
        [self.direct, self.cross, self.lp_a, self.delay] = self.feed_to;
    }

    // Cheap unless something changed; a new Harmonics curve costs well under a millisecond.
    pub fn set(&mut self, s: &Settings) {
        if self.last.is_some() && self.fading() { self.want = Some(*s); return } // process() takes it when the last one is in
        self.want = None;
        if self.last == Some(*s) { return }
        let fs = self.fs as f64;
        let soon = (FADE_S * self.fs) as u32;
        if s.os != self.os {
            self.os = s.os.min(MAX_OS);
            self.hos.reset();
            self.sos.reset();
            self.gos.reset();
            self.lag = self.gos.delay(self.os); // only ever before it plays: bae_dsp_set keeps os
        }

        self.order = s.order;
        self.through = s.through;

        // B-Mode, shelf or notch (0 dB is the same as off). A lift lowers the level first by as much,
        // so it can't clip: the shelf still rises BEEF_OVER_DB past it, the notch's peak doesn't.
        let bdb = if s.bell { s.bell_db } else { s.bmode_db };
        let lifts = s.bmode && bdb > 0.0;
        self.bmode.on = s.bmode && bdb != 0.0;
        self.use_bell.on = s.bell;
        if self.bmode.on {
            {
                let (b, a) = bell_coefs(fs, (s.bell_hz as f64).min(0.45 * fs), s.bell_db as f64, s.bell_q as f64);
                self.bell.iter_mut().for_each(|f| f.glide(b, a, soon));
            }
            {   // both run, so either is ready to fade in
                let (b, a) = shelf_coefs(fs, s.bmode_hz as f64, s.bmode_db as f64);
                self.shelf.iter_mut().for_each(|f| f.glide(b, a, soon));
            }
        }
        let past = if lifts && !s.bell { BEEF_OVER_DB } else { 0.0 };
        self.pre_to = if lifts { 10f32.powf(-(bdb + if s.guard == Guard::Cap { past } else { 0.0 }) / 20.0) } else { 1.0 };

        // Harmonics
        let was = std::mem::replace(&mut self.harm.on, s.harm.is_some());
        if self.harm.on && self.harm.w == 0.0 && !was {
            self.hos.reset();
            self.added.reset();
            self.tube.was = [0.0; 2];
        }
        if let Some(t) = s.harm { self.tube.aim(Band { shape: Shape::Tube(t), drive_db: s.drive_db, mix: s.mix }, true, self.harm.w > 0.0) }

        // Saturator
        let was = std::mem::replace(&mut self.sat.on, s.sat);
        if s.sat {
            if self.sat.w == 0.0 && !was {
                self.sos.reset();
                self.sat_added.reset();
                self.xo.iter_mut().flatten().for_each(Bq64::reset);
                self.bands.iter_mut().for_each(|b| b.was = [0.0; 2]);
            }
            for (k, f) in self.xo.iter_mut().enumerate() {
                let (b, a) = pass_coefs(fs * (1 << self.os) as f64, s.xo[k] as f64, k == 1);
                f.iter_mut().for_each(|f| f.glide(b, a, soon << self.os));
            }
            for (now, band) in self.bands.iter_mut().zip(s.bands) { now.aim(band, false, self.sat.w > 0.0) }
        }

        // Crossfeed
        self.feed.on = s.feed != Feed::Off;
        let db = match s.feed {
            Feed::Off => 0.0,
            Feed::Light => 9.5,
            Feed::Medium => 6.0,
            Feed::Strong => 4.5,
            Feed::Custom => s.feed_db,
            Feed::Mono => 0.0,
            Feed::Resistor => 20.0 * (1.0 + 10f32.powf(s.feed_res - s.feed_src)).log10(),
        };
        let amount = 10f32.powf(-db / 20.0);
        let flat = matches!(s.feed, Feed::Mono | Feed::Resistor); // no filter, no delay
        let (hz, us) = if s.feed == Feed::Custom { (s.feed_hz, s.feed_us) } else { (700.0, 280.0) };
        if self.feed.on { // off: fades out as it was
            self.feed_to = [1.0 / (1.0 + amount), amount / (1.0 + amount),
                if flat { 0.0 } else { (-2.0 * std::f32::consts::PI * hz / self.fs).exp() },
                if flat { 0.0 } else { (us * 1e-6 * self.fs).min((RING - 2) as f32) }];
            if self.feed.w == 0.0 { [self.direct, self.cross, self.lp_a, self.delay] = self.feed_to }
        }

        // Convolution
        if let Some(c) = &mut self.conv { c.to = [s.conv_mix, 10f32.powf(s.conv_trim / 20.0)] }

        // Gain
        let gain_db = if s.guard == Guard::Cap { s.gain_db.min(0.0) } else { s.gain_db };
        self.gain_to = 10f32.powf(gain_db / 20.0);

        // Clip guard: on only while something can push peaks past full scale (page.js overshootDb).
        let over = s.gain_db.max(0.0) + past + if self.harm.on { 0.5 } else { 0.0 } + if s.sat { 6.5 } else { 0.0 } + if s.conv { s.conv_trim.max(0.0) } else { 0.0 };
        self.guard.on = s.guard == Guard::Limiter && over > 0.0;
        let slope = 1.0 - 1.0 / GUARD_RATIO;
        self.thr = 10f32.powf((GUARD_CEILING_DB - over / GUARD_RATIO) / slope / 20.0);

        if self.last.is_none() { self.snap() }
        self.last = Some(*s);
    }

    pub fn process(&mut self, left: &mut [f32], right: &mut [f32]) {
        if !self.fading() { if let Some(s) = self.want.take() { self.set(&s) } }
        let k = self.os;
        for (l, r) in left.iter_mut().zip(right.iter_mut()) {
            let (mut x, mut y) = (*l, *r);

            for stage in self.order { match stage {
                Stage::Beef => if !self.bmode.idle() {
                    let (w, n) = (self.bmode.tick(), self.use_bell.tick());
                    self.pre += (self.pre_to - self.pre) * self.glide;
                    let (px, py) = (x * self.pre, y * self.pre);
                    let (sx, sy) = (self.shelf[0].run(px), self.shelf[1].run(py));
                    let (bx, by) = (self.bell[0].run(px), self.bell[1].run(py));
                    x += w * (sx + n * (bx - sx) - x);
                    y += w * (sy + n * (by - sy) - y);
                }
                Stage::Tube => if !self.harm.idle() {
                    let (w, n) = (self.harm.tick(), self.tube.swap.tick());
                    let tube = &mut self.tube;
                    let [a, b] = self.hos.run([x, y], k, |v| tube.run(v, n));
                    let (a, b) = (self.added.run(0, a as f64), self.added.run(1, b as f64));
                    x += w * (a - x);
                    y += w * (b - y);
                }
                // page.js buildBands. The mid is what the crossovers leave over, so unshaped the bands add back to exactly the
                // input. In mid or side only one signal goes through; the other comes along clean, just as late.
                Stage::Sat => if !self.sat.idle() {
                    let w = self.sat.tick();
                    let n = [0, 1, 2].map(|i| self.bands[i].swap.tick());
                    let ([lp, hp], [bass, mid, treble]) = (&mut self.xo, &mut self.bands);
                    let mut split = |v: St| {
                        let lo = [lp[0].run(v[0]), lp[1].run(v[1])];
                        let hi = [hp[0].run(v[0]), hp[1].run(v[1])];
                        let (a, c) = (bass.run(lo, n[0]), treble.run(hi, n[2]));
                        let b = mid.run([v[0] - lo[0] - hi[0], v[1] - lo[1] - hi[1]], n[1]);
                        [a[0] + b[0] + c[0], a[1] + b[1] + c[1]]
                    };
                    let (m, s) = (0.5 * (x + y), 0.5 * (x - y));
                    let [a, b] = match self.through {
                        Through::Stereo => self.sos.run([x, y], k, split),
                        Through::Mid => { let [m, s] = self.sos.run([m, s], k, |[m, s]| [split([m, 0.0])[0], s]); [m + s, m - s] }
                        Through::Side => { let [s, m] = self.sos.run([s, m], k, |[s, m]| [split([s, 0.0])[0], m]); [m + s, m - s] }
                    };
                    let (a, b) = (self.sat_added.run(0, a as f64), self.sat_added.run(1, b as f64));
                    x += w * (a - x);
                    y += w * (b - y);
                }
                Stage::Feed => if !self.feed.idle() {
                    let w = self.feed.tick();
                    let k = self.glide;
                    for (v, to) in [&mut self.direct, &mut self.cross, &mut self.lp_a, &mut self.delay].into_iter().zip(self.feed_to) { *v += (to - *v) * k }
                    let a = self.lp_a; // 0 for Mono and Resistor: passes as it is
                    self.lp[0] = (1.0 - a) * x + a * self.lp[0];
                    self.lp[1] = (1.0 - a) * y + a * self.lp[1];
                    let (fx, fy) = (self.lp[0], self.lp[1]);
                    self.wpos = (self.wpos + 1) % RING;
                    self.ring[0][self.wpos] = fx;
                    self.ring[1][self.wpos] = fy;
                    let p = self.wpos as f32 + RING as f32 - self.delay;
                    let (i, t) = (p as usize, p.fract());
                    let read = |ring: &[f32]| {
                        let (a, b) = (ring[i % RING], ring[(i + 1) % RING]);
                        a + t * (b - a)
                    };
                    let (cx, cy) = (read(&self.ring[0]), read(&self.ring[1]));
                    let (ox, oy) = (self.direct * x + self.cross * cy, self.direct * y + self.cross * cx);
                    x += w * (ox - x);
                    y += w * (oy - y);
                }
                // A response can lift what lies below 20 Hz as far as it likes: taken out, as after the other two.
                Stage::Conv => if let Some(c) = &mut self.conv {
                    let [a, b] = c.run([x, y], self.glide);
                    (x, y) = (self.conv_rumble.run(0, a as f64), self.conv_rumble.run(1, b as f64));
                }
                Stage::Pad => {
                self.gain += (self.gain_to - self.gain) * self.glide;
                x *= self.gain;
                y *= self.gain;
                }
                Stage::Guard => if !self.guard.idle() {
                    let w = self.guard.tick();
                    // The peak of the last 2.5 to 5 ms: single samples of a high tone rise and fall in a beat of their own, and a
                    // gain that follows it puts that beat into the sound.
                    if self.held_for == 0 { self.held = [0.0, self.held[0]]; self.held_for = self.hold }
                    self.held_for -= 1;
                    self.held[0] = self.held[0].max(x.abs()).max(y.abs());
                    let peak = self.held[0].max(self.held[1]);
                    let target = if peak > self.thr { 20.0 * (peak / self.thr).log10() * (1.0 - 1.0 / GUARD_RATIO) } else { 0.0 };
                    self.env += (target - self.env) * if target > self.env { self.att } else { self.rel };
                    let g = if self.env > 1e-6 { 10f32.powf(-self.env / 20.0) } else { 1.0 };
                    let (clip, was) = (&self.clip, &mut self.clip_was);
                    let [a, b] = self.gos.run([x * g, y * g], k, |[u, v]| {
                        let out = [clip.between(was[0] * 0.25, u * 0.25, 4.0), clip.between(was[1] * 0.25, v * 0.25, 4.0)];
                        *was = [u, v];
                        out
                    }); // the down-filter rings past the clip, up to +2 dB: Limiter takes that
                    // Against the slowly moving gain, so the gain's own wobble counts as made here too.
                    self.slow_g += (g - self.slow_g) * self.slow_k;
                    self.wait_at = (self.wait_at + 1) % 64;
                    self.waits[self.wait_at] = [(x * self.slow_g) as f64, (y * self.slow_g) as f64];
                    let (i, t) = (self.lag as usize, self.lag.fract());
                    let (near, far) = (self.waits[(self.wait_at + 64 - i) % 64], self.waits[(self.wait_at + 63 - i) % 64]);
                    let mut low = |ch: usize, a: f32| {
                        let d = a as f64 - (near[ch] + t * (far[ch] - near[ch]));
                        self.deep[ch] += (d - self.deep[ch]) * self.deep_k;
                        (a as f64 - (self.deep[ch] - self.guarded.run(ch, self.deep[ch]) as f64)) as f32
                    };
                    let (a, b) = (low(0, a), low(1, b));
                    x += w * (a - x);
                    y += w * (b - y);
                }
            } }

            (*l, *r) = self.limiter.run(x, y, 1.0 - self.guard.w * (1.0 - self.top));
        }
    }
}

// Self-checks: cargo test --release. Benchmark: cargo test --release bench -- --ignored --nocapture
#[cfg(test)]
mod tests {
    use super::*;

    fn tone(fs: f32, hz: f32, n: usize) -> Vec<f32> {
        (0..n).map(|i| (2.0 * std::f32::consts::PI * hz * i as f32 / fs).sin()).collect()
    }
    // Level of `hz` in `x`, as amplitude (single DFT bin, Hann window).
    fn level(x: &[f32], fs: f32, hz: f32) -> f32 {
        let n = x.len() as f64;
        let (mut re, mut im) = (0.0, 0.0);
        for (i, v) in x.iter().enumerate() {
            let w = 0.5 - 0.5 * (2.0 * PI * i as f64 / n).cos();
            let ph = 2.0 * PI * hz as f64 * i as f64 / fs as f64;
            re += *v as f64 * w * ph.cos();
            im += *v as f64 * w * ph.sin();
        }
        (2.0 * (re * re + im * im).sqrt() / (n * 0.5)) as f32
    }
    fn db(a: f32) -> f32 { 20.0 * a.log10() }

    // From harmonics.js satMakeup (node).
    const MAKEUPS: [(Sat, f32, f32, f64); 16] = [
        (Sat::Soft, 0.0, 1.0, 0.7804529523176148),
        (Sat::Soft, 6.0, 0.5, 0.6902067300496453),
        (Sat::Soft, 12.0, 1.0, 0.32474185394800403),
        (Sat::Soft, 24.0, 1.0, 0.18934052613260138),
        (Sat::Hard, 0.0, 1.0, 1.0005257885984389),
        (Sat::Hard, 6.0, 0.5, 0.6686226859420445),
        (Sat::Hard, 12.0, 1.0, 0.27900132477158207),
        (Sat::Hard, 24.0, 1.0, 0.17814230565222297),
        (Sat::Asym, 0.0, 1.0, 1.038615018945519),
        (Sat::Asym, 6.0, 0.5, 0.8621885342109518),
        (Sat::Asym, 12.0, 1.0, 0.4567779928295415),
        (Sat::Asym, 24.0, 1.0, 0.2545486710145922),
        (Sat::Gentle, 0.0, 1.0, 0.8618324071749619),
        (Sat::Gentle, 6.0, 0.5, 0.6881322793058424),
        (Sat::Gentle, 12.0, 1.0, 0.29964547151557835),
        (Sat::Gentle, 24.0, 1.0, 0.18171450420288807)];

    #[test]
    fn curves_match_extension() {
        // Reference values from the extension's harmonics.js (node), at these indices.
        let refs: [(usize, f64); 8] = [
            (0, -1.0010500078836249), (1000, -1.0001787063849168), (1500, -0.9596625895620966), (2048, 0.0), (2600, 0.4870008997489301), (3072, 0.49684774817692046), (3500, 0.4970976073364929), (4096, 0.4971068138242012),
        ];
        let mut c = vec![0.0; N];
        saturator_curve(Sat::Asym, 12.0, &mut c);
        for (i, rc) in refs {
            assert!((c[i] as f64 - rc).abs() < 1e-5, "asym at {i}: {} vs {rc}", c[i]);
        }
        // satMakeup, the same way
        for (sat, drive, mix, want) in MAKEUPS {
            let got = saturator_makeup(sat, drive, mix);
            assert!((got - want).abs() < 1e-6, "makeup {sat:?} +{drive} dB at {mix}: {got} vs {want}");
        }
        for t in 0..6 { // every tube: 0 -> 0, small-signal gain 1
            assert!(tube_point(t, 2048).abs() < 1e-4);
            let slope = (tube_point(t, 2049) - tube_point(t, 2047)) / (4.0 * SPAN / (N - 1) as f32); // two steps apart
            assert!((slope - 1.0).abs() < 0.02, "tube {t} slope {slope}");
        }
    }

    #[test]
    fn oversampler_is_clean() {
        let fs = 48000.0;
        for k in 1..=MAX_OS {
            let mut os = Oversampler::new(fs);
            for hz in [1000.0, 18000.0] {
                let out: Vec<f32> = tone(fs, hz, 16384).iter().map(|&v| os.run([v, -v], k, |u| u)[0]).collect();
                let g = db(level(&out[4096..], fs, hz));
                assert!(g.abs() < 0.1, "{}x at {hz} Hz: {g} dB", 1 << k);
            }
        }
        // Image rejection of the steep first stage: a 15 kHz tone upsampled 2x must leave
        // nothing at its mirror, 48 - 15 = 33 kHz.
        let mut hb = Halfband::new(halfband_coefs(100.0, 0.04));
        let up: Vec<f32> = tone(48000.0, 15000.0, 8192).iter().flat_map(|&v| { let (a, b) = hb.up([v, v]); [a[0], b[0]] }).collect();
        let image = db(level(&up[4096..], 96000.0, 33000.0));
        assert!(image < -90.0, "image {image} dB");
    }

    #[test]
    fn bmode_lifts_what_it_says() {
        let fs = 48000.0;
        let (b, a) = shelf_coefs(fs as f64, 100.0, 9.0);
        let mut f = Bq64::default();
        f.set(b, a);
        let out: Vec<f32> = tone(fs, 100.0, 48000).iter().map(|&v| f.run(v)).collect();
        let g = db(level(&out[24000..], fs, 100.0));
        assert!((g - 9.0).abs() < 0.1, "shelf at 100 Hz: {g} dB");
    }

    #[test]
    fn notch_cuts_and_boosts_where_it_says() {
        // (rate, centre, dB, Q): a notch at 1 kHz, a boost at 40 kHz, and 10 Hz at 768 kHz (f64 needed)
        for (fs, hz, g, q) in [(48000.0, 1000.0, -10.0, 4.0), (192000.0, 40000.0, 6.0, 1.0), (768000.0, 10.0, -10.0, 1.0)] {
            let (b, a) = bell_coefs(fs as f64, hz, g, q);
            let mut f = Bq64::default();
            f.set(b, a);
            let n = (fs as usize).max(4 * (fs as f64 / hz) as usize);
            let out: Vec<f32> = tone(fs, hz as f32, n).iter().map(|&v| f.run(v)).collect();
            let at = db(level(&out[n / 2..], fs, hz as f32));
            assert!((at - g as f32).abs() < 0.1, "{hz} Hz at {fs}: {at} dB, wanted {g}");
            let far = if hz > 1000.0 { hz / 20.0 } else { hz * 20.0 };   // well outside its width
            let mut f2 = Bq64::default();
            f2.set(b, a);
            let out2: Vec<f32> = tone(fs, far as f32, n).iter().map(|&v| f2.run(v)).collect();
            let away = db(level(&out2[n / 2..], fs, far as f32));
            assert!(away.abs() < 0.5, "{far} Hz near {hz}: {away} dB");
        }
    }

    #[test]
    fn notch_boost_lowers_the_level_first() {
        // +10 dB at 1 kHz: lowered 10 dB first, so the centre comes out at 0 dB and elsewhere at -10
        let fs = 48000.0;
        let mut d = Dsp::new(fs);
        let s = Settings { bmode: true, bell: true, bell_hz: 1000.0, bell_db: 10.0, bell_q: 2.0, guard: Guard::Off, ..Settings::default() };
        d.set(&s);
        d.reset();
        for (hz, want) in [(1000.0, 0.0), (100.0, -10.0)] {
            let (mut l, mut r) = (tone(fs, hz, 48000), tone(fs, hz, 48000));
            d.process(&mut l, &mut r);
            let g = db(level(&l[24000..], fs, hz));
            assert!((g - want).abs() < 0.3, "{hz} Hz: {g} dB, wanted {want}");
        }
    }

    #[test]
    fn everything_on_stays_finite_and_under_full_scale() {
        let fs = 48000.0;
        let mut d = Dsp::new(fs);
        let s = Settings {
            gain_db: 6.0, bmode: true, harm: Some(1), drive_db: 12.0, sat: true, bands: [Band { shape: Shape::Sat(Sat::Hard), drive_db: 12.0, mix: 1.0 }; 3],
            feed: Feed::Strong, os: MAX_OS, ..Settings::default()
        };
        d.set(&s);
        d.reset(); // start settled, as at the start of playback
        let (mut l, mut r) = (tone(fs, 60.0, 48000), tone(fs, 3000.0, 48000));
        d.process(&mut l, &mut r);
        let peak = l.iter().chain(&r).fold(0f32, |m, v| m.max(v.abs()));
        assert!(peak.is_finite() && peak < 1.0, "peak {peak}");
    }

    #[test]
    #[ignore]
    fn bench() {
        let fs = 48000.0;
        let secs = 10.0;
        for (name, s) in [
            ("all off", Settings { guard: Guard::Off, ..Settings::default() }),
            ("B-Mode + crossfeed + guard", Settings { bmode: true, feed: Feed::Medium, gain_db: -3.0, ..Settings::default() }),
        ].into_iter().chain((0..=MAX_OS).map(|k| ("everything on", Settings {
            bmode: true, harm: Some(0), drive_db: 3.0, sat: true, bands: [Band { shape: Shape::Sat(Sat::Asym), drive_db: 12.0, mix: 1.0 }; 3], feed: Feed::Medium, gain_db: 3.0, os: k, ..Settings::default()
        }))) {
            let mut d = Dsp::new(fs);
            d.set(&s);
            d.reset();
            let (mut l, mut r) = (tone(fs, 440.0, 512), tone(fs, 660.0, 512));
            let blocks = (secs * fs / 512.0) as usize;
            let t = std::time::Instant::now();
            for _ in 0..blocks { d.process(&mut l, &mut r) }
            let used = t.elapsed().as_secs_f32() / secs * 100.0;
            println!("{name:<28} {:>2}x  {used:.3}% of one core at 48 kHz", 1 << s.os);
        }
    }
}
