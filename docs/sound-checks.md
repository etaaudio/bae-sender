# Sound checks

What BAE's effects put out that they shouldn't: DC and rumble, which can make an amp protect itself, and aliasing.
Measured offline on the effects' own code, in dBFS (0 is full scale); nothing here was played through an amp.
`make check` fails if a limit is broken.

## Safe for amps

The signals have nothing below 20 Hz: 50 Hz; 60 + 67 Hz; a lopsided 100 Hz pulse; 1000 + 1007 Hz. Every style ran at
full drive (+12 dB): Harmonics with each tube, the Saturator with one shape in all three bands, and both at once. Each also
with less drive, less mix, B-Mode, crossfeed, the gain limit, the stages in reverse order, and the crossovers and mid/side
at their ends. The table has the worst of all of them.

| Style, full drive | DC | below 20 Hz | DC, gain +20 dB | below 20 Hz, gain +20 dB |
|---|---|---|---|---|
| Off | -185 | -131 | -76 | -63 |
| 300B | -183 | -83 | -60 | -54 |
| 845 | -172 | -63 | -61 | -53 |
| 6SN7 | -177 | -66 | -60 | -52 |
| 12AU7 | -173 | -63 | -59 | -51 |
| Tape | -178 | -84 | -59 | -53 |
| Vinyl | -185 | -71 | -60 | -54 |
| Soft | -178 | -98 | -76 | -51 |
| Hard | -181 | -86 | -72 | -50 |
| Asymmetric | -173 | -49 | -71 | -44 |
| Gentle | -178 | -94 | -76 | -51 |
| 845 bands | -175 | -58 | -59 | -52 |
| 845 + Asym. | -175 | -53 | -59 | -46 |

At higher processing rates, with B-Mode on:

| Style | DC | below 20 Hz |
|---|---|---|
| 300B with B-Mode, processed at 192 kHz | -205 | -72 |
| Soft with B-Mode, processed at 192 kHz | -207 | -148 |
| 300B with B-Mode, processed at 768 kHz | -199 | -72 |
| Soft with B-Mode, processed at 768 kHz | -223 | -148 |
| 300B with B-Mode, processed at 1536 kHz | -208 | -72 |
| Soft with B-Mode, processed at 1536 kHz | -222 | -148 |

**Limits, any setting:** DC -55, anything below 20 Hz -40, nothing over full scale. On an amp that swings 40 V
(100 W into 8 ohms), -55 dBFS is 0.07 V.

**Before, up to 0.3.1:** the same test gave DC at +9 for Asymmetric, +7 for Soft, -7 for the 845 and -1 for Custom (gain +20 dB, clip
guard off; measured before the conversion to the DAC's format, which cuts at 0). A plain 50 Hz tone through Asymmetric at full drive had DC at -18.

**What does it:** after Harmonics, and after the Saturator, everything below 20 Hz is taken out, the music's own too, while
one is on; bass above it keeps its level (within 0.3 dB from 30 Hz up). What the clip guard adds down there is taken out as well.
A last limiter keeps peaks at full scale, also with the clip guard off, where they used to
be cut flat.

**A fault in 0.3.2:** it took DC and rumble out of only what Harmonics had added, and the filter's turn of phase then
changed how loud bass is, more with more drive. The largest changes, against no filter at all:

| dB | 30 Hz | 50 Hz | 80 Hz | 100 Hz | 200 Hz |
|---|---|---|---|---|---|
| Tubes, +0 dB | +1.0 | +0.6 | +0.4 | +0.4 | +0.3 |
| Tubes, +5 dB | +3.4 | +1.9 | +1.0 | +0.8 | +0.5 |
| Saturators, +6 dB, high-pass 150 Hz | +0.5 | +0.3 | -0.9 | -1.9 | -0.7 |
| Saturators, +24 dB, high-pass 150 Hz | +8.1 | +1.4 | -12.9 | -5.5 | -0.6 |
| Saturators, +6 dB, high-pass 20 Hz | -16.9 | -2.9 | -0.9 | -0.5 | +0.3 |
| All of them, 0.3.3 | -0.2 | 0 | 0 | 0 | 0 |

0.3.2 was also 0.3 dB louder at every note with the clip guard on. With nothing to bend, the level is now within 0.01 dB
from 50 Hz to 18 kHz at every oversampling.

**Changes while playing:** every style to every other, drive, mix, a band's shape, the crossovers, gain, B-Mode, crossfeed and the guard leave less than
-20 dBFS below 5 Hz, and no step larger than 3 times a 50 Hz tone's own. Before, 84 of these changes jumped, the worst by
47 times. When sound stops, what the effects still hold is gone within half a second, and not-a-number, infinite or absurdly loud input never reaches the output.

**Changing the oversampling, the stages' order or mid/side while playing** (`tests/test_switch.c`): up to 0.3.2 the filters were emptied in the middle of
the sound, before the fade to the new setting began. The sound jumped by 0.45 to 1.18, where full scale is 1: ten to
hundreds of times its own steps, with every style and with the peak guard alone. Now the old setting plays on until
the new one has faded in, and the largest step is the sound's own. The same way for the order and mid/side. Every oversampling to
every other, 12 styles, 5 rates. On Auto the order and mid/side were also changed at all 12 rates from 44.1 to 1536 kHz: no step
larger than 1.2 times the sound's own.

**Too much for the Mac:** with Harmonics, the Saturator and everything else on, the effects take up to 30% of one core of
an M1 (45% at 1536 kHz with Convolution), twice that for a moment during a switch. Without Convolution: 7 to 10% up to 384 kHz, 14% at 768 and 29% at 1536. If sound still can't be worked out in time, it fades to silence for
5 seconds and tries again.

**The whole path, with the upsamplers** (`tests/test_amp.c`): bass and a 1 kHz tone through Asymmetric in every band at full drive, to
48 and 192 kHz with each filter, processed at up to 768 kHz, and as DSD64 and DSD256. 0.3.1 sent DC at -17 dBFS with
every one of them; now it's -117 or lower. Changing between them, a late source or another source rate leaves less than
-28 dBFS below 5 Hz and no jump: every cut is a 4 ms fade, a stream fades out before its format changes, and while
the effects are built for a new rate it's silent (before, the plain sound played, at full level whatever the gain).
0.3.3 still cut to silence at once, a step of 0.30 in the test's signal, when the source's rate rose past the rate being sent
(44.1 to 48 kHz); fixed in 0.3.4.

**The amp:** one amp rebooted to protect itself with Asymmetric and the upsamplers on, when some of the oversampling
settings were chosen. The jump above is the likely cause, with the DC. Neither was measured on the amp.

## The same sound as BAE for Chrome 5.3

22 preset links, old and new, went through both: Chrome's own `page.js`, offline in Chrome, and BAE Sender, at 48 kHz, on 50, 400
and 3000 Hz at once, different left and right. Both read every link the same. Every tone above -60 dBFS:

| | Largest difference |
|---|---|
| 20 of 22 presets: each tube, the Saturator's bands, crossovers, mid and side, any order, gain limit, links from older versions | 0.13 dB |
| Harmonics and the Saturator both on: tones either adds, at -50 dBFS or lower | 2.9 dB |

The second is on purpose: BAE Sender takes out rumble below 20 Hz more steeply, since it can add 20 dB of gain after it. That turns the bass's phase
a little before the Saturator. With Chrome's filter it was 0.03 dB. `make check` compares six of the links (`sounds_like_chrome`).
The peak guard differs by design: Chrome's is the browser's compressor.

**What BAE for Chrome has and BAE Sender doesn't:** codec choice, speed and pitch, true volume, the audio path and the
display on the player are about web players; BAE Sender gets the sound after them.

## Convolution

With a file of the user's. Offline, at 48 kHz, the same files and settings through Chrome's `page.js` and BAE Sender (50, 400 and 3000 Hz at once):

| | Largest difference |
|---|---|
| 48 kHz files, normalized or a correction as it is, with every setting | 0.00 dB |
| 44.1 and 96 kHz files made of noise up to their highest pitch, normalized | 0.55 dB |
| Loud files with Normalize off | up to 11 dB quieter here |

The last is on purpose: with Normalize off a file can make the sound 12 dB louder at most (measured with noise). Chrome has no such limit. Two more
differences: a file made at another rate sounds as loud as at its own (in Chrome its level follows the two rates when Normalize is off), and the rumble below 20 Hz is taken out
after Convolution, since a file can lift it as far as it likes. What a file has above 48 kHz is left out.

**Safe with any file** (`tests/test_conv.c`): a second of reverb, a lopsided file that lifts DC and deep bass, one 59 dB too loud and one turned over
were loaded, swapped and removed while music played, and every setting changed, at 44.1 to 1536 kHz. No sample-to-sample step was larger than half of a
full-scale 1 kHz tone's own, below 5 Hz stayed under -35 dBFS, DC under -66 once settled, and nothing went over full scale. Damaged files are refused and
the one in use plays on: 60,000 files with random damage never crashed it.

**The sound comes out up to 16 ms later** while it's on, wet and dry alike. A reverb rings out after the music stops.

| Processor time, of one M1 core | 48 kHz | 192 kHz | 768 kHz | 1536 kHz |
|---|---|---|---|---|
| 0.1 s file | 0.3% | 2% | 6% | 13% |
| 1 s file | 0.6% | 3% | 7% | 14% |
| 10 s file, the longest | 1.4% | 4% | 8% | 14% |

## Saturator: as loud at any Drive

Soft, Hard, Asymmetric and Gentle keep the clean sound's loudness whatever the Drive and Mix. It's a fixed level for each
curve, not a compressor: worked out from the curve so that noise at -16 dBFS RMS comes out as strong as it went in. BAE for
Chrome uses the same maths. The table: how much louder than the clean sound, in dB, weighted as the ear hears it (ITU-R
BS.1770), pink noise, the same shape in all three bands.

| Drive | Mix | quiet, -24 dBFS | usual, -14 | loud, -8 | highest peak |
|---|---|---|---|---|---|
| Soft +0 dB | 100% | +0.2 | +0.0 | -2.7 | -0.3 |
| Soft +6 dB | 100% | +0.7 | +0.2 | -2.5 | -0.3 |
| Soft +12 dB | 100% | +2.0 | +0.5 | -2.3 | -0.3 |
| Hard +0 dB | 100% | -0.0 | -0.0 | -2.8 | -0.3 |
| Hard +6 dB | 100% | -0.0 | -0.0 | -2.5 | -0.3 |
| Hard +12 dB | 100% | +0.9 | +0.4 | -2.1 | -0.3 |
| Asymmetric +0 dB | 100% | +0.1 | +0.0 | -2.7 | -0.3 |
| Asymmetric +6 dB | 100% | +0.4 | +0.1 | -2.6 | -0.3 |
| Asymmetric +12 dB | 100% | +1.5 | +0.5 | -2.4 | -0.3 |
| Gentle +0 dB | 100% | +0.1 | +0.0 | -2.7 | -0.3 |
| Gentle +6 dB | 100% | +0.3 | +0.1 | -2.5 | -0.3 |
| Gentle +12 dB | 100% | +1.4 | +0.4 | -2.2 | -0.3 |

At the usual level it holds within 0.6 dB (the test's limit). Quiet music still comes up at high Drive, and
loud music is held back by 2 to 3 dB: the limiter keeps the peaks under full scale. A saturator
evens out loud and quiet; only a compressor that follows the music could undo that.

## Aliasing

Harmonics above half the sample rate fold back as tones that aren't in the music. Each number is the loudest such tone
between 20 Hz and 20 kHz, from tones at 3, 5, 7, 10, 15 and 19 kHz at 90% of full scale and full drive. Anything within 100 Hz of a true harmonic isn't counted: there it's the clip guard's level moving.

**Limit:** -70 for every style. Oversampling follows the rate the effects run at, so their curves always work at 352.8 kHz or more. Up to
0.5.0-beta.1 it could also be set by hand, and less than Auto aliased at up to -23. Since then it's always Auto, and a saved choice becomes Auto.

| Rate | Oversampling | 300B | 845 | 6SN7 | 12AU7 | Tape | Vinyl | Soft | Hard | Asymmetric | Gentle | 845 bands | 845 + Asym. |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 44.1 kHz | 8x (Auto) | -88 | -84 | -84 | -83 | -92 | -84 | -107 | -79 | -120 | -105 | -84 | -82 |
| 48 kHz | 8x (Auto) | -92 | -94 | -93 | -91 | -92 | -93 | -112 | -82 | -122 | -92 | -94 | -81 |
| 88.2 kHz | 4x (Auto) | -88 | -84 | -84 | -83 | -92 | -84 | -107 | -79 | -120 | -105 | -84 | -83 |
| 96 kHz | 4x (Auto) | -92 | -94 | -93 | -91 | -92 | -93 | -112 | -82 | -122 | -92 | -94 | -89 |
| 176.4 kHz | 2x (Auto) | -88 | -84 | -84 | -83 | -92 | -84 | -107 | -79 | -120 | -105 | -84 | -81 |
| 192 kHz | 2x (Auto) | -92 | -94 | -93 | -91 | -92 | -93 | -112 | -82 | -122 | -92 | -94 | -89 |
| 352.8 kHz | 1x (Auto) | -88 | -84 | -84 | -83 | -92 | -84 | -107 | -79 | -120 | -105 | -84 | -82 |
| 384 kHz | 1x (Auto) | -92 | -94 | -93 | -91 | -92 | -93 | -112 | -82 | -122 | -92 | -94 | -84 |
| 705.6 kHz | 1x (Auto) | -110 | -107 | -101 | -99 | -110 | -111 | -175 | -107 | -175 | -126 | -107 | -97 |
| 768 kHz | 1x (Auto) | -107 | -110 | -108 | -106 | -109 | -116 | -170 | -98 | -171 | -135 | -110 | -100 |
| 1411.2 kHz | 1x (Auto) | -129 | -128 | -125 | -125 | -130 | -124 | -172 | -113 | -174 | -137 | -128 | -119 |
| 1536 kHz | 1x (Auto) | -130 | -129 | -123 | -122 | -137 | -134 | -175 | -129 | -177 | -146 | -129 | -124 |

Before, up to 0.3.1 (tubes at +5 dB, saturators at +24):

| Rate | Oversampling | 300B | 845 | 6SN7 | 12AU7 | Tape | Vinyl | Custom | Soft | Hard | Asymmetric | Gentle |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 44.1 kHz | 4x (Auto) | -49 | -49 | -51 | -51 | -89 | -47 | -35 | -22 | -21 | -22 | -22 |
| 48 kHz | 4x (Auto) | -53 | -49 | -51 | -51 | -110 | -47 | -36 | -24 | -23 | -25 | -24 |
| 96 kHz | 2x (Auto) | -53 | -49 | -51 | -51 | -110 | -47 | -36 | -23 | -22 | -24 | -22 |
| 192 kHz | 1x (Auto) | -53 | -49 | -51 | -51 | -110 | -47 | -37 | -21 | -20 | -24 | -21 |
| 384 kHz | 1x (Auto) | -65 | -66 | -66 | -66 | -157 | -77 | -53 | -32 | -28 | -35 | -30 |
| 768 kHz | 1x (Auto) | -85 | -85 | -84 | -84 | -158 | -82 | -64 | -51 | -51 | -53 | -55 |

- Clip guard alone, gain +20 dB, 48 kHz: -95 dBFS (before: -38)

**What does it:** Auto oversamples twice as much; each curve is averaged between samples instead of read at each; the clip
guard no longer clips a second time without oversampling, and holds peaks for a moment instead of following single samples.

After the effects, changing to the DAC's rate adds images at -91 or lower (`tests/test_resample.c`).

## Rounding in the upsampler and the DSD modulator

Both work on several numbers at once, which costs less of the Mac. `make check` compares them with the plain way, one number at a time:

- **Upsampling:** only the rounding changes. With noise at full scale it's -142 dBFS or lower with every filter; the plain way it was -130 or lower,
  next to the same sums in double precision. The images above are the same.
- **DSD:** left and right side by side give exactly the same bits.

| % of one M1 core, both channels | Rates, kHz | Plain | Now |
|---|---|---|---|
| Linear | 48 to 768 | 7.0 | 1.5 |
| Long linear | 48 to 768 | 36.3 | 3.9 |
| Minimum phase | 48 to 768 | 6.3 | 1.0 |
| Sinc, first stage | 48 to 96 | 9.8 | 1.0 |
| Sinc, second stage | 96 to 768 | 1.1 | 0.3 |
| Step to DSD | 384 to 3072 | 2.2 | 1.2 |
| Filter down | 768 to 384 | 9.0 | 1.4 |
| Modulator, standard | DSD64 | 7.2 | 2.5 |
| Modulator, standard | DSD256 | 27.5 | 10.4 |
| Modulator, standard | DSD512 | 51.9 | 18.4 |
| Modulator, standard | DSD1024 | 100.9 | 37.3 |

The modulator's plain figure was shared by two threads; now it's one. Precision costs about the same. Measured on a busy Mac: `make bench` again gives a little more or less.

## Again

```sh
cd bae-ffi
cargo test --release safety_table -- --ignored --nocapture
cargo test --release alias_table -- --ignored --nocapture
```
