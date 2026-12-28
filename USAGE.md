# Varispeed Delay — usage

A delay where every repetition is replayed at a different tape speed. Pitch and duration
change together, and repetitions slower than the delay time overlap the following ones
instead of being cut short.

## Controls

| Control | What it does |
|---|---|
| **Delay Time** | The period between repetitions, 0.1 ms – 20 s, floored at the audio buffer size. In sync it follows the note division instead and the readout greys out. The ring around the knob marks where each division falls at the current tempo. |
| **note chip** | Locks the period to the host's ppq grid, so repetitions land where notes begin. |
| **TAP** | Taps a tempo. Free running it writes the delay time; in sync it sets the tempo used when the host has none. |
| **Note** | 1/32 up to 2 bars, straight, dotted and triplet. |
| **REGRID / BEND** | How the tail reacts to a time change — see below. |
| **GRID / TAPE / CHAIN** | When the next repetition starts — see below. |
| **Speed** | Tape speed, 0.25× – 4×. Global: turning it bends every sounding repetition at once. The line under the knob is the same figure in semitones. |
| **FWD / REV / ALT** | Which way each repetition plays - see below. |
| **speed grid** | 3x3 shortcuts: octaves at 1/4, 1/2, 1, 2, 4 and fourths/fifths in between. They write the speed parameter, so they glide rather than jump. |
| **Feedback** | Recycle gain, 0 – 2. Above 1 the loop runs away by design. The readout under the knob is the loop gain: feedback times the largest EQ boost, since that boost compounds too. The arc turns red past the point where the loop stops decaying. |
| **RAW / STABLE** | Whether the varispeed compounds each generation — see below. |
| **NO CLIP / CLIP** | Soft clip in the recycle path. On by default. |
| **Clip Threshold** | Where that clip starts, -36 to -1 dBFS. The recycle path is untouched below it and tanh-shaped above it, up to a fixed 0 dBFS ceiling. Low settings saturate a runaway tail like tape, high ones stay clean until the loop is nearly at the ceiling. Greyed out when the clip is off. The knob's arc turns red while the clip is actually working. |
| **GRAPHIC EQ, OFF / ON** | ±12 dB at 63, 160, 400, 1k, 2.5k, 6.3k, 16k, applied once per repetition. The sliders stay live while the EQ is off, so a curve can be dialled in before switching it in. |
| **Dry / Wet** | Output mix. Wet is the trim for overlapping repetitions. |

Hover any control for a one-line description in the footer. Hover the `?` at the
bottom right for the sample rate, block size, audio device and build.

Click any value to type it. The delay time takes milliseconds, or seconds with an `s`
suffix; the speed takes a ratio like `1.5` or semitones written `+7s` / `-1.5s`. Hold
shift while dragging for fine control, double-click to return a control to its default.
The footer's zoom box and the bottom-right corner both resize the window.

Two readouts are worth telling apart. **Delay Time**, above the knob, is the target you
dialled. **period**, under the knob, is what the engine is actually running — the buffer
floor, the BEND glide and the TAPE grid all show up there, and only there.

## The three directions

Direction changes only what you hear, never what is recorded. The input always goes into the
buffer forwards; the switch decides which way the repetition reads it back, and the feedback
path is arranged so the two reverse modes stay different from each other.

- **FWD** plays every repetition forward.
- **REV** plays every repetition backwards. Repetition 1, 2 and 3 of the same input are all
  reversed - the reversal is applied once, to the recording, and does not compound. Nothing
  is added to the delay time: the reversed chunk is complete the moment its period ends, so
  the first repeat still arrives after exactly `T`, unlike reverse delays that cost you a
  buffer of latency.
- **ALT** flips on every generation: repetition 1 backwards, 2 forwards, 3 backwards, and on.
  This is the tape-flip sound; REV is the reverse-delay sound.

Both reverse modes always cross-fade their seams. A reversed repetition ends on the first
sample of what it read and the next one starts on the last, which is never continuous, so
the sample-exact butt join that FWD uses at 1x is not available and the 8 ms fade is always
in circuit. Switching direction while the delay rings is click-free; repetitions already
sounding play out in the direction they started in.

TAPE + REV is worth a try: each repetition is the whole previous one, reversed, back to back.

## The two feedback types

- **RAW** recycles the varispeed signal, so each generation is the previous one resampled
  again: pitch `r^N`, duration `T/r^N`, EQ applied N times. A speed move is recorded into
  the loop and re-swept on every later pass, which is what makes long RAW washes drift.
- **STABLE** recycles a unity-rate copy, so buffer content never accumulates resampling.
  Every repetition is the same audio at speed `r`, same duration; only gain and EQ
  accumulate. Switching modes while the delay rings is seamless — repetition 1 sounds the
  same either way.

## The two time modes

- **REGRID** snaps to the new time immediately. Repetitions already in flight keep their
  rate, pitch and length and play out; new ones arrive on the new grid. The delay
  cross-fades between grids instead of dragging.
- **BEND** slews the time under a rate limit and doppler-bends everything sounding, like a
  tape delay. Shortening speeds the tail up and pitches it; lengthening slows and drops
  it. Dragging the knob bends at the speed of the drag; an instant jump takes the rate
  limit instead, so 20 s → 200 ms glides over about 6.6 s. The bend is recorded into the
  recycle path, so the next generation inherits it.

## The two spacings

- **GRID** keeps repetitions arriving every `T` no matter what the speed is, so the delay
  stays in time. Slow repeats overlap the next ones.
- **CHAIN** also keeps them arriving every `T`, but each arrival is a whole run of
  repetitions rather than one — see below.
- **TAPE** starts the next repetition when the previous one *ends*, which is what a tape
  loop with a detuned motor does. Repeats then accelerate at `r > 1` and decelerate at
  `r < 1` — `T`, `T/r`, `T/r²`, … — until they hit the buffer-size / 20 s clamp. The time knob
  sets only the *first* period; after that the grid runs away. Nothing overlaps in TAPE.
  At `r = 1` TAPE and GRID are identical.

  **Below 1x the mode outruns itself.** Each generation records the previous repetition's
  duration, but replaying that recording takes `1/r` times as long again, so the windows
  double (at 0.5x) every generation: 2 s, 4 s, 8 s, 16 s... Once a repetition would exceed
  the 20 s ceiling it is truncated, and from then on you hear only the first part of each
  window — at 0.5x, half of it. That is arithmetic, not a defect: a tape that keeps slowing
  down can never replay everything it recorded. If you want every repetition complete, use
  **GRID**, where a 2 s window is always replayed in full over 4 s at 0.5x.

- **CHAIN** gives every recorded window its own run of repetitions instead of recycling one
  buffer. At `T = 1 s` and 2x you hear 1 s of dry, then that window replayed over 0.5 s, then
  again over 0.25 s, 0.125 s and so on — while the *next* second of input is being recorded
  behind it, to start its own run at 2 s. The repetitions inside a chain accelerate exactly as
  TAPE's do, but the chains themselves always start on the delay time, so the grid never runs
  away from the knob and never collapses onto the audio buffer.

  `T/r + T/r² + …` sums to `T/(r−1)`, so a chain lasts exactly one delay time at 2x — the
  runs meet end to end. Below 2x they overlap, above it each run finishes early and leaves
  space before the next: two thirds of the period at 4x. That space is an echo with air
  around it, not a flutter, because it happens at the delay time.

  At `r = 1` CHAIN is an ordinary delay, sample for sample — a chain that never accelerates
  is the same sum of repetitions a recycled buffer gives.

  What it costs: the tail is finite. A chain stops after 12 repetitions, or once one would
  be shorter than 5 ms or quieter than −60 dB, and at most 24 sound at once — every
  repetition at 1x, and down to 0.5x with Stable feedback. Silent windows start no chain.
  With feedback
  under about 0.8 you will not hear the end of it; above that the tail is cut where a
  recycled one would have run on. Nothing cross-pollinates either — each window's echoes
  stay its own, so the sound is clean and separable rather than the smear TAPE builds. Below
  1x the runs grow instead of shrinking and pile up until those limits stop them, so CHAIN
  is really an above-1x mode; GRID and TAPE are still there for the rest.

## Things that are deliberate, not defects

- **The grid is `T`, but material inside a repetition is not.** An input event at offset
  `n` inside a period returns after `T + n(1/r − 1)`, not exactly `T`. At `r > 1` the
  material is compressed toward the boundary, at `r < 1` stretched away from it. This is
  inherent to chunked varispeed; the *spacing* of repetitions is still exactly `T`.
- **The delay time cannot go below one audio buffer.** The knob reaches 0.1 ms, but the
  engine floors the period at the host's buffer size, because below that a single
  `processBlock` would open several generations at once. So the real minimum follows your
  buffer setting: 16 samples at 48 kHz gives 0.33 ms, 2048 at 44.1 kHz gives 46 ms. When
  the floor binds, the Delay Time readout still shows what you asked for and the `period`
  line under the knob shows what you get. Periods this short are a flutter/comb effect
  rather than a delay — which is a legitimate use, just not a rhythmic one.
- **Overlap gain.** Four overlapping repeats at feedback 1 sum to roughly +12 dB. There is
  no automatic compensation, because a `1/sqrt(voices)` scaling would pump as voices come
  and go. The soft clip bounds the loop and the Wet knob is the trim.
- **Generational HF loss at fractional speeds only.** The varispeed read interpolates, and
  each repetition resamples the previous one, so the tail darkens. But at 1×, 2× and 4×
  every read position is an integer and nothing is interpolated — those settings stay
  clean. 0.5×, 0.25× and anything off a preset darken progressively. Push the 6.3k / 16k
  bands to compensate. Turning the EQ off changes none of this: the interpolator is
  upstream of the filters.
- **A reverse repetition is always exactly one period of material.** A reverse read needs
  the last sample first, so it can only use what the source has actually written when the
  repetition starts - which at every boundary is exactly one period. Forward can also draw
  on the overlapping tail a slow repetition is still writing, so below 1x a forward tail
  keeps growing generation over generation while a reverse tail does not. The repeats still
  overlap at `r < 1`; they just stop getting longer.
- **Leaving ALT takes one repetition to settle.** ALT works by flipping the buffer on every
  generation, so when you switch to REV or FWD there are still flipped buffers ringing. The
  first repetition after the switch comes out the other way round, then it is correct.
- **EQ zipper.** Band gains are not smoothed, so a fast drag will zipper. Dragging a
  graphic EQ during a wash is a performance gesture.
- **Lengthening the time leaves a gap.** The last repetition finishes before the longer
  period is up, and the wet bus is silent until the next one starts.
- **Truncation at extreme slow settings.** A repetition is capped at 4× the delay time (or
  20 s). At 0.25× the first repeat is never truncated; later generations are, with a fade.
- **The transport clears the delay.** Starting playback, rewinding, locating, or wrapping
  a cycle drops every buffer and voice, so each pass of a loop and each take of a recording
  sound identical. The engine watches the host's timeline position, so it works with sync
  off and in hosts with no tempo. Stopping does *not* clear anything — the tail rings out,
  and it is the next start that kills it, ramped out over 2 ms so the cut is not a click.
- **Reported tail length is a bound, not a decay estimate.** It is ten generations of the
  longest repetition the current settings allow. With feedback ≥ 1 the true tail is
  infinite, so a host that honours the number will truncate a long feedback wash on an
  offline bounce. Print through the wet path if that matters.

## Presets

In the plugin builds the host's own preset menu shows the factory programs. The standalone
adds a preset combo and a `SAVE` button in the title row: dial in a sound, hit SAVE, and
the preset is written
to `$VSPD_PRESET_DIR` (or `~/Documents/VarispeedDelay/Presets`). Applying a preset resets
every parameter to its default first, so nothing bleeds through from the previous one.

New preset files identify VarispeedDelay and use XML preset version 1. Existing
unversioned files still load. The loader rejects an incompatible version before
changing any controls. The host program list contains only embedded presets.
