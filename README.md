# eta-bae

**BAE's sound for [ETA](https://github.com/etaaudio/ETA).** A second output on your Mac, **BAE**, next to ETA's own output. Play to it and your music goes to your ETA receiver through BAE's tone controls; play to ETA's own output for bit-perfect sound, as before. Nothing in ETA changes.

> **Status: 0.1.0, pre-release.** Apple Silicon Macs with macOS 14.2 or later, and an ETA receiver. Like ETA, there's no authentication or encryption on the network: use it on a direct cable or a home network you trust. The installer isn't notarized yet.

## What it does

- **Tone** from the [BAE browser extension](https://github.com/etaaudio/bae) and the [BAE VST](https://github.com/etaaudio/bae-vst), set in **BAE Player**:
  - **B-Mode:** a bass shelf, with the level drop that makes room for it.
  - **Harmonics:** tube models (300B, 845, 6SN7, 12AU7, tape, vinyl), saturators and custom harmonics, each starting at 1% total harmonic.
  - **Crossfeed:** light, medium, strong, custom or resistor, for headphones.
  - **Gain** and a **peak guard** that holds peaks at −0.3 dBFS.
- **Output rate:** the source's rate, any PCM rate the DAC lists, or **DSD64 to DSD1024** (native, or DoP where the DAC has no native DSD), from what the receiver reports. The audio is upsampled once, before the effects, with your choice of filter (linear phase, long linear phase, minimum phase, Sinc); DSD goes through a 5th- or 7th-order noise-shaping modulator.
- **Its own ETA sender:** BAE pairs with the receiver like a second computer. The receiver plays whichever sender started music last, so BAE and ETA take turns without switching anything.
- **Network:** Automatic (wired first, switching after 2 s without the receiver) or a fixed interface.
- **No permission prompts:** apps play to the BAE device and its driver hands the audio straight to the BAE service, as ETA's driver does for ETA's.

## Install

1. Download `eta-bae-<version>-macOS.dmg` from [Releases](https://github.com/etaaudio/eta-bae/releases) and open **Install eta-bae.pkg**. It isn't notarized yet: if macOS won't open it, choose **Open Anyway** in System Settings → Privacy & Security. It asks for your password once, and sound stops for a moment while Core Audio restarts.
2. In Sound settings, choose **BAE** as the output (choose ETA's own output, **ETA**, for bit-perfect ETA).
3. Open **BAE Player** from Applications for the tone controls and the output rate.
4. If your receiver already has a sender paired, pair BAE on the receiver: `p` in its eta-tui.

Remove it with `sudo sh "/Library/Application Support/BAE/uninstall.sh"`. ETA stays.

## How it works

```
apps ──▶ BAE device (driver) ──shared memory──▶ baed ──▶ upsample ──▶ effects ──▶ PCM or DSD ──▶ ETA receiver
                                                 ▲
                                    BAE Player (settings, XPC)
```

- **`driver/`**: the BAE output device, a Core Audio plug-in. It writes what apps play into memory it shares with baed, and runs its clock at the rate baed asks for, so apps play at the DAC's pace and nothing is resampled for drift.
- **`daemon/`**: **baed**, a background service running as `nobody`. It runs the effects and sends to the receiver; it keeps your settings, so BAE sounds the same with BAE Player closed.
- **`sender/`**: ETA's own sender (`eta_send.c` and `eta/`, MIT; changes marked `eta-bae:`). `sender/ETA_BASE` names the ETA release it's merged up to; `tools/eta-update.sh <ETA checkout> <tag>` merges a newer one in, keeping BAE's changes, with BAE's source: the resampler (`resample.c`) and the DSD modulator (`dsd.c`).
- **`bae-ffi/`**: the DSP in Rust (`dsp.rs`, copied from bae-vst 0.1.0) with a C interface.
- **`app/`**: BAE Player, the window (SwiftUI), and the effects' C wrapper (`io.c`).

## Build

Needs Xcode's command-line tools and Rust (`cargo`).

```sh
make             # the DSP, the driver, baed and BAE Player, into build/
make check       # the tests
sudo make install
sh packaging/macos-dmg.sh   # dist/eta-bae-<version>-macOS.dmg
```

Build as yourself first: under `sudo`, `make install` only copies.

## Licence

eta-bae is under the [Mozilla Public License 2.0](LICENSE). The ETA code in `sender/` keeps ETA's MIT licence ([sender/eta/LICENSE-ETA](sender/eta/LICENSE-ETA)). `bae-ffi/src/dsp.rs` and `tools/gen-curves.mjs` come from [bae-vst](https://github.com/etaaudio/bae-vst) (those files are MPL-2.0), and the tube curves in `bae-ffi/src/curves.bin` from the [BAE extension](https://github.com/etaaudio/bae). Every source file names its licence in its first lines.

Copyright © 2026 ETA Audio LLC.
