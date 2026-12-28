# BAE Sender: advanced

[Back to the simple page](../README.md)

**BAE's sound for [ETA](https://github.com/etaaudio/ETA).** A second output on your Mac, **BAE**, next to ETA's own output. Play to it and your music goes to your ETA receiver through BAE's tone controls; play to ETA's own output for bit-perfect sound, as before. Nothing in ETA changes.

> **Version 2.1.0.** Apple Silicon Macs with macOS 14.2 or later, and an ETA receiver. Like ETA, there's no authentication or encryption on the network: use it on a direct cable or a home network you trust. The installer isn't notarized yet.

## The ETA system

[ETA](https://github.com/etaaudio/ETA) is the front door; its parts live in their own repositories, and each project links to the ones it uses.

| Step | Project | What you download |
|---|---|---|
| Play and send | [ETA](https://github.com/etaaudio/ETA) | [ETA for Mac and Windows](https://github.com/etaaudio/ETA/releases/latest), with ETA Player |
| Play and send, with tone controls | **BAE Sender** (this one) | [BAE for Mac](https://github.com/etaaudio/bae-sender/releases/latest), next to ETA |
| Network | [The ETA protocol](https://github.com/etaaudio/ETA/blob/main/docs/SPEC.md) | nothing: it's what they all speak |
| Receive, on your own Linux | [ETA](https://github.com/etaaudio/ETA) | [The receiver](https://github.com/etaaudio/ETA/releases/latest) |
| Receive, a whole system | [ODE](https://github.com/etaaudio/open-design-endpoint-gentoo) | [An SD card image](https://github.com/etaaudio/open-design-endpoint-gentoo/releases): ETA, AirPlay and others, with a web page |
| Receive, ETA only | [Lyte OS](https://github.com/etaaudio/lyte-os) (experimental) | [An SD card image](https://github.com/etaaudio/lyte-os/releases) for a Raspberry Pi 4 and a direct cable |

BAE Sender imports [eta-sender](https://github.com/etaaudio/eta-sender), which imports [eta-protocol](https://github.com/etaaudio/eta-protocol). A change there reaches BAE once BAE's tests pass with it.

## What it does

- **Tone** from the [BAE browser extension](https://github.com/etaaudio/bae) and the [BAE VST](https://github.com/etaaudio/bae-vst), set in **BAE Player**:
  - **B-Mode:** a bass shelf, with the level drop that makes room for it.
  - **Harmonics:** tube models (300B, 845, 6SN7, 12AU7, tape, vinyl), each starting at 1% total harmonic, with up to +12 dB of drive.
  - **Saturator:** bass, mid and treble, each with its own shape, drive and mix; on left and right, or only the mid or the side.
  - **Crossfeed:** light, medium, strong, custom or resistor, for headphones.
  - **Convolution** with an impulse response of yours (a WAV of up to 10 s): a room, or a correction for headphones or speakers.
  - **Sound path:** the effects in any order. [Preset links](https://bestaudioenhancer.com) from BAE for Chrome 5.3 work here and sound the same.
  - **Gain** and a **peak guard** that holds peaks at −0.3 dBFS, or only limits the gain. The DC, rumble and aliasing the effects add are kept under set limits.
- **Output rate:** the source's rate, any PCM rate the DAC lists, or **DSD64 to DSD1024** (native, or as DoP if you choose DoP in the DSD setting; else it goes as PCM), from what the receiver reports. The audio is upsampled once, before the effects, with your choice of filter (linear phase, long linear phase, minimum phase, Sinc); DSD goes through a 5th- or 7th-order noise-shaping modulator.
- **Its own ETA sender:** BAE pairs with the receiver like a second computer. The receiver plays whichever sender started music last, so BAE and ETA take turns without switching anything. Turn that receiver off and another on, and the music follows by itself; BAE Player says so, and has a switch to turn that off. A second receiver you turn on while music plays joins in, with the same switch. Mind the volume: the other amp may be louder.
- **Network:** Automatic (wired first, switching after 2 s without the receiver) or a fixed interface.
- **ETA Player's settings, all in view:** receiver status, Sender mode, send cycle, receiver buffer, DSD, network path, receivers and outputs sit beside the tone controls. It's ETA Player's own panel, built from ETA, so the two stay the same: how it plays at a glance, and Quick, Everyday or Smooth. The window looks like ETA Player's too: Liquid Glass on macOS 26 and later, and the receiver folds into three icons at the top.
- **Dropouts fixed by themselves:** after 3 dropouts in 2 minutes, BAE Player changes the setting that should help and says so, with *Undo*: Everyday or Smooth first, then a lower output rate; or a lower processing rate, if it was the Mac that fell behind. It asks first before going from DSD to PCM, which can be louder, and before trying a shorter delay on a cable that has been steady for half an hour. After *Undo* it asks every time, until you quit BAE Player. It works while BAE Player is open; to keep your own settings, turn it off under *Details for Experts*, and BAE only suggests.
- **Updates, only when you press the button:** *Check for Update* beside the receiver, under *Details for Experts*, updates a βETA OS or Lyte OS receiver over the network (or choose its `.update` file); *Check for Updates…* in the BAE Player menu updates BAE.
- **No playlist:** playing files from a playlist is ETA Player's; BAE plays what your apps play.
- **No permission prompts:** apps play to the BAE device and its driver hands the audio straight to the BAE service, as ETA's driver does for ETA's.

## Install

1. Download `eta-bae-<version>-macOS.pkg` from [Releases](https://github.com/etaaudio/bae-sender/releases) and open it. Or use the `.dmg`: drag BAE Player to Applications, open it and choose **Install** (**Update** if BAE was there). Neither is notarized yet: if macOS won't open it, choose **Open Anyway** in System Settings → Privacy & Security. It asks for your password once, and sound stops for a moment while Core Audio restarts.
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
- **`eta-sender/`**: ETA's sender, network code and settings panel, and the ETA protocol inside it: a git submodule, built unchanged. The commit it's at is the version.
- **`sender/`**: BAE around ETA's `eta-send` (`eta_send.c` wraps its `main.c`), and BAE's source for it: the resampler (`resample.c`) and the DSD modulator (`dsd.c`).
- **`bae-ffi/`**: the DSP in Rust (`dsp.rs`, copied from bae-vst 0.1.0) with a C interface.
- **`app/`**: BAE Player, the window (SwiftUI), and the effects' C wrapper (`io.c`).

## Build

Needs Xcode's command-line tools and Rust (`cargo`).

```sh
git clone --recurse-submodules https://github.com/etaaudio/bae-sender && cd bae-sender   # in an older clone: git submodule update --init --recursive
make             # the DSP, the driver, baed and BAE Player, into build/
make check       # the tests
sudo make install
sh packaging/macos-dmg.sh   # dist/eta-bae-<version>-macOS.dmg
```

Build as yourself first: under `sudo`, `make install` only copies.

## Licence

eta-bae is under the [Mozilla Public License 2.0](../LICENSE). The ETA code (`eta-sender/`) keeps ETA's MIT licence ([sender/LICENSE-ETA](../sender/LICENSE-ETA)). `bae-ffi/src/dsp.rs` and `tools/gen-curves.mjs` come from [bae-vst](https://github.com/etaaudio/bae-vst) (those files are MPL-2.0), and the tube curves in `bae-ffi/src/curves.bin` from the [BAE extension](https://github.com/etaaudio/bae). Every source file names its licence in its first lines.

Copyright © 2026 ETA Audio LLC.
