# Sound checks

What BAE's effects put out that they shouldn't: DC and rumble, which can make an amp protect itself, and aliasing.
Measured offline on the effects' own code, in dBFS (0 is full scale); nothing here was played through an amp.
`make check` fails if a limit is broken.

## Safe for amps

The signals have nothing below 20 Hz: 50 Hz; 60 + 67 Hz; a lopsided 100 Hz pulse; 1000 + 1007 Hz. Every style ran at
full drive (saturators +24 dB, tubes +5 dB), and with less drive, less mix, B-Mode, crossfeed and the high-pass at its ends.
The table has the worst of all of them.

| Style, full drive | DC | below 20 Hz | DC, gain +20 dB | below 20 Hz, gain +20 dB |
|---|---|---|---|---|
| Off | -183 | -127 | -76 | -63 |
| 300B | -183 | -59 | -65 | -55 |
| 845 | -179 | -60 | -67 | -56 |
| 6SN7 | -178 | -52 | -62 | -48 |
| 12AU7 | -178 | -51 | -62 | -48 |
| Tape | -175 | -87 | -72 | -59 |
| Vinyl | -181 | -62 | -69 | -58 |
| Custom | -180 | -42 | -58 | -40 |
| Soft | -103 | -73 | -72 | -61 |
| Hard | -103 | -69 | -72 | -60 |
| Asymmetric | -102 | -53 | -71 | -42 |
| Gentle | -103 | -71 | -72 | -60 |

At higher processing rates, with B-Mode on:

| Style | DC | below 20 Hz |
|---|---|---|
| Soft with B-Mode, processed at 192 kHz | -214 | -85 |
| 300B with B-Mode, processed at 192 kHz | -186 | -84 |
| Soft with B-Mode, processed at 768 kHz | -218 | -85 |
| 300B with B-Mode, processed at 768 kHz | -215 | -84 |
| Soft with B-Mode, processed at 1536 kHz | -209 | -85 |
| 300B with B-Mode, processed at 1536 kHz | -214 | -84 |

**Limits, any setting:** DC -55, anything below 20 Hz -40, nothing over full scale. On an amp that swings 40 V
(100 W into 8 ohms), -55 dBFS is 0.07 V.

**Before, up to 0.3.1:** the same test gave DC at +9 for Asymmetric, +7 for Soft, -7 for the 845 and -1 for Custom (gain +20 dB, clip
guard off; measured before the conversion to the DAC's format, which cuts at 0). A plain 50 Hz tone through Asymmetric at full drive had DC at -18.

**What does it:** after Harmonics everything below 20 Hz is taken out, the music's own too, while a style is on; bass above it
keeps its level (0.2 dB down at 30 Hz, nothing from 50 Hz up). What the clip guard adds down there is taken out as well.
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

**Changes while playing:** every style to every other, drive, mix, gain, B-Mode, crossfeed and the guard leave less than
-20 dBFS below 5 Hz, and no step larger than 3 times a 50 Hz tone's own. Before, 84 of these changes jumped, the worst by
47 times. When sound stops, what the effects still hold is gone within half a second, and not-a-number, infinite or absurdly loud input never reaches the output.

**Changing the oversampling while playing** (`tests/test_switch.c`): up to 0.3.2 the filters were emptied in the middle of
the sound, before the fade to the new setting began. The sound jumped by 0.45 to 1.18, where full scale is 1: ten to
hundreds of times its own steps, with every style and with the peak guard alone. Now the old setting plays on until
the new one has faded in, and the largest step is the sound's own. Every setting to every other, 12 styles, 5 rates.

**Too much for the Mac:** oversampling is held to what fits twice in half a core of an M1 (a switch runs two at once): 16x
up to 192 kHz, 8x at 384, 2x at 768, none above. If sound still can't be worked out in time, it fades to silence for
5 seconds and tries again.

**The whole path, with the upsamplers** (`tests/test_amp.c`): bass and a 1 kHz tone through Asymmetric at full drive, to
48 and 192 kHz with each filter, processed at up to 768 kHz, and as DSD64 and DSD256. 0.3.1 sent DC at -17 dBFS with
every one of them; now it's -104 or lower. Changing between them, a late source or another source rate leaves less than
-28 dBFS below 5 Hz and no jump: every cut is a 4 ms fade, a stream fades out before its format changes, and while
the effects are built for a new rate it's silent (before, the plain sound played, at full level whatever the gain).
0.3.3 still cut to silence at once, a step of 0.30 in the test's signal, when the source's rate rose past the rate being sent
(44.1 to 48 kHz); fixed in 0.3.4.

**The amp:** one amp rebooted to protect itself with Asymmetric and the upsamplers on, when some of the oversampling
settings were chosen. The jump above is the likely cause, with the DC. Neither was measured on the amp.

## Saturators: as loud at any Drive

Soft, Hard, Asymmetric and Gentle keep the clean sound's loudness whatever the Drive and Mix. It's a fixed level for each
curve, not a compressor: worked out from the curve so that noise at -16 dBFS RMS (music mastered to a usual -14, without
the bass that stays clean) comes out as strong as it went in. BAE for Chrome uses the same maths. The table: how much louder
than the clean sound, in dB, weighted as the ear hears it (ITU-R BS.1770), pink noise, high-pass at 150 Hz.

| Drive | Mix | quiet, -24 dBFS | usual, -14 | loud, -8 | highest peak |
|---|---|---|---|---|---|
| Soft +0 dB | 100% | +0.1 | -0.0 | -2.3 | -0.3 |
| Soft +6 dB | 100% | +0.6 | +0.0 | -2.3 | -0.3 |
| Soft +12 dB | 100% | +1.7 | +0.1 | -2.8 | -0.3 |
| Soft +24 dB | 100% | +6.2 | +0.3 | -3.8 | -0.3 |
| Hard +0 dB | 100% | -0.0 | -0.0 | -2.6 | -0.3 |
| Hard +6 dB | 100% | -0.0 | -0.0 | -2.2 | -0.3 |
| Hard +12 dB | 100% | +0.8 | +0.1 | -3.0 | -0.3 |
| Hard +24 dB | 100% | +6.9 | +0.3 | -4.0 | -0.3 |
| Asymmetric +0 dB | 100% | +0.1 | -0.0 | -2.7 | -0.3 |
| Asymmetric +6 dB | 100% | +0.3 | +0.0 | -2.5 | -0.3 |
| Asymmetric +12 dB | 100% | +1.3 | +0.1 | -2.7 | -0.3 |
| Asymmetric +24 dB | 100% | +5.9 | +0.3 | -3.8 | -0.3 |
| Gentle +0 dB | 100% | +0.1 | -0.0 | -2.4 | -0.3 |
| Gentle +6 dB | 100% | +0.3 | +0.0 | -2.2 | -0.3 |
| Gentle +12 dB | 100% | +1.2 | +0.1 | -2.8 | -0.3 |
| Gentle +24 dB | 100% | +6.5 | +0.3 | -3.9 | -0.3 |

At the usual level it holds within 0.3 dB (limit in the test: 0.5). Quiet music still comes up at high Drive, and
loud music is held back, at 0 dB of Drive by about 2.5 dB: the limiter keeps the peaks under full scale. A saturator
evens out loud and quiet; only a compressor that follows the music could undo that.

## Aliasing

Harmonics above half the sample rate fold back as tones that aren't in the music. Each number is the loudest such tone
between 20 Hz and 20 kHz, from tones at 3, 5, 7, 10, 15 and 19 kHz at 90% of full scale and full drive (Custom with
every bar at -20 dB). Anything within 100 Hz of a true harmonic isn't counted: there it's the clip guard's level moving.

**Limits, with oversampling on Auto:** -57 at +24 dB of drive; -70 for the tubes, and for the saturators at +12 dB.

| Rate | Oversampling | 300B | 845 | 6SN7 | 12AU7 | Tape | Vinyl | Custom | Soft | Hard | Asymmetric | Gentle |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 44.1 kHz | 8x (Auto) | -89 | -88 | -88 | -88 | -131 | -84 | -79 | -62 | -60 | -63 | -61 |
| 48 kHz | 8x (Auto) | -94 | -93 | -93 | -93 | -133 | -92 | -76 | -62 | -58 | -63 | -59 |
| 96 kHz | 4x (Auto) | -94 | -93 | -93 | -93 | -144 | -92 | -76 | -62 | -59 | -63 | -60 |
| 192 kHz | 2x (Auto) | -94 | -93 | -93 | -93 | -172 | -92 | -76 | -64 | -62 | -67 | -63 |
| 384 kHz | 1x (Auto) | -94 | -93 | -93 | -93 | -171 | -92 | -76 | -60 | -58 | -62 | -59 |
| 768 kHz | 1x (Auto) | -117 | -117 | -116 | -116 | -179 | -113 | -118 | -80 | -76 | -93 | -77 |

Before, up to 0.3.1:

| Rate | Oversampling | 300B | 845 | 6SN7 | 12AU7 | Tape | Vinyl | Custom | Soft | Hard | Asymmetric | Gentle |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 44.1 kHz | 4x (Auto) | -49 | -49 | -51 | -51 | -89 | -47 | -35 | -22 | -21 | -22 | -22 |
| 48 kHz | 4x (Auto) | -53 | -49 | -51 | -51 | -110 | -47 | -36 | -24 | -23 | -25 | -24 |
| 96 kHz | 2x (Auto) | -53 | -49 | -51 | -51 | -110 | -47 | -36 | -23 | -22 | -24 | -22 |
| 192 kHz | 1x (Auto) | -53 | -49 | -51 | -51 | -110 | -47 | -37 | -21 | -20 | -24 | -21 |
| 384 kHz | 1x (Auto) | -65 | -66 | -66 | -66 | -157 | -77 | -53 | -32 | -28 | -35 | -30 |
| 768 kHz | 1x (Auto) | -85 | -85 | -84 | -84 | -158 | -82 | -64 | -51 | -51 | -53 | -55 |

- Clip guard alone, gain +20 dB, 48 kHz: -95 dBFS (before: -38)
- Hard at +12 dB, 48 kHz, Auto: -75 dBFS (before: -34, at 4x)

**What does it:** Auto oversamples twice as much; each curve is averaged between samples instead of read at each; the clip
guard no longer clips a second time without oversampling, and holds peaks for a moment instead of following single samples.

**Still poor:** picking less oversampling than Auto by hand. All of it:

| Rate | Oversampling | 300B | 845 | 6SN7 | 12AU7 | Tape | Vinyl | Custom | Soft | Hard | Asymmetric | Gentle |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 44.1 kHz | 1x | -35 | -32 | -37 | -38 | -37 | -34 | -34 | -14 | -14 | -15 | -14 |
| 44.1 kHz | 2x | -47 | -50 | -52 | -52 | -60 | -47 | -48 | -30 | -30 | -31 | -30 |
| 44.1 kHz | 4x | -66 | -69 | -68 | -68 | -113 | -69 | -58 | -45 | -44 | -46 | -44 |
| 44.1 kHz | 16x | -115 | -115 | -115 | -115 | -131 | -113 | -104 | -77 | -77 | -79 | -77 |
| 48 kHz | 1x | -35 | -33 | -37 | -38 | -37 | -34 | -34 | -15 | -15 | -16 | -15 |
| 48 kHz | 2x | -52 | -52 | -54 | -54 | -63 | -51 | -52 | -36 | -35 | -36 | -36 |
| 48 kHz | 4x | -68 | -65 | -66 | -66 | -127 | -62 | -56 | -44 | -43 | -44 | -43 |
| 48 kHz | 16x | -117 | -117 | -116 | -116 | -132 | -113 | -118 | -74 | -74 | -74 | -74 |
| 96 kHz | 1x | -53 | -52 | -54 | -54 | -63 | -50 | -52 | -36 | -35 | -37 | -35 |
| 96 kHz | 2x | -68 | -65 | -66 | -66 | -127 | -62 | -56 | -44 | -43 | -44 | -43 |
| 96 kHz | 8x | -117 | -117 | -116 | -116 | -143 | -113 | -118 | -84 | -84 | -91 | -84 |
| 96 kHz | 16x | -131 | -131 | -133 | -133 | -143 | -129 | -120 | -84 | -84 | -92 | -84 |
| 192 kHz | 1x | -68 | -65 | -66 | -66 | -127 | -62 | -56 | -43 | -42 | -44 | -43 |
| 192 kHz | 4x | -117 | -117 | -116 | -116 | -173 | -113 | -118 | -84 | -85 | -88 | -92 |
| 192 kHz | 8x | -142 | -143 | -143 | -143 | -173 | -140 | -120 | -93 | -92 | -111 | -92 |
| 384 kHz | 2x | -117 | -117 | -116 | -116 | -178 | -113 | -118 | -79 | -77 | -86 | -80 |
| 384 kHz | 4x | -153 | -153 | -152 | -152 | -178 | -151 | -120 | -114 | -92 | -113 | -113 |
| 768 kHz | 2x | -158 | -159 | -156 | -156 | -181 | -161 | -120 | -100 | -92 | -101 | -100 |

After the effects, changing to the DAC's rate adds images at -91 or lower (`tests/test_resample.c`).

## Again

```sh
cd bae-ffi
cargo test --release safety_table -- --ignored --nocapture
cargo test --release alias_table -- --ignored --nocapture
```
