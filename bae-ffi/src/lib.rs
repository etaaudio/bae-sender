// SPDX-License-Identifier: MPL-2.0
// eta-bae: BAE's DSP (dsp.rs, copied from bae-vst) and BAE's preset links (bae/preset.js rules)
// behind a C interface for BAE Player. Design: docs/designs/eta-bae.md, items 6 and 7.
// Keep bae_settings in step with include/bae_ffi.h.
#![allow(non_camel_case_types)]
#![allow(clippy::missing_safety_doc)]

#[allow(clippy::all)]
mod dsp;
mod conv;
#[cfg(test)]
mod safety;
#[cfg(test)]
mod alias;

use conv::{Channels, Ir, Shaping};
use dsp::{band_curve, Band, Dsp, Feed, Guard, Sat, Settings, Shape, Through, N, STAGES};
use std::ffi::{c_char, CStr};

pub const NAME_BYTES: usize = 161; // 40 UTF-16 units of UTF-8, plus NUL
pub const OS_AUTO: u8 = 255;        // oversampling chosen by rate (bae_os_for_rate)
pub const LINK: &str = "https://bestaudioenhancer.com/p#";

#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct bae_settings {
    pub gain_db: f32,
    pub bmode: u8, // 0 off, 1 on
    pub bmode_hz: f32,
    pub bmode_db: f32,
    pub harm_kind: u8,  // 0 off, 1 tube; up to 0.3.5 also 2 custom, 3 saturator (bae_settings_upgrade)
    pub harm_index: u8, // 0 300B, 1 845, 2 6SN7, 3 12AU7, 4 tape, 5 vinyl
    pub old_sat: u8,    // up to 0.3.5, for bae_settings_upgrade: 0 soft, 1 hard, 2 asym, 3 gentle
    pub drive_db: f32,  // 0..12
    pub mix: f32,       // 0..1
    pub old_hp_hz: f32, // up to 0.3.5, for bae_settings_upgrade
    pub gap: [f32; 10], // custom harmonics up to 0.3.5
    pub feed: u8,         // 0 off, 1 light, 2 medium, 3 strong, 4 custom, 5 mono, 6 resistor
    pub feed_db: f32,
    pub feed_hz: f32,
    pub feed_us: f32,
    pub feed_res: f32,
    pub feed_src: f32,
    pub guard: u8, // 0 off, 1 limiter, 2 gain limit
    pub os: u8,    // log2 of the oversampling factor, 0..=4 (1x..16x); OS_AUTO picks by rate. Not in preset links.
    pub name: [u8; NAME_BYTES],
    // B-Mode's notch mode, after name so every older field keeps its place (added in 0.2).
    pub bell: u8,     // 0 the shelf, 1 the notch
    pub bell_hz: f32, // 10..40000
    pub bell_db: f32, // -10..10
    pub bell_q: f32,  // 0.1..20
    // The Saturator and the stages' order (added in 0.4). Bands: bass, mid, treble.
    pub sat_on: u8,
    pub sat_through: u8,       // 0 stereo, 1 mid only, 2 side only
    pub band_shape: [u8; 3],   // SHAPES
    pub order: [u8; 7],        // the stages as they run: ORDER
    pub band_drive: [f32; 3],  // 0..12 dB
    pub band_mix: [f32; 3],    // 0..1
    pub xo: [f32; 2],          // 60..1000 and 1000..10000 Hz, the second at least twice the first
    // Convolution (added in 0.5); the response itself goes to bae_dsp_new_ir. Not in preset links, as in Chrome.
    pub conv_on: u8,
    pub conv_channels: u8, // 0 as in the file, 1 left to both, 2 right to both, 3 swapped
    pub conv_norm: u8,     // 0 as loud as in the file, 1 normalized
    pub conv_mix: f32,     // 0..1
    pub conv_trim: f32,    // -24..12 dB, on the wet sound
    pub conv_delay: f32,   // 0..50 ms, of the wet sound
    pub conv_length: f32,  // 0.1..1 of the response
}

const TUBES: [&str; 6] = ["300b", "845", "6sn7", "12au7", "tape", "vinyl"];
const SHAPES: [&str; 11] = ["off", "soft", "hard", "asym", "gentle", "300b", "845", "6sn7", "12au7", "tape", "vinyl"];
const THROUGH: [&str; 3] = ["stereo", "mid", "side"];
const GUARDS: [&str; 3] = ["off", "limiter", "cap"];
const ORDER: [&str; 7] = ["beef", "tube", "sat", "feed", "conv", "pad", "guard"];
const DRIVE_MAX: f32 = 12.0;
const FEEDS: [&str; 7] = ["off", "light", "medium", "strong", "custom", "mono", "resistor"];

impl Default for bae_settings {
    // The link defaults (bae/preset.js DEFAULTS), not dsp::Settings::default.
    fn default() -> Self {
        bae_settings {
            gain_db: 0.0, bmode: 0, bmode_hz: 20.0, bmode_db: 12.0,
            harm_kind: 0, harm_index: 0, old_sat: 0, drive_db: 0.0, mix: 1.0, old_hp_hz: 150.0, gap: [0.0; 10],
            feed: 0, feed_db: 6.0, feed_hz: 700.0, feed_us: 280.0, feed_res: 6.0, feed_src: 0.0,
            guard: 1, os: OS_AUTO, name: [0; NAME_BYTES],
            bell: 0, bell_hz: 1000.0, bell_db: -6.0, bell_q: 2.0,
            sat_on: 0, sat_through: 0, band_shape: [3, 1, 0], order: [0, 1, 2, 3, 4, 5, 6],
            band_drive: [6.0, 3.0, 0.0], band_mix: [1.0; 3], xo: [250.0, 2500.0],
            conv_on: 0, conv_channels: 0, conv_norm: 1, conv_mix: 1.0, conv_trim: 0.0, conv_delay: 0.0, conv_length: 1.0,
        }
    }
}

impl bae_settings {
    fn name_str(&self) -> String {
        let end = self.name.iter().position(|&b| b == 0).unwrap_or(NAME_BYTES);
        String::from_utf8_lossy(&self.name[..end]).into_owned()
    }
    fn set_name(&mut self, name: &str) {
        self.name = [0; NAME_BYTES];
        let mut end = name.len().min(NAME_BYTES - 1);
        while !name.is_char_boundary(end) { end -= 1; }
        self.name[..end].copy_from_slice(&name.as_bytes()[..end]);
    }
}

// ---- DSP ----------------------------------------------------------------------------------------

/// log2 of the oversampling factor, so the curves run at 352.8 kHz or more (alias.rs: what it takes).
pub fn os_for_rate(fs: f32) -> usize {
    if fs < 88_200.0 { 3 } else if fs < 176_400.0 { 2 } else if fs < 352_800.0 { 1 } else { 0 }
}

/// The oversampling `os` asks for (log2, or OS_AUTO) as it runs at `fs`: at most 1.6 MHz, and none
/// where the effects themselves run past 500 kHz. Then a Dsp takes under a third of a core of an M1 with every effect
/// on, and a switch runs two for a moment.
pub fn os_used(fs: f32, os: u8) -> usize {
    let mut k = if os == OS_AUTO { os_for_rate(fs) } else { os as usize };
    while k > 0 && (fs > 500_000.0 || fs * (1 << k) as f32 > 1_600_000.0) { k -= 1 }
    k
}

fn within(x: f32, lo: f32, hi: f32) -> bool { x.is_finite() && x >= lo && x <= hi }

fn xo_ok(xo: [f32; 2]) -> bool { within(xo[0], 60.0, 1000.0) && within(xo[1], 1000.0, 10_000.0) && xo[1] >= 2.0 * xo[0] }

/// A band's shape from its code (SHAPES).
fn shape(code: u8) -> Shape {
    match code {
        0 => Shape::Off,
        1..=4 => Shape::Sat([Sat::Soft, Sat::Hard, Sat::Asym, Sat::Gentle][code as usize - 1]),
        _ => Shape::Tube(code as usize - 5),
    }
}

/// Checks every field (codes, indices, ranges, finiteness) before anything reaches dsp.rs.
fn to_dsp(s: &bae_settings, fs: f32) -> Option<Settings> {
    let ok = within(fs, 8_000.0, 1_536_000.0)
        && within(s.gain_db, -20.0, 20.0)
        && s.bmode <= 1 && within(s.bmode_hz, 5.0, 500.0) && within(s.bmode_db, -12.0, 12.0)
        && s.harm_kind <= 1 && s.harm_index <= 5
        && within(s.drive_db, 0.0, DRIVE_MAX) && within(s.mix, 0.0, 1.0)
        && s.sat_on <= 1 && s.sat_through <= 2 && s.band_shape.iter().all(|&b| b <= 10)
        && s.band_drive.iter().all(|&d| within(d, 0.0, DRIVE_MAX)) && s.band_mix.iter().all(|&m| within(m, 0.0, 1.0)) && xo_ok(s.xo)
        && s.conv_on <= 1 && s.conv_channels <= 3 && s.conv_norm <= 1 && within(s.conv_mix, 0.0, 1.0)
        && within(s.conv_trim, -24.0, 12.0) && within(s.conv_delay, 0.0, 50.0) && within(s.conv_length, 0.1, 1.0)
        && (0..7).all(|i| s.order.contains(&i))
        && s.feed <= 6 && within(s.feed_db, 1.0, 15.0) && within(s.feed_hz, 300.0, 2000.0)
        && within(s.feed_us, 100.0, 700.0) && within(s.feed_res, 0.0, 6.0) && within(s.feed_src, -1.0, 3.0)
        && s.guard <= 2 && (s.os <= 4 || s.os == OS_AUTO)
        && s.bell <= 1 && within(s.bell_hz, 10.0, 40000.0) && within(s.bell_db, -10.0, 10.0) && within(s.bell_q, 0.1, 20.0);
    if !ok { return None; }
    Some(Settings {
        gain_db: s.gain_db,
        bmode: s.bmode == 1,
        bmode_hz: s.bmode_hz,
        bmode_db: s.bmode_db,
        bell: s.bell == 1,
        bell_hz: s.bell_hz,
        bell_db: s.bell_db,
        bell_q: s.bell_q,
        harm: (s.harm_kind == 1).then_some(s.harm_index as usize),
        drive_db: s.drive_db,
        mix: s.mix,
        sat: s.sat_on == 1,
        bands: [0, 1, 2].map(|i| Band { shape: shape(s.band_shape[i]), drive_db: s.band_drive[i], mix: s.band_mix[i] }),
        xo: s.xo,
        through: [Through::Stereo, Through::Mid, Through::Side][s.sat_through as usize],
        feed: [Feed::Off, Feed::Light, Feed::Medium, Feed::Strong, Feed::Custom, Feed::Mono, Feed::Resistor][s.feed as usize],
        feed_db: s.feed_db,
        feed_hz: s.feed_hz,
        feed_us: s.feed_us,
        feed_res: s.feed_res,
        feed_src: s.feed_src,
        conv: false, // Dsp::load
        conv_mix: s.conv_mix,
        conv_trim: s.conv_trim,
        guard: [Guard::Off, Guard::Limiter, Guard::Cap][s.guard as usize],
        order: s.order.map(|i| STAGES[i as usize]),
        os: os_used(fs, s.os),
    })
}

/// A Dsp for `fs` with settings `s`, or null if anything in `s` is invalid. Allocates: never call
/// on the real-time thread.
#[no_mangle]
pub unsafe extern "C" fn bae_dsp_new(fs: f32, s: *const bae_settings) -> *mut Dsp { bae_dsp_new_ir(fs, s, std::ptr::null()) }

/// The same with an impulse response for Convolution (null: none). It's not needed once this returns.
#[no_mangle]
pub unsafe extern "C" fn bae_dsp_new_ir(fs: f32, s: *const bae_settings, ir: *const Ir) -> *mut Dsp {
    let Some(s) = s.as_ref() else { return std::ptr::null_mut() };
    let Some(st) = to_dsp(s, fs) else { return std::ptr::null_mut() };
    let mut d = Dsp::new(fs);
    d.set(&st);
    if let (Some(ir), 1) = (ir.as_ref(), s.conv_on) {
        d.load(ir, Shaping { channels: [Channels::File, Channels::Left, Channels::Right, Channels::Swap][s.conv_channels as usize], norm: s.conv_norm == 1, length: s.conv_length, delay_ms: s.conv_delay });
    }
    d.reset();
    Box::into_raw(Box::new(d))
}

/// Applies new settings to a running Dsp, as the VST does every callback: no allocation; changes glide
/// over dsp.rs's 30 ms fades. A new Harmonics curve costs well under a millisecond. Returns 0, or -1
/// (and changes nothing) if `s` is invalid. `fs` must be the rate `d` was built for. What bae_needs_build names stays
/// as `d` was built: changing it here would jump. Fade over to a new Dsp for that (app/io.c).
#[no_mangle]
pub unsafe extern "C" fn bae_dsp_set(d: *mut Dsp, fs: f32, s: *const bae_settings) -> i32 {
    let (Some(d), Some(s)) = (d.as_mut(), s.as_ref()) else { return -1 };
    let Some(st) = to_dsp(s, fs) else { return -1 };
    d.set(&d.as_built(st));
    0
}

/// An impulse response from a WAV file's bytes, or null and why in `err`. Any bytes are safe. Allocates.
#[no_mangle]
pub unsafe extern "C" fn bae_ir_parse(wav: *const u8, len: usize, err: *mut c_char, err_len: usize) -> *mut Ir {
    let bytes = if wav.is_null() { &[][..] } else { std::slice::from_raw_parts(wav, len) };
    match Ir::parse(bytes) {
        Ok(ir) => Box::into_raw(Box::new(ir)),
        Err(why) => { write_c(&why, err, err_len); std::ptr::null_mut() }
    }
}

/// What it is, for people: "stereo · 48 kHz · 4096 samples (0.09 s)".
#[no_mangle]
pub unsafe extern "C" fn bae_ir_info(ir: *const Ir, out: *mut c_char, out_len: usize) {
    write_c(&ir.as_ref().map_or(String::new(), Ir::info), out, out_len);
}

#[no_mangle]
pub unsafe extern "C" fn bae_ir_free(ir: *mut Ir) { if !ir.is_null() { drop(Box::from_raw(ir)); } }

/// After this many samples of silence in, a Dsp's Convolution is silent too (0 without one).
#[no_mangle]
pub unsafe extern "C" fn bae_dsp_tail(d: *const Dsp) -> u32 { d.as_ref().map_or(0, |d| d.tail() as u32) }

/// Whether going from `was` to `now` takes a new Dsp: another oversampling, order, mid/side, or response to convolve with.
#[no_mangle]
pub unsafe extern "C" fn bae_needs_build(was: *const bae_settings, now: *const bae_settings) -> i32 {
    let (Some(a), Some(b)) = (was.as_ref(), now.as_ref()) else { return 1 };
    let conv = |s: &bae_settings| (s.conv_on == 1).then_some((s.conv_channels, s.conv_norm, s.conv_delay, s.conv_length));
    (a.os != b.os || a.order != b.order || a.sat_through != b.sat_through || conv(a) != conv(b)) as i32
}

#[no_mangle]
pub unsafe extern "C" fn bae_dsp_os(d: *const Dsp) -> u32 { d.as_ref().map_or(0, |d| d.os() as u32) }

/// Processes `frames` samples of left and right in place. No allocation.
#[no_mangle]
pub unsafe extern "C" fn bae_dsp_process(d: *mut Dsp, left: *mut f32, right: *mut f32, frames: u32) {
    let (Some(d), false, false) = (d.as_mut(), left.is_null(), right.is_null()) else { return };
    if frames == 0 { return; }
    let l = std::slice::from_raw_parts_mut(left, frames as usize);
    let r = std::slice::from_raw_parts_mut(right, frames as usize);
    d.process(l, r);
}

/// The peak guard's current gain reduction in dB (0 when idle).
#[no_mangle]
pub unsafe extern "C" fn bae_dsp_guard_db(d: *const Dsp) -> f32 {
    d.as_ref().map_or(0.0, |d| d.guard_db())
}

/// Frees a Dsp from bae_dsp_new. Never call on the real-time thread.
#[no_mangle]
pub unsafe extern "C" fn bae_dsp_free(d: *mut Dsp) {
    if !d.is_null() { drop(Box::from_raw(d)); }
}

/// The 2nd to 6th harmonics a band's curve adds to a full-scale tone, in % of it.
pub fn band_percent(band: &Band) -> [f32; 5] {
    let mut y = vec![0.0; N];
    band_curve(band, &mut y);
    let at = |x: f64| { // linear between points, as a WaveShaper; the curve spans -2..2
        let p = (x / 2.0 + 1.0) / 2.0 * (N - 1) as f64;
        let i = (p as usize).min(N - 2);
        y[i] as f64 + (y[i + 1] - y[i]) as f64 * (p - i as f64)
    };
    let mut co = [0.0f64; 7];
    let steps = 2048;
    for n in 0..=steps {
        let t = std::f64::consts::PI * n as f64 / steps as f64;
        let v = at(t.cos()) * if n == 0 || n == steps { 0.5 } else { 1.0 };
        for (k, c) in co.iter_mut().enumerate().skip(1) { *c += v * (k as f64 * t).cos(); }
    }
    std::array::from_fn(|k| (100.0 * (co[k + 2] / co[1]).abs()) as f32)
}

/// What band `band` (0 bass, 1 mid, 2 treble) of `s` adds to a full-scale tone: 2nd to 6th harmonic, in %.
#[no_mangle]
pub unsafe extern "C" fn bae_band_percent(s: *const bae_settings, band: u32, out: *mut f32) -> i32 {
    let (Some(s), false) = (s.as_ref(), out.is_null()) else { return -1 };
    let Some(st) = to_dsp(s, 48_000.0) else { return -1 };
    let Some(b) = st.bands.get(band as usize) else { return -1 };
    std::ptr::copy_nonoverlapping(band_percent(b).as_ptr(), out, 5);
    0
}

#[no_mangle]
pub extern "C" fn bae_os_for_rate(fs: u32) -> u32 { os_for_rate(fs as f32) as u32 }

#[no_mangle]
pub extern "C" fn bae_os_used(fs: u32, os: u8) -> u32 { os_used(fs as f32, os) as u32 }

#[no_mangle]
pub unsafe extern "C" fn bae_settings_default(out: *mut bae_settings) {
    if let Some(out) = out.as_mut() { *out = bae_settings::default(); }
}

// ---- Preset links (bae/preset.js) ---------------------------------------------------------------

/// JavaScript's \s, as preset.js's cleanName and String.trim use it.
fn js_space(c: char) -> bool {
    matches!(c, '\t' | '\n' | '\u{0b}' | '\u{0c}' | '\r' | ' ' | '\u{a0}' | '\u{1680}' | '\u{2000}'..='\u{200a}'
        | '\u{2028}' | '\u{2029}' | '\u{202f}' | '\u{205f}' | '\u{3000}' | '\u{feff}')
}

/// preset.js cleanName: collapse whitespace, drop control and direction characters, trim, cut to
/// 40 UTF-16 units.
pub fn clean_name(name: &str) -> String {
    let mut collapsed = String::new();
    let mut in_space = false;
    for c in name.chars() {
        if js_space(c) { if !in_space { collapsed.push(' '); } in_space = true; } else { collapsed.push(c); in_space = false; }
    }
    let kept: String = collapsed.chars().filter(|&c| !matches!(c,
        '\u{0}'..='\u{1f}' | '\u{7f}'..='\u{9f}' | '\u{200b}'..='\u{200f}' | '\u{2028}'..='\u{202e}' | '\u{2066}'..='\u{2069}')).collect();
    let mut out = String::new();
    let mut units = 0;
    for c in kept.trim_matches(js_space).chars() {
        units += c.len_utf16();
        if units > 40 { break; }
        out.push(c);
    }
    out
}

/// application/x-www-form-urlencoded decoding, as URLSearchParams does it.
fn form_decode(s: &str) -> String {
    let b = s.as_bytes();
    let mut out = Vec::with_capacity(b.len());
    let mut i = 0;
    while i < b.len() {
        match b[i] {
            b'+' => out.push(b' '),
            b'%' if i + 2 < b.len() => {
                match (char::from(b[i + 1]).to_digit(16), char::from(b[i + 2]).to_digit(16)) {
                    (Some(h), Some(l)) => { out.push((h * 16 + l) as u8); i += 2; }
                    _ => out.push(b'%'),
                }
            }
            c => out.push(c),
        }
        i += 1;
    }
    String::from_utf8_lossy(&out).into_owned()
}

/// URLSearchParams serialisation: alphanumerics and *-._ as is, space as +, the rest %XX.
fn form_encode(s: &str) -> String {
    let mut out = String::new();
    for &b in s.as_bytes() {
        match b {
            b'A'..=b'Z' | b'a'..=b'z' | b'0'..=b'9' | b'*' | b'-' | b'.' | b'_' => out.push(b as char),
            b' ' => out.push('+'),
            _ => out.push_str(&format!("%{b:02X}")),
        }
    }
    out
}

/// JavaScript's Number(v) for the strings a link carries: trimmed, empty is 0.
fn js_number(v: &str) -> f64 {
    let t = v.trim_matches(js_space);
    if t.is_empty() { return 0.0; }
    if t.chars().any(|c| c.is_ascii_alphabetic() && c != 'e' && c != 'E') { return f64::NAN; } // no inf/nan/hex
    t.parse::<f64>().unwrap_or(f64::NAN)
}

fn num_ok(v: &str, lo: f64, hi: f64, step: f64) -> Option<f32> {
    let n = js_number(v);
    (!v.is_empty() && n >= lo && n <= hi && (n / step - (n / step).round()).abs() < 1e-9).then_some(n as f32)
}

/// preset.js satBands: "shape:drive:mix" for bass, mid and treble; drive in 0.5 steps, mix in whole %.
fn bands(v: &str) -> Option<[(u8, f32, f32); 3]> {
    let digits = |s: &str, most: usize| (!s.is_empty() && s.len() <= most && s.bytes().all(|b| b.is_ascii_digit())).then(|| s.parse::<f32>().unwrap());
    let one = |b: &str| {
        let [name, drive, mix] = b.split(':').collect::<Vec<_>>()[..] else { return None };
        let shape = SHAPES.iter().position(|&s| s == name)? as u8;
        let drive = match drive.strip_suffix(".5") { Some(d) => digits(d, 2)? + 0.5, None => digits(drive, 2)? };
        let mix = digits(mix, 3)?;
        (drive <= DRIVE_MAX && mix <= 100.0).then_some((shape, drive, mix / 100.0))
    };
    let all: Vec<_> = v.split(',').map(one).collect::<Option<_>>()?;
    all.try_into().ok()
}

fn crossovers(v: &str) -> Option<[f32; 2]> {
    let (a, b) = v.split_once(',')?;
    if v.bytes().any(|c| !c.is_ascii_digit() && c != b',') { return None; }
    let xo = [a.parse().ok()?, b.parse().ok()?];
    xo_ok(xo).then_some(xo)
}

fn stage_order(v: &str) -> Option<[u8; 7]> {
    let mut o: Vec<u8> = v.split(',').map(|s| ORDER.iter().position(|&n| n == s).map(|i| i as u8)).collect::<Option<_>>()?;
    if o.len() == 6 && !o.contains(&2) { // 5.2's six stages: the Saturator goes after Harmonics
        let at = o.iter().position(|&s| s == 1)?;
        o.insert(at + 1, 2);
    }
    let o: [u8; 7] = o.try_into().ok()?;
    (0..7).all(|i| o.contains(&i)).then_some(o)
}

/// Field order: preset.js FIELDS. Reading and writing both follow it.
/// eta-bae adds B-Mode's notch at the end (bk, nhz, ndb, nq): the extension and the VST ignore keys they don't know.
const KEYS: [&str; 22] = ["tube", "td", "tm", "hp", "sat", "sb", "sx", "sm", "xf", "fdb", "fhz", "fus", "fres", "fsrc", "bm", "bdb", "guard", "order",
                          "bk", "nhz", "ndb", "nq"];
/// Custom harmonics' bars, up to 0.3.5: nothing reads them any more.
const GONE: [&str; 2] = ["tc", "tp"];

/// What an upgrade changed, as bits.
pub const MOVED: u32 = 1; // a saturator left Harmonics for the Saturator
pub const NO_CUSTOM: u32 = 2; // custom harmonics went off
pub const LESS_DRIVE: u32 = 4; // drive came down to +12 dB

/// Settings from 0.3.5 or before, as BAE for Chrome 5.3 upgrades its own. `saved`: harmonics.js upgradeSaturator, for
/// what was in use; else preset.js read, for a link. The saturator's shape goes to mid and treble, and the bass
/// below its high-pass stays clean, as it was.
fn upgrade(s: &mut bae_settings, saved: bool) -> u32 {
    let d = bae_settings::default();
    let mut did = 0;
    if s.harm_kind == 3 {
        did |= MOVED | if s.drive_db > DRIVE_MAX { LESS_DRIVE } else { 0 };
        let (drive, mix) = (((s.drive_db.min(DRIVE_MAX)) * 2.0).round() / 2.0, (s.mix * 100.0).round() / 100.0);
        let hp = if saved { (s.old_hp_hz.clamp(60.0, 1000.0) / 10.0).round() * 10.0 } else if s.old_hp_hz > 1000.0 { d.old_hp_hz } else { s.old_hp_hz };
        s.sat_on = 1;
        s.sat_through = 0;
        s.band_shape = [0, s.old_sat + 1, s.old_sat + 1];
        s.band_drive = [0.0, drive, drive];
        s.band_mix = [1.0, mix, mix];
        s.xo = [hp, 2500.0];
    } else if s.harm_kind == 2 { did |= NO_CUSTOM }
    if s.harm_kind > 1 {
        if saved || s.harm_kind == 3 { (s.drive_db, s.mix) = (0.0, if saved { 0.4 } else { 1.0 }) } // the 300B at 1%
        s.harm_kind = 0;
    }
    if s.drive_db > DRIVE_MAX { s.drive_db = 0.0 } // not in use, or never a tube's
    (s.old_sat, s.old_hp_hz, s.gap) = (d.old_sat, d.old_hp_hz, d.gap);
    did
}

/// For settings kept by 0.3.5 or before: the first 272 bytes from there, the rest at its defaults. Returns the bits above.
#[no_mangle]
pub unsafe extern "C" fn bae_settings_upgrade(s: *mut bae_settings) -> u32 {
    s.as_mut().map_or(0, |s| if s.harm_kind <= 3 && s.old_sat <= 3 { upgrade(s, true) } else { 0 })
}

/// Applies one key's value to `s` if it is valid. Ok(()) applied; Err(()) dropped (default kept).
fn apply(s: &mut bae_settings, key: &str, v: &str) -> Result<(), ()> {
    let set = |f: Option<f32>, dst: &mut f32| f.map(|x| *dst = x).ok_or(());
    match key {
        "tube" => {
            if v == "off" { s.harm_kind = 0; }
            else if let Some(i) = TUBES.iter().position(|&t| t == v) { s.harm_kind = 1; s.harm_index = i as u8; }
            else if v == "custom" { s.harm_kind = 2; }
            else if let Some(i) = SHAPES[1..5].iter().position(|&t| t == v) { s.harm_kind = 3; s.old_sat = i as u8; }
            else { return Err(()); }
            Ok(())
        }
        "td" => set(num_ok(v, 0.0, if s.harm_kind == 3 { 24.0 } else { DRIVE_MAX as f64 }, 0.5), &mut s.drive_db),
        "tm" => num_ok(v, 0.0, 100.0, 1.0).map(|x| s.mix = x / 100.0).ok_or(()),
        "hp" => set(num_ok(v, 60.0, 1200.0, 10.0), &mut s.old_hp_hz),
        "sat" => match v { "true" => { s.sat_on = 1; Ok(()) } "false" => { s.sat_on = 0; Ok(()) } _ => Err(()) },
        "sb" => bands(v).map(|b| { (s.band_shape, s.band_drive, s.band_mix) = (b.map(|b| b.0), b.map(|b| b.1), b.map(|b| b.2)); }).ok_or(()),
        "sx" => crossovers(v).map(|x| s.xo = x).ok_or(()),
        "sm" => THROUGH.iter().position(|&t| t == v).map(|i| s.sat_through = i as u8).ok_or(()),
        "xf" => FEEDS.iter().position(|&f| f == v).map(|i| s.feed = i as u8).ok_or(()),
        "fdb" => set(num_ok(v, 1.0, 15.0, 0.5), &mut s.feed_db),
        "fhz" => set(num_ok(v, 300.0, 2000.0, 10.0), &mut s.feed_hz),
        "fus" => set(num_ok(v, 100.0, 700.0, 10.0), &mut s.feed_us),
        "fres" => set(num_ok(v, 0.0, 6.0, 1.0), &mut s.feed_res),
        "fsrc" => set(num_ok(v, -1.0, 3.0, 1.0), &mut s.feed_src),
        "bm" => {
            if v == "off" { s.bmode = 0; Ok(()) }
            else { num_ok(v, 5.0, 500.0, 1.0).map(|x| { s.bmode = 1; s.bmode_hz = x; }).ok_or(()) }
        }
        "bdb" => set(num_ok(v, -12.0, 12.0, 1.0), &mut s.bmode_db),
        "guard" => GUARDS.iter().position(|&g| g == v).map(|i| s.guard = i as u8).ok_or(()),
        "order" => stage_order(v).map(|o| s.order = o).ok_or(()),
        "bk" => match v { "notch" => { s.bell = 1; Ok(()) } "shelf" => { s.bell = 0; Ok(()) } _ => Err(()) },
        "nhz" => set(num_ok(v, 10.0, 40000.0, 1.0), &mut s.bell_hz),
        "ndb" => set(num_ok(v, -10.0, 10.0, 0.5), &mut s.bell_db),
        "nq" => set(num_ok(v, 0.1, 20.0, 0.1), &mut s.bell_q),
        _ => Err(()),
    }
}

/// How a link was read: Ok with any warnings, or rejected with the reason.
pub fn parse(text: &str) -> Result<(bae_settings, Vec<String>), String> {
    let (mut s, mut warnings) = read(text)?;
    let did = upgrade(&mut s, false);
    if did & NO_CUSTOM != 0 { warnings.push("custom harmonics are gone; Harmonics is off".into()); }
    if did & MOVED != 0 { warnings.push(format!("made with an older BAE: its saturator is now in the Saturator{}", if did & LESS_DRIVE != 0 { ", at +12 dB, the most there is" } else { "" })); }
    Ok((s, warnings))
}

/// The link as written; `upgrade` comes after.
fn read(text: &str) -> Result<(bae_settings, Vec<String>), String> {
    let t = text.trim_matches(js_space);
    let hash = match t.find('#') {
        Some(i) => t[i + 1..].split('#').next().unwrap_or(""),
        None if t.starts_with("v=") => t, // eta-bae extension: the part after # on its own
        None => return Err("That isn't a BAE preset link.".into()),
    };
    if hash.encode_utf16().count() > 2000 { return Err("That link is too long to be a BAE preset.".into()); }
    let mut pairs: Vec<(String, String)> = Vec::new();
    for part in hash.split('&').filter(|p| !p.is_empty()) {
        let (k, v) = part.split_once('=').unwrap_or((part, ""));
        pairs.push((form_decode(k), form_decode(v)));
    }
    let get = |k: &str| pairs.iter().find(|(key, _)| key == k).map(|(_, v)| v.as_str());
    if get("v") != Some("1") { return Err("This preset is from a newer BAE.".into()); }
    let name = clean_name(get("n").unwrap_or(""));
    if name.is_empty() { return Err("The link has no preset name.".into()); }

    let mut s = bae_settings::default();
    s.set_name(&name);
    let mut warnings = Vec::new();
    for key in KEYS {
        let Some(v) = get(key) else { continue };
        if apply(&mut s, key, v).is_err() { warnings.push(format!("{key}={v} isn't valid; kept the default")); }
    }
    for (k, _) in &pairs {
        if k != "v" && k != "n" && !KEYS.contains(&k.as_str()) && !GONE.contains(&k.as_str()) && !warnings.iter().any(|w| w.starts_with(&format!("{k} "))) {
            warnings.push(format!("{k} isn't a BAE Player setting; ignored"));
        }
    }
    Ok((s, warnings))
}

fn num_str(x: f32) -> String { format!("{x}") }

/// The link for `s`, as preset.js link() writes it: only values that differ from the defaults, in
/// FIELDS order. None if a value is invalid.
pub fn format(s: &bae_settings) -> Option<String> {
    to_dsp(s, 48_000.0)?; // same validity rules as the DSP
    let d = bae_settings::default();
    let name = clean_name(&s.name_str());
    let mut out = format!("{LINK}v=1&n={}", form_encode(if name.is_empty() { "Preset" } else { &name }));
    let mut put = |k: &str, v: String| { out.push('&'); out.push_str(k); out.push('='); out.push_str(&form_encode(&v)); };
    if s.harm_kind == 1 { put("tube", TUBES[s.harm_index as usize].into()); }
    if s.drive_db != d.drive_db { put("td", num_str(s.drive_db)); }
    let tm = (s.mix * 100.0).round();
    if tm != 100.0 { put("tm", num_str(tm)); }
    let list = |v: Vec<String>| v.join(",");
    if s.sat_on == 1 { put("sat", "true".into()); }
    if (s.band_shape, s.band_drive, s.band_mix) != (d.band_shape, d.band_drive, d.band_mix) {
        put("sb", list((0..3).map(|i| format!("{}:{}:{}", SHAPES[s.band_shape[i] as usize], s.band_drive[i], (s.band_mix[i] * 100.0).round())).collect()));
    }
    if s.xo != d.xo { put("sx", list(s.xo.map(|x| num_str(x.round())).to_vec())); }
    if s.sat_through != 0 { put("sm", THROUGH[s.sat_through as usize].into()); }
    if s.feed != 0 { put("xf", FEEDS[s.feed as usize].into()); }
    if s.feed_db != d.feed_db { put("fdb", num_str(s.feed_db)); }
    if s.feed_hz != d.feed_hz { put("fhz", num_str(s.feed_hz)); }
    if s.feed_us != d.feed_us { put("fus", num_str(s.feed_us)); }
    // BAE's links carry whole steps only (preset.js); the VST's 0.1 steps stay out of the link.
    if s.feed_res != d.feed_res && s.feed_res.fract() == 0.0 { put("fres", num_str(s.feed_res)); }
    if s.feed_src != d.feed_src && s.feed_src.fract() == 0.0 { put("fsrc", num_str(s.feed_src)); }
    if s.bmode == 1 { put("bm", num_str(s.bmode_hz)); }
    if s.bmode_db != d.bmode_db { put("bdb", num_str(s.bmode_db)); }
    if s.guard != 1 { put("guard", GUARDS[s.guard as usize].into()); }
    if s.order != d.order { put("order", list(s.order.map(|i| ORDER[i as usize].to_string()).to_vec())); }
    if s.bell == 1 { put("bk", "notch".into()); }
    if s.bell_hz != d.bell_hz { put("nhz", num_str(s.bell_hz.round())); }
    if s.bell_db != d.bell_db { put("ndb", num_str(s.bell_db)); }
    if s.bell_q != d.bell_q { put("nq", num_str((s.bell_q * 10.0).round() / 10.0)); }
    Some(out)
}

/// Writes `text` into a C buffer of `len` bytes, cut at a character boundary, NUL-terminated.
unsafe fn write_c(text: &str, buf: *mut c_char, len: usize) {
    if buf.is_null() || len == 0 { return; }
    let mut end = text.len().min(len - 1);
    while !text.is_char_boundary(end) { end -= 1; }
    std::ptr::copy_nonoverlapping(text.as_ptr(), buf as *mut u8, end);
    *buf.add(end) = 0;
}

/// 0 ok, 1 ok with warnings (in `msg`, "; "-separated), -1 rejected (the reason in `msg`).
#[no_mangle]
pub unsafe extern "C" fn bae_preset_parse(text: *const c_char, out: *mut bae_settings, msg: *mut c_char, msg_len: usize) -> i32 {
    write_c("", msg, msg_len);
    let (Some(out), false) = (out.as_mut(), text.is_null()) else { return -1 };
    match parse(&CStr::from_ptr(text).to_string_lossy()) {
        Ok((s, w)) => { *out = s; write_c(&w.join("; "), msg, msg_len); if w.is_empty() { 0 } else { 1 } }
        Err(e) => { write_c(&e, msg, msg_len); -1 }
    }
}

/// The app's own sound as it kept it, a link, maybe from 0.3.5 or before. 0 or -1 as above; what changed in `did`.
#[no_mangle]
pub unsafe extern "C" fn bae_saved_parse(text: *const c_char, out: *mut bae_settings, did: *mut u32) -> i32 {
    let (Some(out), Some(did), false) = (out.as_mut(), did.as_mut(), text.is_null()) else { return -1 };
    let Ok((mut s, _)) = read(&CStr::from_ptr(text).to_string_lossy()) else { return -1 };
    *did = upgrade(&mut s, true);
    *out = s;
    0
}

/// Bytes written (without the NUL), or -1 if `s` is invalid or `out` is too small.
#[no_mangle]
pub unsafe extern "C" fn bae_preset_format(s: *const bae_settings, out: *mut c_char, out_len: usize) -> i32 {
    let Some(s) = s.as_ref() else { return -1 };
    let Some(link) = format(s) else { return -1 };
    if out.is_null() || out_len < link.len() + 1 { return -1; }
    write_c(&link, out, out_len);
    link.len() as i32
}

#[cfg(test)]
mod ffi_tests {
    use super::*;

    const BAE_SETTINGS_SIZE: usize = 336; // include/bae_ffi.h

    fn parsed(link: &str) -> (bae_settings, Vec<String>) { parse(link).expect("should parse") }

    #[test]
    fn late_night_round_trips() { // bae/test/preset.js:7-9
        let link = "https://bestaudioenhancer.com/p#v=1&n=Late+Night&tube=300b&td=3&xf=light&bm=20";
        let (s, w) = parsed(link);
        assert!(w.is_empty(), "{w:?}");
        assert_eq!(s.name_str(), "Late Night");
        assert_eq!((s.harm_kind, s.harm_index, s.drive_db, s.feed, s.bmode, s.bmode_hz), (1, 0, 3.0, 1, 1, 20.0));
        assert_eq!(s.feed_db, 6.0, "left out: the default");
        assert_eq!(format(&s).unwrap(), link);
    }

    #[test]
    fn notch_round_trips_and_older_readers_ignore_it() {
        let mut s = bae_settings { bmode: 1, bell: 1, bell_hz: 3150.0, bell_db: -7.5, bell_q: 4.2, ..bae_settings::default() };
        s.set_name("Notch");
        let link = format(&s).expect("valid");
        assert!(link.contains("bk=notch") && link.contains("nhz=3150") && link.contains("ndb=-7.5") && link.contains("nq=4.2"), "{link}");
        let (back, warnings) = parse(&link).expect("parses");
        assert!(warnings.is_empty(), "{warnings:?}");
        assert_eq!((back.bell, back.bell_hz, back.bell_db, back.bell_q), (1, 3150.0, -7.5, 4.2));
        // out of range: dropped to the default with a warning, as for every other field
        let (bad, w) = parse(&format!("{LINK}v=1&n=x&bk=notch&nhz=50000&nq=0")).expect("parses");
        assert_eq!((bad.bell, bad.bell_hz, bad.bell_q), (1, 1000.0, 2.0));
        assert_eq!(w.len(), 2);
    }

    #[test]
    fn hostile_link_keeps_defaults_with_warnings() { // bae/test/preset.js:20-27
        let (s, w) = parsed("https://bestaudioenhancer.com/p#v=1&n=X&tube=evil&td=99&tm=50.5&xf=__proto__&bm=1000&bdb=-13&order=beef,beef,feed,conv,pad,guard&unity=true&irData=AAAA");
        let mut d = bae_settings::default();
        d.set_name("X");
        assert_eq!(s, d);
        assert!(!w.is_empty());
        assert!(w.iter().any(|x| x.starts_with("unity ")) && w.iter().any(|x| x.starts_with("irData ")));
        let mut msg = [0 as c_char; 512];
        let mut out = bae_settings::default();
        let text = std::ffi::CString::new("#v=1&n=X&td=99").unwrap();
        assert_eq!(unsafe { bae_preset_parse(text.as_ptr(), &mut out, msg.as_mut_ptr(), msg.len()) }, 1);
    }

    #[test]
    fn rejected_links() { // bae/test/preset.js:28-31
        for bad in ["#v=2&n=X", "#v=1&n=%20%0A", "https://bestaudioenhancer.com/p", "n=X&v=1", &format!("#v=1&n={}", "x".repeat(3000))] {
            assert!(parse(bad).is_err(), "{bad}");
        }
        let mut out = bae_settings::default();
        let mut msg = [0 as c_char; 128];
        let text = std::ffi::CString::new("#v=2&n=X").unwrap();
        assert_eq!(unsafe { bae_preset_parse(text.as_ptr(), &mut out, msg.as_mut_ptr(), msg.len()) }, -1);
        assert!(!unsafe { CStr::from_ptr(msg.as_ptr()) }.to_bytes().is_empty());
    }

    #[test]
    fn bare_query_is_accepted() {
        assert_eq!(parsed("v=1&n=Bare&xf=mono").0.feed, 5);
    }

    #[test]
    fn names_are_cleaned() { // bae/test/preset.js:34-35
        let link = format!("#v=1&n={}", form_encode("A\u{202E}B\n\tC"));
        assert_eq!(parsed(&link).0.name_str(), "AB C");
        assert_eq!(parsed(&format!("#v=1&n={}", "y".repeat(60))).0.name_str().len(), 40);
        let wide = "\u{1F3B5}".repeat(30); // 2 UTF-16 units each: 20 fit
        assert_eq!(clean_name(&wide).chars().count(), 20);
    }

    #[test]
    fn saturator_round_trips() {
        let link = "https://bestaudioenhancer.com/p#v=1&n=Bands&tube=845&td=11.5&sat=true&sb=300b%3A2.5%3A40%2Csoft%3A12%3A100%2Coff%3A0%3A100&sx=120%2C4000&sm=side&guard=cap&order=tube%2Cbeef%2Csat%2Cfeed%2Cconv%2Cguard%2Cpad";
        let (s, w) = parsed(link);
        assert!(w.is_empty(), "{w:?}");
        assert_eq!((s.sat_on, s.band_shape, s.band_drive, s.band_mix), (1, [5, 1, 0], [2.5, 12.0, 0.0], [0.4, 1.0, 1.0]));
        assert_eq!((s.xo, s.sat_through, s.guard, s.order, s.drive_db), ([120.0, 4000.0], 2, 2, [1, 0, 2, 3, 4, 6, 5], 11.5));
        assert_eq!(format(&s).unwrap(), link);
        // preset.js's checks: each of these is dropped
        for bad in ["sb=soft:13:100,off:0:100,off:0:100", "sb=soft:1:101,off:0:100,off:0:100", "sb=soft:1.2:10,off:0:100,off:0:100", "sb=off:0:100,off:0:100", "sb=lead:0:100,off:0:100,off:0:100",
            "sx=600,1000", "sx=50,2500", "sx=250,11000", "sx=250.5,2500", "sm=both", "sat=1", "td=12.5", "order=beef,tube", "order=beef,beef,sat,feed,conv,pad,guard"] {
            let (s, w) = parsed(&format!("#v=1&n=X&{bad}"));
            let mut d = bae_settings::default();
            d.set_name("X");
            assert!(s == d && w.len() == 1, "{bad}: {w:?}");
        }
    }

    // As node reads these with Chrome 5.3's preset.js and harmonics.js.
    #[test]
    fn older_settings_upgrade_as_in_chrome() {
        let (s, w) = parsed("#v=1&n=Old&tube=asym&td=24&tm=80&hp=200&order=tube,beef,feed,conv,pad,guard");
        assert_eq!(w.len(), 1);
        assert_eq!((s.harm_kind, s.drive_db, s.mix), (0, 0.0, 1.0));
        assert_eq!((s.sat_on, s.band_shape, s.band_drive, s.band_mix, s.xo), (1, [0, 3, 3], [0.0, 12.0, 12.0], [1.0, 0.8, 0.8], [200.0, 2500.0]));
        assert_eq!(s.order, [1, 2, 0, 3, 4, 5, 6]);
        assert_eq!(parsed("#v=1&n=Old&tube=soft&hp=1200").0.xo, [150.0, 2500.0]);
        let (s, w) = parsed("#v=1&n=Old&tube=custom&td=3&tm=50&tc=-30,-50,-70,-90,-110");
        assert_eq!((s.harm_kind, s.sat_on, s.drive_db, s.mix, w.len()), (0, 0, 3.0, 0.5, 1));
        // the same, saved
        let mut s = bae_settings { harm_kind: 3, old_sat: 1, drive_db: 17.3, mix: 0.52, old_hp_hz: 1200.0, ..Default::default() };
        assert_eq!(unsafe { bae_settings_upgrade(&mut s) }, MOVED | LESS_DRIVE);
        assert_eq!((s.harm_kind, s.drive_db, s.mix, s.sat_on, s.band_shape, s.band_drive, s.band_mix, s.xo), (0, 0.0, 0.4, 1, [0, 2, 2], [0.0, 12.0, 12.0], [1.0, 0.52, 0.52], [1000.0, 2500.0]));
        let mut s = bae_settings { harm_kind: 2, drive_db: 5.0, ..Default::default() };
        assert_eq!((unsafe { bae_settings_upgrade(&mut s) }, s.harm_kind, s.drive_db, s.sat_on), (NO_CUSTOM, 0, 0.0, 0));
        let was = bae_settings { harm_kind: 1, harm_index: 2, drive_db: 5.0, mix: 0.3, ..Default::default() };
        let mut s = was;
        assert_eq!((unsafe { bae_settings_upgrade(&mut s) }, s), (0, was)); // a tube stays as it was
    }

    #[test]
    fn default_preset_round_trips() {
        let link = "https://bestaudioenhancer.com/p#v=1&n=Default&xf=light&bm=40&bdb=6";
        assert_eq!(format(&parsed(link).0).unwrap(), link);
    }

    // What BAE for Chrome 5.3.2 puts out for the same links: its page.js, offline in Chrome at 48 kHz, on 50, 400 and
    // 3000 Hz (left 0.2, 0.2, 0.15; right 0.2, 0.05, -0.1). Channel, Hz, dBFS.
    #[test]
    fn sounds_like_chrome() {
        type Points = &'static [(usize, f64, f64)];
        const CHROME: [(&str, Points); 6] = [
            ("tube=845&td=12&guard=off", &[(0, 400.0, -16.28), (0, 50.0, -16.28), (0, 3000.0, -19.17), (0, 2550.0, -33.97), (0, 750.0, -37.69), (1, 50.0, -14.50), (1, 3000.0, -20.85), (1, 400.0, -27.11), (1, 3050.0, -42.83), (1, 2950.0, -42.83)]),
            ("sat=true&sb=hard:6:100,asym:12:80,gentle:9:50&sx=120,4000&guard=off", &[(0, 50.0, -14.18), (0, 400.0, -14.94), (0, 3000.0, -17.83), (0, 3400.0, -33.10), (0, 2600.0, -33.10), (1, 50.0, -13.87), (1, 3000.0, -19.48), (1, 400.0, -25.71), (1, 3050.0, -36.60), (1, 2950.0, -36.60)]),
            ("sat=true&sb=asym:12:100,asym:12:100,hard:3:100&sm=mid&guard=off", &[(0, 400.0, -13.24), (0, 50.0, -13.30), (0, 3000.0, -16.42), (0, 100.0, -33.48), (0, 350.0, -34.91), (1, 50.0, -13.30), (1, 3000.0, -20.08), (1, 400.0, -23.38), (1, 100.0, -33.48), (1, 350.0, -34.91)]),
            ("sat=true&sb=asym:12:100,asym:12:100,hard:3:100&sm=side&guard=off", &[(0, 400.0, -13.84), (0, 50.0, -13.98), (0, 3000.0, -15.91), (0, 2600.0, -36.26), (0, 3400.0, -36.28), (1, 50.0, -13.98), (1, 3000.0, -19.15), (1, 400.0, -26.59), (1, 2600.0, -36.26), (1, 3400.0, -36.28)]),
            ("tube=845&td=10&bm=60&bdb=12&guard=cap&order=tube,beef,sat,feed,conv,guard,pad", &[(0, 50.0, -16.71), (0, 400.0, -26.57), (0, 3000.0, -31.89), (1, 50.0, -15.70), (1, 3000.0, -34.28), (1, 400.0, -37.77), (1, 100.0, -49.42)]),
            ("tube=asym&td=24&tm=80&hp=200&guard=off", &[(0, 50.0, -14.05), (0, 400.0, -14.71), (0, 3000.0, -16.83), (0, 2600.0, -32.32), (0, 3400.0, -32.48), (1, 50.0, -13.93), (1, 3000.0, -18.98), (1, 400.0, -25.17), (1, 2950.0, -41.20), (1, 3050.0, -41.21)]),
        ];
        for (link, points) in CHROME {
            let mut st = to_dsp(&parsed(&format!("#v=1&n=X&{link}")).0, 48_000.0).unwrap();
            st.os = 3;
            let mut d = Dsp::new(48_000.0);
            d.set(&st);
            d.reset();
            let make = |a: [f64; 3]| -> Vec<f32> { (0..96_000).map(|i| (0..3).map(|k| a[k] * (std::f64::consts::TAU * [50.0, 400.0, 3000.0][k] * i as f64 / 48_000.0).sin()).sum::<f64>() as f32).collect() };
            let mut x = [make([0.2, 0.2, 0.15]), make([0.2, 0.05, -0.1])];
            let [l, r] = &mut x;
            d.process(l, r);
            for &(ch, hz, want) in points {
                let (mut re, mut im) = (0.0, 0.0);
                for (i, v) in x[ch][48_000..].iter().enumerate() { let p = std::f64::consts::TAU * hz * i as f64 / 48_000.0; re += *v as f64 * p.cos(); im += *v as f64 * p.sin(); }
                let got = 20.0 * (f64::hypot(re, im) / 24_000.0).log10();
                assert!((got - want).abs() < 0.1, "{link}: {hz} Hz on {ch} at {got:.2}, Chrome {want}");
            }
        }
    }

    #[test]
    fn guard_modes() {
        for (i, g) in GUARDS.iter().enumerate() {
            let (s, w) = parsed(&format!("#v=1&n=G&guard={g}"));
            assert!(s.guard == i as u8 && w.is_empty());
        }
    }

    #[test]
    fn oversampling_per_rate() {
        let got: Vec<u32> = [44_100, 48_000, 88_200, 96_000, 176_400, 192_000, 352_800, 384_000].map(|r| bae_os_for_rate(r)).to_vec();
        assert_eq!(got, [3, 3, 2, 2, 1, 1, 0, 0]);
    }

    #[test]
    fn invalid_settings_give_no_dsp() {
        let s = bae_settings { harm_kind: 1, harm_index: 6, ..Default::default() };
        assert!(unsafe { bae_dsp_new(48_000.0, &s) }.is_null());
        let s = bae_settings { drive_db: f32::NAN, ..Default::default() };
        assert!(unsafe { bae_dsp_new(48_000.0, &s) }.is_null());
        assert!(unsafe { bae_dsp_new(48_000.0, std::ptr::null()) }.is_null());
    }

    #[test]
    fn every_mode_processes_finite_audio() {
        for fs in [44_100.0, 96_000.0, 192_000.0] {
            for (kind, idx, sat) in [(0, 0, 0), (1, 0, 0), (1, 5, 0), (0, 0, 1), (1, 0, 2), (0, 0, 8)] {
                for feed in 0..=6u8 {
                    let mut s = bae_settings::default();
                    (s.harm_kind, s.harm_index, s.sat_on, s.band_shape, s.feed, s.bmode, s.drive_db) = (kind, idx, (sat > 0) as u8, [sat; 3], feed, 1, 12.0);
                    let d = unsafe { bae_dsp_new(fs, &s) };
                    assert!(!d.is_null());
                    let (mut l, mut r): (Vec<f32>, Vec<f32>) = (0..4096).map(|i| { let x = (i as f32 * 0.05).sin(); (x, -x) }).unzip();
                    unsafe { bae_dsp_process(d, l.as_mut_ptr(), r.as_mut_ptr(), 4096) };
                    assert!(l.iter().chain(&r).all(|x| x.is_finite() && x.abs() < 1.0));
                    unsafe { bae_dsp_free(d) };
                }
            }
        }
    }

    #[test]
    fn format_rejects_small_buffers() {
        let s = parsed("#v=1&n=Default&xf=light").0;
        let mut out = [0 as c_char; 8];
        assert_eq!(unsafe { bae_preset_format(&s, out.as_mut_ptr(), out.len()) }, -1);
        let mut out = [0 as c_char; 256];
        let n = unsafe { bae_preset_format(&s, out.as_mut_ptr(), out.len()) };
        assert_eq!(unsafe { CStr::from_ptr(out.as_ptr()) }.to_bytes().len(), n as usize);
    }

    #[test]
    fn set_matches_a_fresh_build_once_glides_finish() {
        let a = parsed("#v=1&n=A&xf=light&bm=40&bdb=6").0;
        let b = parsed("#v=1&n=B&tube=300b&td=3&xf=strong&bm=20&bdb=12").0;
        unsafe {
            let d = bae_dsp_new(48_000.0, &a);
            assert_eq!(bae_dsp_set(d, 48_000.0, &b), 0);
            let bad = bae_settings { harm_index: 9, harm_kind: 1, ..b };
            assert_eq!(bae_dsp_set(d, 48_000.0, &bad), -1);
            let fresh = bae_dsp_new(48_000.0, &b);
            let n = 48_000; // 1 s: past every glide and filter settle
            let (mut l1, mut r1): (Vec<f32>, Vec<f32>) = (0..n).map(|i| { let x = 0.5 * (i as f32 * 0.13).sin(); (x, x * 0.7) }).unzip();
            let (mut l2, mut r2) = (l1.clone(), r1.clone());
            bae_dsp_process(d, l1.as_mut_ptr(), r1.as_mut_ptr(), n as u32);
            bae_dsp_process(fresh, l2.as_mut_ptr(), r2.as_mut_ptr(), n as u32);
            for i in n - 4800..n { assert!((l1[i] - l2[i]).abs() < 1e-3 && (r1[i] - r2[i]).abs() < 1e-3, "{i}"); }
            bae_dsp_free(d);
            bae_dsp_free(fresh);
        }
    }

    #[test]
    fn oversampling_can_be_chosen() {
        let s = bae_settings { os: 4, harm_kind: 1, ..Default::default() };
        unsafe { let d = bae_dsp_new(48_000.0, &s); assert!(!d.is_null()); bae_dsp_free(d); }
        let s = bae_settings { os: 5, ..Default::default() };
        assert!(unsafe { bae_dsp_new(48_000.0, &s) }.is_null());
    }

    #[test]
    fn band_harmonics() {
        let of = |shape, drive_db| band_percent(&Band { shape, drive_db, mix: 1.0 });
        let tube = of(Shape::Tube(0), 0.0); // 300B: a triode, mostly 2nd
        assert!(tube[0] > tube[1] && tube[0] > 0.1, "{tube:?}");
        let soft = of(Shape::Sat(Sat::Soft), 6.0); // both sides alike: odd ones only
        assert!(soft[0] < 0.01 && soft[1] > 5.0, "{soft:?}");
        assert!(of(Shape::Off, 0.0).iter().all(|&h| h < 0.001));
    }

    #[test]
    fn struct_size_matches_header() {
        assert_eq!(std::mem::size_of::<bae_settings>(), BAE_SETTINGS_SIZE);
    }
}
