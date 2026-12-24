// SPDX-License-Identifier: MPL-2.0
// eta-bae: BAE's DSP (dsp.rs, copied from bae-vst) and BAE's preset links (bae/preset.js rules)
// behind a C interface for BAE Player. Design: docs/designs/eta-bae.md, items 6 and 7.
// Keep bae_settings in step with include/bae_ffi.h.
#![allow(non_camel_case_types)]
#![allow(clippy::missing_safety_doc)]

#[allow(clippy::all)]
mod dsp;
#[cfg(test)]
mod safety;
#[cfg(test)]
mod alias;

use dsp::{Dsp, Feed, Harm, Sat, Settings};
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
    pub harm_kind: u8,  // 0 off, 1 tube, 2 custom, 3 saturator
    pub harm_index: u8, // 0 300B, 1 845, 2 6SN7, 3 12AU7, 4 tape, 5 vinyl
    pub sat: u8,        // 0 soft, 1 hard, 2 asym, 3 gentle
    pub drive_db: f32,
    pub mix: f32, // 0..1
    pub hp_hz: f32,
    pub levels: [f32; 5],
    pub phases: [f32; 5], // each 1 or -1
    pub feed: u8,         // 0 off, 1 light, 2 medium, 3 strong, 4 custom, 5 mono, 6 resistor
    pub feed_db: f32,
    pub feed_hz: f32,
    pub feed_us: f32,
    pub feed_res: f32,
    pub feed_src: f32,
    pub guard: u8, // 0 off, 1 limiter
    pub os: u8,    // log2 of the oversampling factor, 0..=4 (1x..16x); OS_AUTO picks by rate. Not in preset links.
    pub name: [u8; NAME_BYTES],
    // B-Mode's notch mode, after name so every older field keeps its place (added in 0.2).
    pub bell: u8,     // 0 the shelf, 1 the notch
    pub bell_hz: f32, // 10..40000
    pub bell_db: f32, // -10..10
    pub bell_q: f32,  // 0.1..20
}

const TUBES: [&str; 6] = ["300b", "845", "6sn7", "12au7", "tape", "vinyl"];
const SATS: [&str; 4] = ["soft", "hard", "asym", "gentle"];
const FEEDS: [&str; 7] = ["off", "light", "medium", "strong", "custom", "mono", "resistor"];
const LEVELS: [f32; 5] = [-40.0, -58.0, -73.0, -86.0, -98.0];

impl Default for bae_settings {
    // The link defaults (bae/preset.js DEFAULTS), not dsp::Settings::default.
    fn default() -> Self {
        bae_settings {
            gain_db: 0.0, bmode: 0, bmode_hz: 20.0, bmode_db: 12.0,
            harm_kind: 0, harm_index: 0, sat: 0, drive_db: 0.0, mix: 1.0, hp_hz: 150.0,
            levels: LEVELS, phases: [1.0; 5],
            feed: 0, feed_db: 6.0, feed_hz: 700.0, feed_us: 280.0, feed_res: 6.0, feed_src: 0.0,
            guard: 1, os: OS_AUTO, name: [0; NAME_BYTES],
            bell: 0, bell_hz: 1000.0, bell_db: -6.0, bell_q: 2.0,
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

/// The oversampling `os` asks for (log2, or OS_AUTO) as it runs at `fs`: at most 3.1 MHz, and 1.6 MHz
/// where the effects themselves run past 500 kHz. Then two Dsps (a switch runs the old one and the new) take under
/// half a core of an M1 with every effect on.
pub fn os_used(fs: f32, os: u8) -> usize {
    let mut k = if os == OS_AUTO { os_for_rate(fs) } else { os as usize };
    let most = if fs > 500_000.0 { 1_600_000.0 } else { 3_100_000.0 };
    while k > 0 && fs * (1 << k) as f32 > most { k -= 1 }
    k
}

fn within(x: f32, lo: f32, hi: f32) -> bool { x.is_finite() && x >= lo && x <= hi }

/// Checks every field (codes, indices, ranges, finiteness) before anything reaches dsp.rs.
fn to_dsp(s: &bae_settings, fs: f32) -> Option<Settings> {
    let ok = within(fs, 8_000.0, 1_536_000.0)
        && within(s.gain_db, -20.0, 20.0)
        && s.bmode <= 1 && within(s.bmode_hz, 5.0, 500.0) && within(s.bmode_db, -12.0, 12.0)
        && s.harm_kind <= 3 && s.harm_index <= 5 && s.sat <= 3
        && within(s.drive_db, 0.0, 24.0) && within(s.mix, 0.0, 1.0) && within(s.hp_hz, 60.0, 1200.0)
        && s.levels.iter().all(|&l| within(l, -130.0, -10.0))
        && s.phases.iter().all(|&p| p == 1.0 || p == -1.0)
        && s.feed <= 6 && within(s.feed_db, 1.0, 15.0) && within(s.feed_hz, 300.0, 2000.0)
        && within(s.feed_us, 100.0, 700.0) && within(s.feed_res, 0.0, 6.0) && within(s.feed_src, -1.0, 3.0)
        && s.guard <= 1 && (s.os <= 4 || s.os == OS_AUTO)
        && s.bell <= 1 && within(s.bell_hz, 10.0, 40000.0) && within(s.bell_db, -10.0, 10.0) && within(s.bell_q, 0.1, 20.0);
    if !ok { return None; }
    let sat = [Sat::Soft, Sat::Hard, Sat::Asym, Sat::Gentle][s.sat as usize];
    Some(Settings {
        gain_db: s.gain_db,
        bmode: s.bmode == 1,
        bmode_hz: s.bmode_hz,
        bmode_db: s.bmode_db,
        bell: s.bell == 1,
        bell_hz: s.bell_hz,
        bell_db: s.bell_db,
        bell_q: s.bell_q,
        harm: match s.harm_kind { 0 => Harm::Off, 1 => Harm::Tube(s.harm_index as usize), 2 => Harm::Custom, _ => Harm::Sat(sat) },
        drive_db: s.drive_db,
        mix: s.mix,
        hp_hz: s.hp_hz,
        levels: s.levels,
        phases: s.phases,
        feed: [Feed::Off, Feed::Light, Feed::Medium, Feed::Strong, Feed::Custom, Feed::Mono, Feed::Resistor][s.feed as usize],
        feed_db: s.feed_db,
        feed_hz: s.feed_hz,
        feed_us: s.feed_us,
        feed_res: s.feed_res,
        feed_src: s.feed_src,
        guard: s.guard == 1,
        os: os_used(fs, s.os),
    })
}

/// A Dsp for `fs` with settings `s`, or null if anything in `s` is invalid. Allocates: never call
/// on the real-time thread.
#[no_mangle]
pub unsafe extern "C" fn bae_dsp_new(fs: f32, s: *const bae_settings) -> *mut Dsp {
    let Some(s) = s.as_ref() else { return std::ptr::null_mut() };
    let Some(st) = to_dsp(s, fs) else { return std::ptr::null_mut() };
    let mut d = Dsp::new(fs);
    d.set(&st);
    d.reset();
    Box::into_raw(Box::new(d))
}

/// Applies new settings to a running Dsp, as the VST does every callback: no allocation; changes glide
/// over dsp.rs's 30 ms fades. A new Harmonics curve costs well under a millisecond. Returns 0, or -1
/// (and changes nothing) if `s` is invalid. `fs` must be the rate `d` was built for. The oversampling stays what
/// `d` was built with: changing it empties the filters, which jumps. Fade over to a new Dsp for that (app/io.c).
#[no_mangle]
pub unsafe extern "C" fn bae_dsp_set(d: *mut Dsp, fs: f32, s: *const bae_settings) -> i32 {
    let (Some(d), Some(s)) = (d.as_mut(), s.as_ref()) else { return -1 };
    let Some(mut st) = to_dsp(s, fs) else { return -1 };
    st.os = d.os();
    d.set(&st);
    0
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

/// A tube table's 2nd to 6th harmonics at full swing: levels in dB below the tone, and phases
/// against harmonics.js's signs. The extension's Custom starts from these (popup.js customModel).
pub fn tube_model(tube: usize) -> ([f32; 5], [f32; 5]) {
    const CURVES: &[u8] = include_bytes!("curves.bin");
    const N: usize = 4097;
    const SIGNS: [f64; 5] = [-1.0, -1.0, 1.0, 1.0, -1.0];
    let point = |i: usize| f32::from_le_bytes(CURVES[(tube * N + i) * 4..(tube * N + i) * 4 + 4].try_into().unwrap()) as f64;
    let at = |x: f64| { // linear between points, as a WaveShaper; the table spans -2..2
        let p = (x / 2.0 + 1.0) / 2.0 * (N - 1) as f64;
        let i = (p.floor() as usize).min(N - 2);
        point(i) + (point(i + 1) - point(i)) * (p - i as f64)
    };
    let mut co = [0.0f64; 7];
    let steps = 2048;
    for n in 0..=steps {
        let t = std::f64::consts::PI * n as f64 / steps as f64;
        let y = at(t.cos()) * if n == 0 || n == steps { 0.5 } else { 1.0 };
        for (k, c) in co.iter_mut().enumerate().skip(1) { *c += y * (k as f64 * t).cos(); }
    }
    let (mut levels, mut phases) = ([0.0f32; 5], [1.0f32; 5]);
    for k in 2..=6 {
        levels[k - 2] = (20.0 * (co[k].abs().max(1e-9) / co[1]).log10()).round() as f32;
        phases[k - 2] = if co[k].signum() == SIGNS[k - 2] { 1.0 } else { -1.0 };
    }
    (levels, phases)
}

#[no_mangle]
pub unsafe extern "C" fn bae_tube_model(tube: u8, levels: *mut f32, phases: *mut f32) -> i32 {
    if tube > 5 || levels.is_null() || phases.is_null() { return -1; }
    let (l, p) = tube_model(tube as usize);
    std::ptr::copy_nonoverlapping(l.as_ptr(), levels, 5);
    std::ptr::copy_nonoverlapping(p.as_ptr(), phases, 5);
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

fn list5(v: &str, ok: impl Fn(&str) -> Option<f32>) -> Option<[f32; 5]> {
    let parts: Vec<&str> = v.split(',').collect();
    if parts.len() != 5 { return None; }
    let mut out = [0.0; 5];
    for (o, p) in out.iter_mut().zip(parts) { *o = ok(p)?; }
    Some(out)
}

/// Field order: preset.js FIELDS. Reading and writing both follow it.
/// eta-bae adds B-Mode's notch at the end (bk, nhz, ndb, nq): the extension and the VST ignore keys they don't know.
const KEYS: [&str; 20] = ["tube", "td", "tm", "hp", "tc", "tp", "xf", "fdb", "fhz", "fus", "fres", "fsrc", "bm", "bdb", "guard", "order",
                          "bk", "nhz", "ndb", "nq"];

/// Applies one key's value to `s` if it is valid. Ok(()) applied; Err(()) dropped (default kept).
fn apply(s: &mut bae_settings, key: &str, v: &str) -> Result<(), ()> {
    let set = |f: Option<f32>, dst: &mut f32| f.map(|x| *dst = x).ok_or(());
    match key {
        "tube" => {
            if v == "off" { s.harm_kind = 0; }
            else if let Some(i) = TUBES.iter().position(|&t| t == v) { s.harm_kind = 1; s.harm_index = i as u8; }
            else if v == "custom" { s.harm_kind = 2; }
            else if let Some(i) = SATS.iter().position(|&t| t == v) { s.harm_kind = 3; s.sat = i as u8; }
            else { return Err(()); }
            Ok(())
        }
        "td" => set(num_ok(v, 0.0, 24.0, 0.5), &mut s.drive_db),
        "tm" => num_ok(v, 0.0, 100.0, 1.0).map(|x| s.mix = x / 100.0).ok_or(()),
        "hp" => set(num_ok(v, 60.0, 1200.0, 10.0), &mut s.hp_hz),
        "tc" => list5(v, |p| if p.is_empty() { None } else { let n = js_number(p); (-130.0..=-10.0).contains(&n).then_some(n as f32) })
            .map(|l| s.levels = l).ok_or(()),
        "tp" => list5(v, |p| match p { "1" => Some(1.0), "-1" => Some(-1.0), _ => None }).map(|l| s.phases = l).ok_or(()),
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
        "guard" => match v { "limiter" | "cap" => { s.guard = 1; Ok(()) } "off" => { s.guard = 0; Ok(()) } _ => Err(()) },
        "bk" => match v { "notch" => { s.bell = 1; Ok(()) } "shelf" => { s.bell = 0; Ok(()) } _ => Err(()) },
        "nhz" => set(num_ok(v, 10.0, 40000.0, 1.0), &mut s.bell_hz),
        "ndb" => set(num_ok(v, -10.0, 10.0, 0.5), &mut s.bell_db),
        "nq" => set(num_ok(v, 0.1, 20.0, 0.1), &mut s.bell_q),
        _ => Err(()),
    }
}

/// How a link was read: Ok with any warnings, or rejected with the reason.
pub fn parse(text: &str) -> Result<(bae_settings, Vec<String>), String> {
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
        if key == "order" { warnings.push("stage order isn't supported; ignored".to_string()); continue; }
        if apply(&mut s, key, v).is_err() { warnings.push(format!("{key}={v} isn't valid; kept the default")); }
        else if key == "guard" && v == "cap" { warnings.push("peak guard \"gain limit\" isn't supported; using the limiter".to_string()); }
    }
    for (k, _) in &pairs {
        if k != "v" && k != "n" && !KEYS.contains(&k.as_str()) && !warnings.iter().any(|w| w.starts_with(&format!("{k} "))) {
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
    let tube = match s.harm_kind { 0 => "off", 1 => TUBES[s.harm_index as usize], 2 => "custom", _ => SATS[s.sat as usize] };
    if tube != "off" { put("tube", tube.into()); }
    if s.drive_db != d.drive_db { put("td", num_str(s.drive_db)); }
    let tm = (s.mix * 100.0).round();
    if tm != 100.0 { put("tm", num_str(tm)); }
    if s.hp_hz != d.hp_hz { put("hp", num_str(s.hp_hz)); }
    if s.levels != d.levels { put("tc", s.levels.iter().map(|&l| num_str(l)).collect::<Vec<_>>().join(",")); }
    if s.phases != d.phases { put("tp", s.phases.iter().map(|&p| num_str(p)).collect::<Vec<_>>().join(",")); }
    if s.feed != 0 { put("xf", FEEDS[s.feed as usize].into()); }
    if s.feed_db != d.feed_db { put("fdb", num_str(s.feed_db)); }
    if s.feed_hz != d.feed_hz { put("fhz", num_str(s.feed_hz)); }
    if s.feed_us != d.feed_us { put("fus", num_str(s.feed_us)); }
    // BAE's links carry whole steps only (preset.js); the VST's 0.1 steps stay out of the link.
    if s.feed_res != d.feed_res && s.feed_res.fract() == 0.0 { put("fres", num_str(s.feed_res)); }
    if s.feed_src != d.feed_src && s.feed_src.fract() == 0.0 { put("fsrc", num_str(s.feed_src)); }
    if s.bmode == 1 { put("bm", num_str(s.bmode_hz)); }
    if s.bmode_db != d.bmode_db { put("bdb", num_str(s.bmode_db)); }
    if s.guard == 0 { put("guard", "off".into()); }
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

    const BAE_SETTINGS_SIZE: usize = 272; // include/bae_ffi.h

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
    fn custom_harmonics_round_trip() { // bae/test/preset.js:37-38
        let link = "https://bestaudioenhancer.com/p#v=1&n=Bars&tube=custom&tc=-30%2C-50%2C-70%2C-90%2C-110&tp=1%2C-1%2C1%2C-1%2C1";
        let (s, _) = parsed(link);
        assert_eq!(s.levels, [-30.0, -50.0, -70.0, -90.0, -110.0]);
        assert_eq!(s.phases, [1.0, -1.0, 1.0, -1.0, 1.0]);
        assert_eq!(format(&s).unwrap(), link);
    }

    #[test]
    fn default_preset_round_trips() {
        let link = "https://bestaudioenhancer.com/p#v=1&n=Default&xf=light&bm=40&bdb=6";
        assert_eq!(format(&parsed(link).0).unwrap(), link);
    }

    #[test]
    fn guard_cap_reads_as_limiter() {
        let (s, w) = parsed("#v=1&n=G&guard=cap");
        assert_eq!(s.guard, 1);
        assert_eq!(w.len(), 1);
        let (s, _) = parsed("#v=1&n=G&guard=off");
        assert_eq!(s.guard, 0);
        assert!(format(&s).unwrap().ends_with("&guard=off"));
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
            for (kind, idx, sat) in [(0, 0, 0), (1, 0, 0), (1, 5, 0), (2, 0, 0), (3, 0, 1), (3, 0, 2)] {
                for feed in 0..=6u8 {
                    let mut s = bae_settings::default();
                    (s.harm_kind, s.harm_index, s.sat, s.feed, s.bmode, s.drive_db) = (kind, idx, sat, feed, 1, 5.0);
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
    fn tube_models_look_like_tubes() {
        let (l, p) = tube_model(0); // 300B: a triode, mostly 2nd
        assert!(l[0] > l[1] && l[0] > -60.0, "{l:?}");
        assert!(p.iter().all(|&x| x == 1.0 || x == -1.0));
        let mut buf = ([0f32; 5], [0f32; 5]);
        assert_eq!(unsafe { bae_tube_model(6, buf.0.as_mut_ptr(), buf.1.as_mut_ptr()) }, -1);
    }

    #[test]
    fn struct_size_matches_header() {
        assert_eq!(std::mem::size_of::<bae_settings>(), BAE_SETTINGS_SIZE);
    }
}
