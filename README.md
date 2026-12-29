<p align="center"><img src="docs/images/logo.png" alt="BAE Sender logo" width="128"></p>
<h1 align="center">BAE Sender</h1>
<p align="center">Tone controls for everything your Mac plays to ETA.</p>

> [!IMPORTANT]
> **End of life.** BAE Sender is no longer developed. The last stable version is [v2.1.0](https://github.com/etaaudio/bae-sender/releases/tag/v2.1.0), and it stays available to download. The old 0.x draft releases are not supported. For BAE now, see [BAE](https://github.com/etaaudio/bae), the browser extension. The audio library lives in [etaaudio/bae-core](https://github.com/etaaudio/bae-core).

<p align="center"><b><a href="https://github.com/etaaudio/bae-sender/releases/latest">Download BAE for Mac</a></b></p>

![BAE Player with a bass lift and a 300B tube on, playing to a receiver called Living Room](docs/images/bae-player.png)

## What you need

- A Mac with Apple Silicon (M1 or newer) and macOS 14.2 or later
- An ETA receiver, such as a Raspberry Pi with [ODE](https://github.com/etaaudio/open-design-endpoint-gentoo#set-it-up)

## Set it up

1. [Download](https://github.com/etaaudio/bae-sender/releases/latest) the file that ends in `macOS.pkg` and open it. If macOS blocks it, go to System Settings → Privacy & Security and choose **Open Anyway**.
2. Turn your amp **down**.
3. In System Settings → Sound → Output, choose **BAE**, and play music in any app.
4. Open **BAE Player** and try **B-Mode** for more bass, or **Harmonics** for the warmth of a tube amp.

Want the sound untouched again? **Turn your amp down first**, as it can get much louder, then choose **ETA** as the output. That is [ETA](https://github.com/etaaudio/ETA), which works next to BAE.

Use it on a home network you trust: there is **no password or encryption** yet. The picture uses sample data.

Under the [Mozilla Public License 2.0](LICENSE); the ETA code in it is [MIT](sender/LICENSE-ETA). Copyright © 2026 ETA Audio LLC.

---

**[Advanced](docs/ADVANCED.md)**: every effect, output rates and DSD, pairing, removing it, how it works, and building it yourself.
