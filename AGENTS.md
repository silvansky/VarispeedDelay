# VarispeedDelay

## Build

```bash
cd build && cmake --build . --config Release     # incremental
cmake .. -DCMAKE_BUILD_TYPE=Release              # reconfigure after CMakeLists changes
```

Outputs: `build/VarispeedDelay_artefacts/Release/{Standalone,AU,VST3}/`
Run: `open build/VarispeedDelay_artefacts/Release/Standalone/VarispeedDelay.app`
Install AU + auval: `./install-au.sh` (user scope; `--system` needs sudo)
Tests: `cd build && ctest --output-on-failure` (engine, presets, processor contract and macOS AU)

## Screenshots

`VarispeedDelayShot` renders the editor into a PNG offscreen - it never opens a window, so
it neither steals focus nor needs anything to be the frontmost app. That matters because
macOS stops rendering a window whose Space is not the active one: capturing the running
standalone fails outright (`could not create image from window`, and its accessibility tree
reports no windows) whenever you are working on another Space.

```bash
cmake --build build --config Release --target VarispeedDelayShot   # not in the default build
build/VarispeedDelayShot --list                                    # presets, parameter ids + ranges
build/VarispeedDelayShot --out docs/screenshot.png --scale 2
build/VarispeedDelayShot --out rev.png --scale 1 --param speed=0.5 --param direction=1
build/VarispeedDelayShot --out oct.png --preset "Octave Tremolo"
```

`--out` is relative to the working directory, `--scale 1` gives the design's 800x500 and
`--scale 2` the retina 1600x1000. `--param <id>=<value>` repeats; values are plain numbers
and a choice parameter takes its index. `--param` and `--preset` go through the APVTS, so
the UI shows them exactly as it would in a host.

- `--audio <ms>` (default 250) runs that much silence through the processor first. The
  period readout is engine state, and reads the prepared value until blocks have run.
- `--settle <ms>` (default 400) then pumps the message loop so the editor's 30 Hz snapshot
  and the parameter attachments catch up before the image is taken.
- It is a console app, so `isStandaloneApp()` is false and the preset row stays hidden -
  the image is the plugin's look, not the standalone's.

## Architecture

JUCE 8 plugin (VST3/AU/Standalone), C++20, JUCE submodule in `libs/JUCE`.
Delay where each repetition is replayed at a different tape speed.

See `plan.md` for the full design: period/ping-pong buffer model, raw vs stable feedback,
crossfade rules, parameter table, phases. `USAGE.md` documents the accepted behaviours.

```
src/DelayEngine.{h,cpp}    generation ring, voice pool, periods, fades, bend, sync, clip
                           plus CHAIN's input ring and chain pool (processChain)
src/Voice.h                per-voice state
src/GraphicEQ.{h,cpp}      7 x stereo RBJ peaking biquad, POD coefficients
libs/PluginKit/presets/        embedded + user presets, reset-then-overlay apply
src/LookAndFeel.{h,cpp}    tapedeck palette, knobs, switches, fonts
src/PluginProcessor.*      APVTS layout, raw pointers, playhead, programs
src/PluginEditor.*         fixed 800x500 content the editor scales, hover help footer
tests/EngineTests.cpp      DelayEngine only, no AudioProcessor dependency
tests/PresetTests.cpp      preset staleness + parameter round trips
```

Engine invariants worth knowing before changing it:

- Generation buffers are never memset. Each has one writing voice whose `w` advances in
  lockstep with the period counter `n`, so the input `+=` lands on a slot just written and
  `=` otherwise. Readers are bounded by `written`.
- The period ends at the *current* effective T, not the length latched at the boundary —
  that is what makes a 20 s to 200 ms shrink react in 200 ms. TAPE spacing is the one
  exception, where the latched voice duration is the period.
- The shortest period is the host's buffer size, not `kMinDelayMs` — that constant is only
  the `time_ms` parameter floor. The UI shows the real period when the clamp binds.
- A generation records input for one period but its writing voice recycles past that at
  any rate below 1, so the buffer has a join at index `periodLen` that no voice envelope
  covers. `Gen::inputTaper` crossfades the recorded input into the recycled-only tail
  there. It is zero at rate 1 and above, which keeps unity sample-exact.
- The unity bypass needs more than `rEff == 1`. It assumes the repetition tiles the grid,
  which is false once a source buffer is longer than a period (left over from a slower
  setting) — `Voice::contiguous` gates it. And the policy either side of a join must
  agree: a voice inherits `fadeIn` from its predecessor's `fadeOut`, otherwise a fading
  voice hands over to a bypassing one and the seam is a cliff.
- Fades are positional (computed from the voice's state each sample), never latched
  countdowns, so a rate change mid-fade un-fades correctly.
- Raw's recycle write ends with the audible tap; Stable's is a unity copy exactly as long
  as its source, so it outlives the audible tap at speeds above 1.
- CHAIN does not use any of the above. It records the dry input into one 60 s ring and gives
  every window that closes on the grid its own chain: repetition j is that window read at
  `r^j` with gain `fb^(j-1)`, so nothing is recycled and nothing can run away. A chain ends
  at `kMaxChainReps`, at `kMinChainRepMs` (or half its window, if that is shorter), or at
  `kChainGainFloor`. A window below `kChainSilence` launches no chain, so silence never
  displaces a sounding one. `kMaxChains` holds every repetition down to 0.5x Stable, and
  `allocChain` keeps two slots free so a launch can always displace the quietest chain and
  still let it fade. The period floor is one sample, not the host buffer (`periodFloor`).
  `reset()` deliberately does not clear the ring - the first window after a reset is
  recorded from scratch, and clearing 23 MB on the audio thread is not free.
- At `r = 1` CHAIN is sample-identical to GRID, and the test asserts it. That works because a
  repetition is handed over between *chains*, not within one: repetition j of one window ends
  on the sample where the next window's repetition j starts, so neither end is faded. That
  holds only for a forward seam between two equally long windows - `alignPrev`/`alignNext`,
  and for the newest chain the length the open window will close at. Reversed repetitions, a
  fractional sync period, a regrid and a recent direction change all fade instead. A free
  window within `kXfadeMaxMs` of closing locks its end (`windowEnd`), because a seam that
  has already skipped its fade is counting on it. A speed change permanently disqualifies
  existing chains from the unity bypass; `nonUnityClock` lets new chains recover it only
  when their neighbouring windows also started after the change.
- The clip and the EQ belong to the recycle path, so CHAIN applies neither to repetition 1.
  The EQ's j passes become one coefficient set per repetition index (`kNumEqStages`), which
  matches a cascade at each band centre but not in the skirts.
- Direction changes only the audible tap; what the *recycle* tap reads is what decides
  whether the buffer flips, and that is the whole difference between REV and ALT. Reverse
  latches its source at the boundary, where the generation is always exactly `periodLen`
  long, while forward reads `sourceLength` live. Reverse voices always fade both ends.

## UI

`STYLE.md` is the visual system - canvas, palette, type scale, knob and chip anatomy,
interaction rules. Read it before changing anything that is drawn. The design sheet it was
derived from is in git at `2b9c6e2` (`design/05-tapedeck.svg`).

The invariants behind it:

- `EditorContent` lays out at a fixed 800x500 and `VarispeedDelayEditor` scales it with a
  single `AffineTransform`, so every number in `resized()` and `paint()` is a coordinate
  off the design sheet. The footer zoom box and the corner resizer only resize the editor.
- Fonts go through `uiFont`/`monoFont`, which use `withPointHeight`, so a size in the code
  is the size on the sheet - `withHeight` would come out about 15 % small.
- Knob extras ride on component properties the look-and-feel reads: `"split"` is where the
  feedback arc turns red, `"alert"` turns a whole value arc red. Colours stay in
  `LookAndFeel.cpp`; the editor only publishes state.
- `paint()` reads a snapshot the 30 Hz timer refreshes, and the timer calls `repaint()`
  only when that snapshot changes, so an idle UI is not repainting thirty times a second.
- The time knob has no `SliderAttachment`. It rides the millisecond scale in both modes and
  writes `time_div` in sync through `snapValue`, never `setValue` mid-drag, and both of its
  parameter attachments ignore incoming values while the knob is held. That is what stops a
  drag fighting the float round trip through the parameter.
- `ValueField`'s label text is what seeds its editor, so it carries the unit. A field whose
  unit the parameter's `getValueForText` cannot parse needs its own `onEdit` - that is why
  delay time and speed have one.

## Conventions

- Zero warnings. Verify with a Release build before committing.
- No allocation, locks or I/O on the audio thread.
- Self-documenting code, no comments unless critical. Minimal diffs.
- Commits: imperative, short, no period.
- JUCE Font API: `juce::FontOptions`, not the deprecated float constructor.
- Spacing is a 3-choice parameter and "Chain" is appended last, so the indices saved by
  earlier releases still mean what they meant. Normalized host automation does break:
  Tape moves from 1.0 to 0.5 and Chain takes 1.0. This is accepted before v1.0 and documented
  in README.md; do not confuse saved choice-index compatibility with automation compatibility.
- **ASCII only in string literals.** `juce::String (const char*)` decodes as Latin-1, not
  UTF-8, so an em-dash or arrow in a UI string arrives as mojibake. Write `-`, not `—`.
  Comments are unaffected.

## Presets

The `PRESET [combo] [Save...]` row appears in **every debug build** (all formats) and in
the release standalone. Release plugin builds hide it and leave preset management to the
host; `-DVSPD_PRESET_AUTHORING=ON` opts a release build back in.

Authoring in the standalone:

```bash
VSPD_PRESET_DIR=$PWD/presets \
  build/VarispeedDelay_artefacts/Release/Standalone/VarispeedDelay.app/Contents/MacOS/VarispeedDelay
```

Authoring in a DAW — build Debug and point the DAW at `build-debug/.../Debug/VST3`:

```bash
cmake -B build-debug -DCMAKE_BUILD_TYPE=Debug && cmake --build build-debug -j8
```

A DAW launched from Finder will not have inherited `VSPD_PRESET_DIR`, so presets land in
`~/Documents/VarispeedDelay/Presets` unless the DAW itself is started from a shell that
sets it. The Save dialog prints the destination directory. Copy the files into `presets/`
to commit them.

Run the standalone binary directly — `open` does not pass environment variables through.
Adding a preset file needs a `cmake ..` before it is embedded (CMake globs at configure
time).

## PluginKit verification

Read [PluginKit instructions](libs/PluginKit/AGENTS.md) before changing the shared
helpers. Update the gitlink only after publishing and verifying a shared revision.
Review `tests/parameters.txt` against the previous host contract before changing it.
Running `ContractTests` without arguments prints the current schema. Keep the VSPD preset environment and unversioned preset loader. Check both legacy and named render commands.

Run from the root with a single-config Release build. The Python check runs CTest,
checks the required test names and exercises valid and invalid Shot commands.

```sh
git submodule update --init --recursive
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build --config Release --parallel 4
cmake --build build --config Release --target VarispeedDelayShot
python3 libs/PluginKit/scripts/check.py VarispeedDelay contract engine presets --size 800 500 --scenario "rev --param speed=0.5 --param direction=1" --scenario "sync --param time_sync=1 --param spacing=2"
```

Review `build/shots/` and report skipped AU checks (exit 77). The contract
test checks ordinary and aligned C++ new/delete on the processing thread.
On macOS it also checks malloc, calloc, realloc and free via a test-only library.
Check locks, I/O and long copies separately. Shot supports standalone
`--check-timers` on macOS and Windows. The check script verifies timer delivery. Debug tracing uses
a bounded audio queue drained by the message thread. Release omits the trace.
