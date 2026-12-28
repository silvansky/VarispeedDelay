# Varispeed Delay

[![build](https://github.com/silvansky/VarispeedDelay/actions/workflows/build.yml/badge.svg)](https://github.com/silvansky/VarispeedDelay/actions/workflows/build.yml)
[![KVR](https://img.shields.io/badge/KVR-VarispeedDelay-e07b39)](https://www.kvraudio.com/product/varispeeddelay-by-valentine-silvansky)

JUCE audio plugin (VST3 / AU / Standalone): a delay where every repetition is replayed at
a different tape speed — pitch and duration change together.

![VarispeedDelay](docs/screenshot.png)

[Demo video](https://youtu.be/MTJbedOc2To)

- time knob, free (0.1 ms – 20 s, floored at the audio buffer) or tempo-synced (up to 2 bars),
  with tap tempo and a ring showing where each note division falls at the current tempo
- speed knob 1/4x – 4x, with a 3x3 shortcut grid: octaves plus fourths and fifths
- feedback 0–2, raw (cumulative varispeed) or stable (one-shot varispeed) recycling
- 7-band graphic EQ in the repetition path, ±12 dB, bypassable
- separate dry and wet levels
- slow repetitions overlap the following ones, never cut off at the period boundary
- time mode switch: regrid the tail on a time change, or bend it like tape
- spacing switch: keep repetitions on the grid, or let them run away like a tape loop
- PPQ-anchored sync, so a bounce matches what was auditioned from any start point
- short crossfades at repetition edges and at the input/recycle join for click protection
- soft clip in the recycle path with an adjustable threshold, −36 to −1 dBFS; the knob's
  arc turns red while it is actually working
- loop-gain readout — feedback times the largest EQ boost, since that boost compounds too —
  so the point where the tail stops decaying is visible rather than guessed
- resizable UI: pick a zoom or drag the corner; every value can be typed, shift-drag is
  fine control, double-click resets, and hovering anything explains it in the footer

## Pre-release compatibility

Compatibility-breaking changes are accepted before v1.0. Adding CHAIN changes the
normalized Spacing automation values: TAPE moves from `1.0` to `0.5`, and CHAIN now uses
`1.0`. Existing host automation (including VST3 automation) that selected TAPE at `1.0`
will select CHAIN after upgrading. Update those automation points to TAPE in your host.
GRID remains `0.0`; saved plugin state and presets retain their existing choice indices.

## Build

JUCE comes in as a submodule, so clone recursively:

```bash
git clone --recurse-submodules https://github.com/silvansky/VarispeedDelay.git
cd VarispeedDelay && mkdir -p build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Release && cmake --build . -j8
ctest --output-on-failure          # engine + preset/parameter unit tests
```

Artefacts land in `build/VarispeedDelay_artefacts/Release/{Standalone,AU,VST3}/`.
The UI screenshot above is regenerated offscreen, without running the app, by the
`VarispeedDelayShot` target - see `AGENTS.md`.
`./install-au.sh` signs the AU, installs it to `~/Library/Audio/Plug-Ins/Components` and
runs `auval`; `--system` installs to `/Library` instead and asks for sudo.

CI builds and tests every push on macOS (universal, arm64 + x86_64) and Windows, and
pushing a `v*` tag attaches the zipped VST3 / AU / Standalone builds to a release.
Prebuilt binaries are on the [releases page](https://github.com/silvansky/VarispeedDelay/releases).

## Tested hosts

| Platform | Host | Format |
|---|---|---|
| macOS | Logic Pro | AU |
| Windows | FL Studio | VST3 |
| Windows | Ableton Live | VST3 |

## Docs

| File | What it covers |
|---|---|
| `USAGE.md` | what every control does, and the behaviours that are deliberate rather than bugs |
| `STYLE.md` | the UI style guide: canvas, palette, type, knob and chip anatomy, interaction rules |
| `plan.md` | the design: generation/voice model, feedback topologies, fades, sync, phases |
| `AGENTS.md` | build commands, conventions, and the engine invariants to know before changing it |

## Licence

This project uses JUCE under the **AGPLv3**, so any plugin binary built from this
repository is a combined work covered by the AGPLv3 — see `LICENSE`. Distributing such a
binary means making the complete corresponding source available to its recipients.

The code written for this project (`src/`, `tests/`, the CMake files) is additionally
offered under the **MIT License** (`LICENSE-MIT`) when used independently of JUCE, so the
delay engine and EQ can be reused freely. `COPYRIGHT.md` spells this out.

## Status

Engine, UI, sync, EQ and preset machinery are implemented; all three formats build
warning-free and the unit tests pass. The AU passes `auval` and runs in Logic Pro; the
VST3 runs in FL Studio and Ableton Live on Windows.

Outstanding: factory preset *content* (the mechanism is done, but presets have to be
dialled in by ear in the standalone), a pluginval run, and the by-ear tuning of glide,
bend limits, clip threshold and interpolation order.

## Reproducing the checks

Initialize [PluginKit](https://github.com/silvansky/PluginKit) and any other
submodules with `git submodule update --init --recursive` before configuring.
After a Release build with `BUILD_TESTING=ON`, run these commands from the root.

```sh
ctest --test-dir build -C Release --output-on-failure --no-tests=error
cmake --build build --config Release --target VarispeedDelayShot
build/VarispeedDelayShot --list
build/VarispeedDelayShot --out build/editor.png --scale 1 --param speed=0.5 --param direction=1
```

With a multi-config generator look in `build/Release/` for the renderer.
See the [Shot options](https://github.com/silvansky/PluginKit#integration)
for WAV input, bus layouts, parameter overrides and hover coordinates.
On macOS CTest loads the built AU directly. To install it separately, run
`./install-au.sh` for the current user or `./install-au.sh --system` for all users.
The script backs up an existing component and runs `auval`.

The workflow checks Release builds and archives on pull requests, main and
manual runs. A matching version tag enables publication after the workflow
verifies the draft release assets. macOS signing is ad hoc without notarization.

### Authoring presets

Use Save in Debug or Release Standalone. Files go to `Documents/VarispeedDelay/Presets`
unless `VSPD_PRESET_DIR` points elsewhere. For Release AU/VST3 authoring
configure with `-DVSPD_PRESET_AUTHORING=ON`. The loader checks the product
and preset version before resetting omitted controls to defaults. Unversioned VarispeedDelay files remain supported.

Copy selected XML files into `presets/` in this repository, rerun
`cmake -S . -B build`, then rebuild. Only embedded files become host programs.
Use `--preset "Name"` before parameter overrides when rendering a preset.
