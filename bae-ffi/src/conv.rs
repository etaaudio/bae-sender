// SPDX-License-Identifier: MPL-2.0
// Convolution with the user's own impulse response, as BAE for Chrome's (page.js: conv, shapedIr; ir.js: the limits).
// The file comes from anywhere: parse() takes any bytes and never panics (a panic would end baed).
//
// The response has nothing above half its own rate, so where the effects run at twice that rate or more the wet sound is
// worked out at a lower one, 2^k times down. It runs as two sets of equal blocks: short ones for the start of the
// response, 16 times longer ones for the rest. Each block's work is spread over the next, so no callback is much
// dearer than another. The whole stage comes out late by the same amount, wet and dry (Conv::late: about 12 ms).
use std::f64::consts::PI;

pub const MAX_BYTES: usize = 16 * 1024 * 1024;
pub const MAX_SECONDS: f64 = 10.0;
const HIGHEST: f64 = 96_000.0; // what a response made at a higher rate than this has above 48 kHz is left out: nobody hears it, and it costs most
const LOUDEST: f64 = 4.0; // as it is in the file (norm off): at most 12 dB louder than what goes in, for noise

pub struct Ir { pub rate: u32, pub ch: Vec<Vec<f32>> }

#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Channels { File, Left, Right, Swap }

// What is done to the response before it's used; a change takes a new Dsp. Delay in ms, length 0.1..=1 of the file.
#[derive(Clone, Copy, PartialEq, Debug)]
pub struct Shaping { pub channels: Channels, pub norm: bool, pub length: f32, pub delay_ms: f32 }

impl Ir {
    /// A WAV: 8 to 32-bit PCM or 32/64-bit float, mono or stereo, up to 10 seconds and 16 MB.
    pub fn parse(b: &[u8]) -> Result<Ir, String> {
        let bad = |s: &str| Err(s.to_string());
        let u16at = |o: usize| b.get(o..o + 2).map(|v| u16::from_le_bytes([v[0], v[1]]));
        let u32at = |o: usize| b.get(o..o + 4).map(|v| u32::from_le_bytes([v[0], v[1], v[2], v[3]]));
        if b.len() > MAX_BYTES { return bad("That file is over 16 MB. Use a shorter response.") }
        if b.get(..4) != Some(b"RIFF") || b.get(8..12) != Some(b"WAVE") { return bad("That isn't a WAV file.") }
        let (mut fmt, mut data) = (None, None);
        let mut o = 12;
        while let (Some(id), Some(size)) = (b.get(o..o + 4), u32at(o + 4)) {
            let (at, size) = (o + 8, size as usize);
            if id == b"fmt " && fmt.is_none() { fmt = Some(at) }
            if id == b"data" { data = Some(&b[at..at.saturating_add(size).min(b.len())]); break }
            o = at.saturating_add(size).saturating_add(size & 1);
        }
        let (Some(f), Some(data)) = (fmt, data) else { return bad("That WAV file is broken: a part is missing.") };
        let (Some(mut tag), Some(n), Some(rate), Some(bits)) = (u16at(f), u16at(f + 2), u32at(f + 4), u16at(f + 14)) else { return bad("That WAV file is broken.") };
        if tag == 0xfffe { tag = u16at(f + 24).unwrap_or(0) } // "extensible": the real kind comes later
        if n == 0 || n > 2 { return Err(format!("That file has {n} channels. Use a mono or stereo response.")) }
        if !(8_000..=768_000).contains(&rate) { return Err(format!("That file's sample rate, {rate} Hz, can't be used.")) }
        let (n, wide) = (n as usize, bits as usize / 8);
        let read: fn(&[u8]) -> f32 = match (tag, bits) {
            (1, 8) => |v| (v[0] as f32 - 128.0) / 128.0,
            (1, 16) => |v| i16::from_le_bytes([v[0], v[1]]) as f32 / 32768.0,
            (1, 24) => |v| (i32::from_le_bytes([0, v[0], v[1], v[2]]) >> 8) as f32 / 8_388_608.0,
            (1, 32) => |v| (i32::from_le_bytes([v[0], v[1], v[2], v[3]]) as f64 / 2_147_483_648.0) as f32,
            (3, 32) => |v| f32::from_le_bytes([v[0], v[1], v[2], v[3]]),
            (3, 64) => |v| f64::from_le_bytes([v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]]) as f32,
            _ => return bad("That kind of WAV can't be read. Use 16, 24 or 32-bit PCM, or float."),
        };
        let frames = data.len() / (wide * n);
        if frames == 0 { return bad("That file has no sound in it.") }
        let seconds = frames as f64 / rate as f64;
        if seconds > MAX_SECONDS { return Err(format!("That response is {seconds:.1} s long. Use one of 10 seconds or less.")) }
        let mut ch = vec![Vec::with_capacity(frames); n];
        for frame in data.chunks_exact(wide * n) { for (c, v) in ch.iter_mut().zip(frame.chunks_exact(wide)) { c.push(read(v)) } }
        let all = || ch.iter().flatten();
        if !all().all(|v| v.is_finite() && v.abs() < 1e6) { return bad("That file is broken: some samples aren't numbers.") }
        if all().all(|v| v.abs() < 1e-7) { return bad("That file is silent.") }
        Ok(Ir { rate, ch })
    }

    /// As ir.js: "stereo · 48 kHz · 4096 samples (0.09 s)".
    pub fn info(&self) -> String {
        let n = self.ch[0].len();
        format!("{} · {} kHz · {n} samples ({:.2} s)", if self.ch.len() == 1 { "mono" } else { "stereo" }, self.rate as f64 / 1000.0, n as f64 / self.rate as f64)
    }

    // The response at `rate`, starting `early` samples before its first one (what resampling rings ahead).
    fn shaped(&self, s: Shaping, rate: f64) -> (Vec<Vec<f32>>, usize) {
        let from = self.rate as f64;
        let all = self.ch[0].len();
        let len = ((all as f64 * s.length as f64).round() as usize).clamp(1, all);
        let two = self.ch.len() > 1;
        let pick: &[usize] = match s.channels { Channels::Left => &[0], Channels::Right if two => &[1], Channels::Swap if two => &[1, 0], _ if two => &[0, 1], _ => &[0] };
        let mut ch: Vec<Vec<f32>> = pick.iter().map(|&i| self.ch[i][..len].to_vec()).collect();
        if len < all { // cut short: 5 ms down to nothing
            let fade = ((from * 0.005).round() as usize).min(len);
            for c in &mut ch { for k in 0..fade { c[len - 1 - k] *= k as f32 / fade as f32 } }
        }
        let energy = |c: &[f32]| c.iter().map(|&v| v as f64 * v as f64).sum::<f64>();
        // Web Audio's normalize: a level that suits a response's length and strength, worked out from the file at 48 kHz, where
        // Chrome's engine usually runs: what a file has past hearing doesn't count. The same at any rate here. Without it the
        // response sounds as the file has it at any rate too (Chrome's gets louder where its engine runs faster than the file).
        let gain = if s.norm {
            let heard = |c: &Vec<f32>| if from == 48_000.0 { energy(c) } else { energy(&resample(c, from, 48_000.0).0) * from / 48_000.0 };
            let rms = (ch.iter().map(heard).sum::<f64>() / (ch.len() * len) as f64).sqrt().max(0.000125);
            10f64.powf(-58.0 / 20.0) / rms * 44_100.0 / rate
        } else {
            let most = ch.iter().map(|c| energy(c).sqrt()).fold(0.0, f64::max);
            from / rate * (LOUDEST / most.max(1e-9)).min(1.0)
        };
        let mut early = 0;
        if rate != from || from > HIGHEST { for c in &mut ch { (*c, early) = resample(c, from, rate) } }
        let wait = vec![0.0; (s.delay_ms as f64 / 1000.0 * rate).round() as usize];
        for c in &mut ch { c.iter_mut().for_each(|v| *v = (*v as f64 * gain) as f32); if !wait.is_empty() { c.splice(0..0, wait.iter().copied()); } }
        (ch, early)
    }
}

fn kaiser(x: f64, beta: f64) -> f64 { // x -1..=1
    let i0 = |v: f64| { let (mut sum, mut t, mut k) = (1.0, 1.0, 1.0); while t > 1e-12 * sum { t *= (v / (2.0 * k)).powi(2); sum += t; k += 1.0 } sum };
    i0(beta * (1.0 - x * x).max(0.0).sqrt()) / i0(beta)
}
fn sinc(x: f64) -> f64 { if x == 0.0 { 1.0 } else { (PI * x).sin() / (PI * x) } }

// Windowed sinc, flat to 0.455 of the lowest of the two rates and HIGHEST, from a table of 512 steps between two samples.
fn resample(x: &[f32], from: f64, to: f64) -> (Vec<f32>, usize) {
    const STEPS: usize = 512;
    let squeeze = (from / to.min(HIGHEST)).max(1.0);
    let half = (64.0 * squeeze).ceil() as usize;
    let f = 0.955 / squeeze; // the cutoff, against half the input's rate
    let table: Vec<Vec<f32>> = (0..=STEPS).map(|s| (0..2 * half).map(|j| {
        let t = j as f64 - (half - 1) as f64 - s as f64 / STEPS as f64; // from the wanted moment to input j
        (f * sinc(f * t) * kaiser(t / half as f64, 9.0)) as f32
    }).collect()).collect();
    let early = (half as f64 * to / from).ceil() as usize;
    let n = early + (x.len() as f64 * to / from).ceil() as usize + early;
    let at = |i: usize| {
        let p = (i as f64 - early as f64) * from / to;
        let (whole, part) = (p.floor(), (p - p.floor()) * STEPS as f64);
        let (s, u, first) = (part as usize, part.fract() as f32, whole as isize - (half as isize - 1));
        let (a, b) = (&table[s], &table[(s + 1).min(STEPS)]);
        let (lo, hi) = ((-first).clamp(0, 2 * half as isize) as usize, (x.len() as isize - first).clamp(0, 2 * half as isize) as usize);
        if lo >= hi { return 0.0 }
        let x = &x[(first + lo as isize) as usize..][..hi - lo];
        let dot = |h: &[f32]| x.iter().zip(&h[lo..hi]).map(|(x, h)| x * h).sum::<f32>();
        let (p, q) = (dot(a), dot(b));
        p + u * (q - p)
    };
    let mut y = vec![0.0; n];
    std::thread::scope(|on| for (k, part) in y.chunks_mut(n.div_ceil(4).max(20_000)).enumerate() { // a long file at a high rate takes seconds on one core
        let at = &at;
        on.spawn(move || { let from = k * n.div_ceil(4).max(20_000); for (i, v) in part.iter_mut().enumerate() { *v = at(from + i) } });
    });
    (y, early)
}

// A complex FFT of 2^n points, real and imaginary parts apart.
struct Fft { n: usize, tw: Vec<(Vec<f32>, Vec<f32>)> }

impl Fft {
    fn new(n: usize) -> Fft {
        let mut tw = vec![];
        let mut half = 1;
        while half < n { tw.push((0..half).map(|k| { let a = -PI * k as f64 / half as f64; (a.cos() as f32, a.sin() as f32) }).unzip()); half *= 2 }
        Fft { n, tw }
    }
    fn run(&self, re: &mut [f32], im: &mut [f32]) {
        let shift = usize::BITS - self.n.trailing_zeros();
        for i in 0..self.n { let j = i.reverse_bits() >> shift; if i < j { re.swap(i, j); im.swap(i, j) } }
        for (wr, wi) in &self.tw {
            let half = wr.len();
            for (re, im) in re.chunks_exact_mut(2 * half).zip(im.chunks_exact_mut(2 * half)) {
                let ((ar, br), (ai, bi)) = (re.split_at_mut(half), im.split_at_mut(half));
                for ((((ar, br), (ai, bi)), wr), wi) in ar.iter_mut().zip(br).zip(ai.iter_mut().zip(bi)).zip(wr).zip(wi) {
                    let (tr, ti) = (*br * wr - *bi * wi, *br * wi + *bi * wr);
                    (*br, *bi) = (*ar - tr, *ai - ti);
                    *ar += tr; *ai += ti;
                }
            }
        }
    }
}

// Convolution in blocks of p samples (overlap-save), left and right in one FFT; comes out 2p samples late.
struct Blocks {
    p: usize, n: usize, // block size, how many
    fft: Fft,
    h: [Vec<f32>; 2], // the response's spectra: per block p + 1 real parts, then as many imaginary
    x: [Vec<f32>; 2], // the sound's, the newest at `newest`
    newest: usize,
    sum: [Vec<f32>; 2],
    input: [Vec<f32>; 2], // the block before and this one
    out: [Vec<f32>; 2],
    re: Vec<f32>, im: Vec<f32>,
    i: usize, done: usize,
}

impl Blocks {
    fn new(p: usize, taps: [&[f32]; 2]) -> Blocks {
        let n = taps[0].len().div_ceil(p).max(1);
        let w = 2 * (p + 1);
        let two = |len: usize| [vec![0.0; len], vec![0.0; len]];
        let mut b = Blocks { p, n, fft: Fft::new(2 * p), h: two(n * w), x: two(n * w), newest: 0, sum: two(w), input: two(2 * p), out: two(p), re: vec![0.0; 2 * p], im: vec![0.0; 2 * p], i: 0, done: 0 };
        for q in 0..n {
            for c in 0..2 { let part = &taps[c][(q * p).min(taps[c].len())..((q + 1) * p).min(taps[c].len())]; b.input[c][..part.len()].copy_from_slice(part); b.input[c][part.len()..].fill(0.0) }
            let mut h = std::mem::take(&mut b.h);
            b.spectra(&mut h, q);
            b.h = h;
        }
        b.input.iter_mut().for_each(|v| v.fill(0.0));
        b
    }

    // The two real channels of `input`, as spectra, into block q of `to`.
    fn spectra(&mut self, to: &mut [Vec<f32>; 2], q: usize) {
        let (p, w) = (self.p, 2 * (self.p + 1));
        self.re.copy_from_slice(&self.input[0]);
        self.im.copy_from_slice(&self.input[1]);
        self.fft.run(&mut self.re, &mut self.im);
        let [l, r] = to;
        let ((lr, li), (rr, ri)) = (l[q * w..][..w].split_at_mut(p + 1), r[q * w..][..w].split_at_mut(p + 1));
        for k in 0..=p {
            let j = (2 * p - k) % (2 * p);
            let (a, b, c, d) = (self.re[k], self.im[k], self.re[j], self.im[j]);
            (lr[k], li[k]) = (0.5 * (a + c), 0.5 * (b - d));
            (rr[k], ri[k]) = (0.5 * (b + d), 0.5 * (c - a));
        }
    }

    fn step(&mut self, v: [f32; 2]) -> [f32; 2] {
        let p = self.p;
        let out = [self.out[0][self.i], self.out[1][self.i]];
        for (into, v) in self.input.iter_mut().zip(v) { into[p + self.i] = v }
        self.i += 1;
        while self.done * p < self.n * self.i { // this block's share of the work: all n done by its end
            let w = 2 * (p + 1);
            let at = (self.newest + self.done) % self.n;
            for c in 0..2 {
                let ((hr, hi), (xr, xi), (sr, si)) = (self.h[c][self.done * w..][..w].split_at(p + 1), self.x[c][at * w..][..w].split_at(p + 1), self.sum[c].split_at_mut(p + 1));
                for (((((sr, si), hr), hi), xr), xi) in sr.iter_mut().zip(si).zip(hr).zip(hi).zip(xr).zip(xi) { *sr += hr * xr - hi * xi; *si += hr * xi + hi * xr }
            }
            self.done += 1;
        }
        if self.i == p { self.turn() }
        out
    }

    // A block is full: what was summed up over it becomes sound, and its own spectra join.
    fn turn(&mut self) {
        let p = self.p;
        for k in 0..=p {
            let (a, b, c, d) = (self.sum[0][k], self.sum[0][p + 1 + k], self.sum[1][k], self.sum[1][p + 1 + k]);
            // backwards by swapping the parts: re and im change places in and out
            (self.im[k], self.re[k]) = (a - d, b + c);
            if k > 0 && k < p { (self.im[2 * p - k], self.re[2 * p - k]) = (a + d, c - b) }
        }
        self.fft.run(&mut self.re, &mut self.im);
        let scale = 1.0 / (2 * p) as f32;
        for j in 0..p { self.out[0][j] = self.im[p + j] * scale; self.out[1][j] = self.re[p + j] * scale }
        self.sum.iter_mut().for_each(|s| s.fill(0.0));
        self.newest = (self.newest + self.n - 1) % self.n;
        let mut x = std::mem::take(&mut self.x);
        self.spectra(&mut x, self.newest);
        self.x = x;
        self.input.iter_mut().for_each(|v| v.copy_within(p.., 0));
        (self.i, self.done) = (0, 0);
    }
}

const LOBES: usize = 16; // the filter down and up again: this many samples of the lower rate long

pub struct Conv {
    m: usize, // the wet sound is worked out at 1/m of the rate
    blocks: Vec<Blocks>,
    fir: Vec<f32>,
    down: [Vec<f32>; 2], at: usize,
    up: [[f32; LOBES + 1]; 2],
    phase: usize,
    dry: [Vec<f32>; 2], dry_at: usize,
    pub mix: f32, pub trim: f32, pub to: [f32; 2],
    tail: usize,
}

impl Conv {
    pub fn new(fs: f64, ir: &Ir, s: Shaping) -> Conv {
        let mut m = 1;
        while fs / (2 * m) as f64 >= (2.0 * (ir.rate as f64).min(HIGHEST)).max(44_100.0) { m *= 2 }
        let r = fs / m as f64;
        let (taps, early) = ir.shaped(s, r);
        let (l, r_) = (&taps[0][..], &taps[taps.len() - 1][..]);
        let p = if r < 88_200.0 { 256 } else if r < 176_400.0 { 512 } else { 1024 };
        let long = (16 * p).min(8192);
        let cut = (2 * long - 2 * p).min(l.len()); // the long blocks come out 2 * long late: they start where that is on time
        let mut blocks = vec![Blocks::new(p, [&l[..cut], &r_[..cut]])];
        if cut < l.len() { blocks.push(Blocks::new(long, [&l[cut..], &r_[cut..]])) }
        let half = (LOBES / 2 * m) as f64;
        let fir: Vec<f32> = (0..=LOBES * m).map(|i| { let t = i as f64 - half; (sinc(t / m as f64) / m as f64 * kaiser(t / half, 11.5)) as f32 }).collect();
        let late = m * (2 * p + early) + if m > 1 { LOBES * m } else { 0 };
        Conv {
            m, blocks, down: [vec![0.0; 2 * fir.len()], vec![0.0; 2 * fir.len()]], fir, at: 0, up: [[0.0; LOBES + 1]; 2], phase: 0,
            dry: [vec![0.0; late], vec![0.0; late]], dry_at: 0, mix: 0.0, trim: 1.0, to: [0.0, 1.0], tail: late + m * (taps[0].len() + 2 * long),
        }
    }

    /// How many samples late the stage comes out.
    #[cfg(test)]
    pub fn late(&self) -> usize { self.dry[0].len() }
    /// After this many samples of silence nothing is left in it.
    pub fn tail(&self) -> usize { self.tail }

    /// Left and right through the stage; `glide` moves Mix and Output trim.
    #[inline]
    pub fn run(&mut self, x: [f32; 2], glide: f32) -> [f32; 2] {
        self.mix += (self.to[0] - self.mix) * glide;
        self.trim += (self.to[1] - self.trim) * glide;
        let wet = if self.m == 1 { self.slow(x) } else {
            let n = self.fir.len();
            self.at = if self.at == 0 { n - 1 } else { self.at - 1 }; // newest first, each twice over: one window
            for c in 0..2 { self.down[c][self.at] = x[c]; self.down[c][self.at + n] = x[c] }
            if self.phase == 0 {
                let low = [0, 1].map(|c| self.down[c][self.at..][..n].iter().zip(&self.fir).map(|(a, b)| a * b).sum::<f32>());
                let w = self.slow(low);
                for c in 0..2 { self.up[c].copy_within(..LOBES, 1); self.up[c][0] = w[c] }
            }
            let out = [0, 1].map(|c| self.m as f32 * self.up[c].iter().zip(self.fir[self.phase..].iter().step_by(self.m)).map(|(a, b)| a * b).sum::<f32>());
            self.phase = (self.phase + 1) % self.m;
            out
        };
        let i = self.dry_at;
        self.dry_at = (i + 1) % self.dry[0].len();
        [0, 1].map(|c| { let dry = std::mem::replace(&mut self.dry[c][i], x[c]); dry + self.mix * (self.trim * wet[c] - dry) })
    }

    fn slow(&mut self, v: [f32; 2]) -> [f32; 2] {
        self.blocks.iter_mut().fold([0.0; 2], |sum, b| { let o = b.step(v); [sum[0] + o[0], sum[1] + o[1]] })
    }
}

#[cfg(test)]
pub mod tests {
    use super::*;

    pub fn wav(rate: u32, ch: &[Vec<f32>]) -> Vec<u8> { // 32-bit float
        let n = ch.len() as u32;
        let size = ch[0].len() as u32 * 4 * n;
        let mut b = b"RIFF".to_vec();
        b.extend((36 + size).to_le_bytes()); b.extend(b"WAVEfmt "); b.extend(16u32.to_le_bytes()); b.extend(3u16.to_le_bytes()); b.extend((n as u16).to_le_bytes());
        b.extend(rate.to_le_bytes()); b.extend((rate * 4 * n).to_le_bytes()); b.extend((4 * n as u16).to_le_bytes()); b.extend(32u16.to_le_bytes()); b.extend(b"data"); b.extend(size.to_le_bytes());
        for i in 0..ch[0].len() { for c in ch { b.extend(c[i].to_le_bytes()) } }
        b
    }
    pub fn noise(n: usize, mut seed: u32) -> Vec<f32> { (0..n).map(|_| { seed = seed.wrapping_mul(1664525).wrapping_add(1013904223); seed as i32 as f32 / 2147483648.0 }).collect() }
    pub const PLAIN: Shaping = Shaping { channels: Channels::File, norm: false, length: 1.0, delay_ms: 0.0 };

    fn play(c: &mut Conv, x: &[Vec<f32>; 2]) -> [Vec<f32>; 2] { let mut y = [vec![], vec![]]; for i in 0..x[0].len() { let o = c.run([x[0][i], x[1][i]], 1.0); y[0].push(o[0]); y[1].push(o[1]) } y }

    // Against the sum written out, short and long responses, left and right different.
    #[test]
    fn convolution_is_exact() {
        for (len, fs) in [(1, 48000u32), (300, 48000), (8000, 48000), (30000, 48000), (30000, 96000)] {
            let ir = Ir { rate: fs, ch: vec![noise(len, 1).iter().map(|v| v * 0.01).collect(), noise(len, 2).iter().map(|v| v * 0.005).collect()] };
            let mut c = Conv::new(fs as f64, &ir, PLAIN);
            c.to = [1.0, 1.0];
            let x = [noise(60000, 3), noise(60000, 4)];
            let y = play(&mut c, &x);
            for ch in 0..2 { for t in (100..60000 - c.late()).step_by(997) {
                let want: f64 = (0..len.min(t + 1)).map(|k| ir.ch[ch][k] as f64 * x[ch][t - k] as f64).sum();
                assert!((y[ch][t + c.late()] as f64 - want).abs() < 2e-5, "{len} at {fs}, {t}: {} {want}", y[ch][t + c.late()]);
            } }
        }
    }

    // A single 1 in the file changes nothing, at any rate: same level, same moment as the dry sound, wherever it's worked out.
    #[test]
    fn one_sample_is_no_change() {
        for rate in [44100u32, 48000, 96000, 192000] { for fs in [44100u32, 48000, 88200, 96000, 176400, 192000, 384000, 768000, 1536000] {
            let mut c = Conv::new(fs as f64, &Ir { rate, ch: vec![vec![1.0, 0.0, 0.0]] }, PLAIN);
            c.to = [1.0, 1.0];
            let n = fs as usize / 5;
            for hz in [40.0, 1000.0, 15000.0] {
                let x: Vec<f32> = (0..n).map(|i| (0.5 * (2.0 * PI * hz * i as f64 / fs as f64).sin()) as f32).collect();
                let y = play(&mut c, &[x.clone(), x.clone()]);
                let worst = (n / 2..n).map(|i| (y[0][i] - x[i - c.late()]).abs()).fold(0.0, f32::max);
                assert!(worst < 5e-4, "file {rate}, at {fs}, {hz} Hz: off by {worst}");
            }
            assert!(c.late() as f64 / (fs as f64) < 0.0155, "{} ms late", 1000.0 * c.late() as f64 / fs as f64);
        } }
    }

    // The settings do what Chrome's do.
    #[test]
    fn shaping() {
        let ir = Ir { rate: 48000, ch: vec![noise(4800, 1), noise(4800, 2)] };
        let (c, _) = ir.shaped(PLAIN, 48000.0);
        let k = c[0][5] / ir.ch[0][5];
        let energy: f32 = c.iter().map(|c| c.iter().map(|v| v * v).sum::<f32>()).fold(0.0, f32::max);
        assert!(k < 0.2 && (energy.sqrt() - 4.0).abs() < 0.01); // a loud file: held to +12 dB
        assert_eq!(ir.shaped(Shaping { channels: Channels::Swap, ..PLAIN }, 48000.0).0[0][5], c[1][5]);
        assert_eq!(ir.shaped(Shaping { channels: Channels::Left, ..PLAIN }, 48000.0).0.len(), 1);
        let (d, _) = ir.shaped(Shaping { delay_ms: 10.0, length: 0.5, norm: true, ..PLAIN }, 48000.0);
        assert!(d[0].len() == 480 + 2400 && d[0][..480].iter().all(|&v| v == 0.0) && d[0][480] != 0.0 && *d[0].last().unwrap() == 0.0);
        let rms = (ir.ch.iter().map(|c| c[..2400].iter().map(|v| v * v).sum::<f32>()).sum::<f32>() / 4800.0).sqrt();
        assert!((d[0][481] / ir.ch[0][1] / (0.0012589 / rms * 44100.0 / 48000.0) - 1.0).abs() < 0.05); // the 5 ms fade takes some of its strength
    }

    #[test]
    fn files_good_and_bad() {
        let good = wav(48000, &[noise(500, 1), noise(500, 2)]);
        let ir = Ir::parse(&good).ok().unwrap();
        assert!(ir.rate == 48000 && ir.ch.len() == 2 && ir.ch[1] == noise(500, 2) && ir.info() == "stereo · 48 kHz · 500 samples (0.01 s)");
        // 24-bit, "extensible", a chunk of odd size before the sound, and a length past the file's end
        let mut b = b"RIFF\0\0\0\0WAVELIST\x03\0\0\0abc\0fmt \x28\0\0\0\xfe\xff\x01\0\x44\xac\0\0\0\0\0\0\x03\0\x18\0\x16\0\x18\0\0\0\0\0\x01\0\0\0\0\0\x10\0\x80\0\0\xaa\0\x38\x9b\x71data\xff\xff\xff\xff".to_vec();
        b.extend([0, 0, 0x40, 0, 0, 0xc0, 7]);
        assert_eq!(Ir::parse(&b).ok().unwrap().ch, [[0.5, -0.5]]);
        let err = |b: &[u8]| Ir::parse(b).err().unwrap_or_default();
        assert!(err(b"").contains("WAV") && err(&good[..43]).contains("broken") && err(&good[..44]).contains("no sound"));
        assert!(err(&wav(48000, &[vec![0.0; 100]])).contains("silent") && err(&wav(48000, &[vec![1.0, f32::NAN]])).contains("numbers"));
        assert!(err(&wav(8000, &[vec![0.1; 80100]])).contains("10 seconds") && err(&vec![0; MAX_BYTES + 1]).contains("16 MB"));
        assert!(err(&wav(48000, &[vec![1.0; 9], vec![1.0; 9], vec![1.0; 9]])).contains("3 channels") && err(&wav(1, &[vec![1.0; 9]])).contains("rate"));
        // any bytes at all: an answer, never a crash; and what is taken can be played
        let mut seed = 7u32;
        let mut next = || { seed = seed.wrapping_mul(1664525).wrapping_add(1013904223); (seed >> 8) as usize };
        for round in 0..60000 {
            let mut b = good.clone();
            for _ in 0..1 + next() % 6 { let i = next() % if round % 2 == 0 { 60 } else { b.len() }; b[i] = [0, 1, 2, 3, 0x7f, 0x80, 0xff, next() as u8][next() % 8] }
            b.truncate(next() % (b.len() + 1));
            if let Ok(ir) = Ir::parse(&b) { if round % 100 == 0 { let mut c = Conv::new(48000.0, &ir, PLAIN); c.to = [1.0, 1.0]; for _ in 0..2000 { assert!(c.run([0.5; 2], 1.0)[0].is_finite()) } } }
        }
    }
}
