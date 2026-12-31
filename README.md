# WarpLatch

[![Build add-on](https://github.com/rifataligamedev/WarpLatch/actions/workflows/build.yml/badge.svg)](https://github.com/rifataligamedev/WarpLatch/actions/workflows/build.yml)
[![Latest pre-release](https://img.shields.io/github/v/release/rifataligamedev/WarpLatch?include_prereleases&label=release)](https://github.com/rifataligamedev/WarpLatch/releases)

WarpLatch is a fork of **FrameWarp**, a ReShade add-on that turns the game's picture to where you are aiming
just before it is shown, so mouse-look feels newer even when the game renders fewer frames than your screen
shows. Clicks, movement and the game simulation still run on the game's schedule.

> **Status: version 1.0 in progress.** The current pre-release,
> [Version 1.0 in progress](https://github.com/rifataligamedev/WarpLatch/releases/tag/v1.0-in-progress), is a
> working baseline for the session diagnostics recorder, not a finished 1.0. The baseline add-on
> (`FrameWarp.addon64`, built from `bdab835`) is attached to that release; you can also get it from the latest
> successful **Build add-on** workflow run (Actions -> Build add-on -> Artifacts -> `FrameWarp-addon64`) or
> build it yourself.

> **Testing status:** this fork has been tested only in **Bright Memory: Infinite** (on a GeForce GTX 1050 Ti).
> It should work with other Streamline games, but none has been tested yet.

## What it is

FrameWarp is a ReShade add-on (Windows x64, Direct3D 12, C++20) that reads the mouse or controller input and
warps the finished game frame to match it at the last moment, right before display.

This repository is a **fork** of [chasmlol/reflex2-framewarp-reshade](https://github.com/chasmlol/reflex2-framewarp-reshade)
(upstream v0.6.0, MIT licence). Upstream FrameWarp uses **NVIDIA Reflex 2 Frame Warp** (`nvngx_latewarp.dll`)
and was built for Cyberpunk 2077 on RTX cards: NVIDIA's runtime is RTX-only, and the game has to hand its camera
and depth to Streamline. This fork keeps that path and adds independent work so the same idea runs on Pascal
cards (developed on a GeForce GTX 1050 Ti) and in games the NVIDIA runtime cannot reach.

The add-on keeps upstream's names: the file is `FrameWarp.addon64`, log lines start with `[FrameWarp]`, and
settings live under `FrameWarp` in `ReShade.ini`. "WarpLatch" is the name of this repository and its releases.

## Warp paths

| Path | How it works | Needs |
|---|---|---|
| NVIDIA Reflex 2 Frame Warp (upstream) | Calls NVIDIA's `nvngx_latewarp.dll` (NGX feature 15) just before the frame is presented, in a game that uses Streamline 2.x | An RTX GPU; e.g. Cyberpunk 2077 with DLSS and DLSS Frame Generation |
| Software warp ("Games without Streamline") | The add-on's own Direct3D 12 compute shader (`src/shaderwarp.*`) reprojects the game's frame using the mouse movement the game has not shown yet | Any Direct3D 12 GPU; no RTX, no NVIDIA runtime, no Streamline |
| Streamline 1.x hook | Hooks the game's `sl.interposer.dll` (the Streamline 1.x API) to read its camera, depth and layer tags, then warps through the software warp | A game that ships Streamline 1.x, e.g. Bright Memory: Infinite |

## What this fork adds

- **Software warp** (`src/shaderwarp.cpp`, `src/shaderwarp_shader.inl`) - a compute shader that takes the same
  inputs as NVIDIA's runtime (picture, depth, the two cameras, HUD picture and mask) and writes the same output:
  depth-based reprojection, or a single-step ray map when the camera only turned on the spot, with the HUD laid
  back on with the same formula. No RTX card and no Streamline are needed.
- **Turn auto-calibration** (`TurnAutoCalibrate`, on by default) - the fallback has no camera matrices, so it
  learns how far the view turns per mouse count from the pictures themselves. Each presented frame is reduced on
  the card to a 128 x 72 grid of brightness values and measured against an older recent frame whose mouse totals
  predict a turn of 0.30 to 3.00 degrees at the current guess. The middle half of the last 49 measurements must be
  tight (under 30% of the middle value) and the value in use within 6% of it before the warp is trusted; until
  then the game's frames are shown as they are. The measured value is saved to the ini.
- **Hold HUD still** (`HoldHudAuto`, on by default) - the fallback has no HUD-free picture, so the HUD is marked
  by what stayed put while the view turned, plus a one-pixel margin. Marked pixels keep the game's own pixel, and
  the bicubic resample leaves them out instead of sampling HUD colour.
- **Extra frames** - between real game frames, warped copies of the game's newest frame aimed where the mouse
  points at that moment. In this fork the Extra frames setting defaults to 60 (0 turns it off). Each picture is
  handed over just after a screen refresh, a whole number of refreshes apart, so the turn updates at a steady
  interval rather than in bursts; the setting is an upper limit (on a 144 Hz screen, 60 comes to every third
  refresh, 48 a second; on a 60 Hz screen it is every refresh). The value is a cap, not a promise: in a recorded
  30 fps session the layer handed over 40 to 55 extra pictures a second.
- **Raw mouse input takeover** - for games that read the mouse in batches through `GetRawInputBuffer` (Unity
  games such as ULTRAKILL): the add-on hooks `GetRawInputData`, `GetRawInputBuffer` and
  `RegisterRawInputDevices`, keeps the reports, and hands them back to the game in the same order it reads them,
  so it knows which report each frame's camera was drawn from.
- **Streamline 1.x hook** (`src/sl1hook.cpp`) - patches the `sl.interposer.dll` exports with Microsoft Detours
  (bundled in `third_party/detours/`), chained on top of any other mod's hooks such as OptiScaler's, so cameras,
  depth and layer tags from a Streamline 1.x game reach the add-on. Hooks that are placed stay placed; if an
  essential one (`slSetConstants`, `slSetTag`, `slEvaluateFeature`) is missing, the game is treated as one
  without Streamline and the missing ones are tried again about once a second.
- **Session diagnostics recorder** (opt-in, off until enabled) - writes a per-run record of what each picture
  was, when it was handed over and what the card was doing, so a play session can be described accurately
  afterwards. See [Session diagnostics recorder](#session-diagnostics-recorder) below.

## Limits, stated plainly

- Moving objects ghost, as they do with NVIDIA's runtime: the warp has no motion vectors and keeps no history.
- Pixels revealed at the screen edge keep the nearest edge colour, or are smeared along the motion if **Edge
  blur** is set.
- With the software warp, HUD parts that are see-through or anti-aliased over a moving scene are not held (the
  one-pixel margin takes in the rim next to an opaque part), and animated counters and HUD elements that move
  with the view are not held either. The un-warped strip beside the HUD is one frame old, as with NVIDIA's
  runtime.
- The software warp needs a game that turns the view with the mouse and draws its HUD in the same place from
  frame to frame (ULTRAKILL's HUD does; a HUD that slides in or bounces does not hold). It is written for
  `R8G8B8A8`, `B8G8R8A8`, `R10G10B10A2` and `R16G16B16A16_FLOAT` swap chains; another format is shown unwarped
  and logged once.
- A BGRA swap chain (`B8G8R8A8_UNORM` or `_SRGB`) is warped through two small bridge passes, with sRGB values
  left as stored; that path has been tested on WARP only, not yet seen in a real game.
- **Never load this into an online or anti-cheat game.** It hooks game functions and modifies HUD shaders in
  memory; it is for single-player use only.

## Getting the add-on

`FrameWarp.addon64` is available three ways. The
[v1.0-in-progress release](https://github.com/rifataligamedev/WarpLatch/releases/tag/v1.0-in-progress) attaches
the baseline build (built from `bdab835`, 718,336 bytes, SHA256
`DD4A4812AD8D0300572D17BF64D9EF3924B1B43974BABD02B5798826F1BDBB22`); `v1.0-beta` and `v0.5` are source tags
only.

1. **Release download.** Open the [v1.0-in-progress release](https://github.com/rifataligamedev/WarpLatch/releases/tag/v1.0-in-progress)
   and download `FrameWarp.addon64` from its assets. Check the SHA256 above after downloading.
2. **GitHub Actions (nothing to install).** Open the repository's **Actions -> Build add-on**, pick the latest
   successful run and download **FrameWarp-addon64** from its **Artifacts** section. The ZIP contains
   `FrameWarp.addon64`. CI runs the software-warp maths check, `build.bat` and `tests\run.bat`. The artifact
   expires after 90 days; the release asset above does not.
3. **Build it yourself.** You need Windows 10/11 x64, Visual Studio 2022 or newer (or its Build Tools) with the
   "Desktop development with C++" workload, Git with Git LFS, and Python 3 on PATH for the maths check. Run
   `build.bat`, then `tests\run.bat`. Both fetch the ReShade, ImGui and Streamline NGX headers into `deps/`
   first. The add-on is written to `build\FrameWarp.addon64`.

The offline tests cover logic only (software-warp maths, calibration, the HUD mark rule, the resampled picture,
camera tracking, the limiter, latency, the recorder); they run without a game and without a GPU. A passing
offline test proves logic, not in-game behaviour.

Runtime files that are not distributed here:

- `nvngx_latewarp.dll` - NVIDIA's Frame Warp runtime, needed only for the Reflex 2 path (RTX + Streamline 2.x).
  `scripts\get-frame-warp-file.cmd` fetches it. The software warp needs no NVIDIA runtime.
- `dxcompiler.dll` and `dxil.dll` - Microsoft's shader compiler, needed only for the Cyberpunk 2077 HUD rebuild
  (upstream path); `scripts\get-shader-compiler.cmd` fetches them.

The `installer/` folder is upstream's Cyberpunk 2077 setup app and is not used by this fork's builds.

## Install and first run

1. Install ReShade with **full add-on support** into the game folder (`dxgi.dll` or `d3d12.dll`).
2. Copy `FrameWarp.addon64` next to ReShade's `dxgi.dll`, usually in the game's executable folder. Add NVIDIA's
   runtime file beside it only if you are using the Reflex 2 path.
3. Start the game and open ReShade's overlay (default key Home); the **Frame Warp** tab is the add-on's page.
   **F10** switches the warp on and off (a high beep for on, a low one for off).
4. In `ReShade.log` (next to ReShade's `dxgi.dll`), one of these lines says which warp path is in use:
   - `Frame Warp: NGX initialised for the add-on` - NVIDIA's runtime (RTX card);
   - `Frame Warp: shader warp ready (compute shader; no NVIDIA runtime needed)` - the software warp;
   - `Frame Warp: neither NVIDIA's runtime nor the shader warp is usable here: ...` - with the reason.

The upstream manual-install guide for Cyberpunk 2077 on RTX cards (ReShade, NVIDIA's runtime, the HUD
compiler) is kept for reference in [docs/manual-install.md](docs/manual-install.md).

## Settings

Settings live under `FrameWarp` in `ReShade.ini`; the menu is on the add-on's ReShade page.

| Menu label | Config key | Default | Notes |
|---|---|---|---|
| Frame Warp (F10) | - | on | Switches the warp on and off during play. |
| Movement | `Movement` | off | Moves the warped picture to the newest camera the game has made. |
| Controller | `Controller` | on | The warp and Draw ahead follow a controller's stick too. |
| Base FPS cap / Base FPS | `BaseFpsCap`, `BaseFpsLimit` | off (80 fps when ticked) | 10 to 500 fps; caps the game's own frames only. |
| Frame generation / Multiplier / Frame generation timing | `FrameGen`, `FrameGenMult`, `FrameGenTiming` | off / 0 (game's) / Original | Shown only when the game asks Streamline for DLSS Frame Generation (RTX 40/50 cards, e.g. Cyberpunk 2077): enables generated frames under the warp, and Extra frames are off while it is on. Spaced reads input as each picture arrives; try it for judder at 2x. |
| Extra frames (fps) | `ExtraFps` | 60 | 0 turns it off; the far-right setting removes the limit. Borderless or windowed, 8-bit or 10-bit swap chain. |
| Input delay (ms) | `InputDelay` | 0 | 0 to 50; aims the warp where the mouse pointed this many ms ago. |
| Draw ahead | - (stored in `framewarp-ahead.txt`) | 0.70 | 0 to 2.0; predicts where you will look when the warp runs. PgUp/PgDn adjust it in game. |
| Edge blur | `EdgeBlur` | 0 | Smears the revealed edge instead of keeping the nearest edge colour. |

**Games without Streamline** (software warp):

| Menu label | Config key | Default | Notes |
|---|---|---|---|
| Fallback when the game does not use Streamline | `GenericFallback` | on | Turns on the software warp when the game does not hand its camera to Streamline. |
| Turn per mouse count (deg) | `TurnDegreesPerCount` | learned | Dragging the slider sets the value by hand and switches auto-calibration off. |
| Learn the turn from the picture (auto-calibrate) | `TurnAutoCalibrate` | on | Keeps the slider on the value measured from the pictures. |
| Vertical field of view (deg) | `VerticalFov` | - | 20 to 140; match the game's own setting. |
| Depth direction | `DepthDirection` | auto | 0 auto, 1 normal, 2 reversed; set by hand if the picture warps the wrong way. |
| Keep the HUD still while the world turns | `HoldHudAuto` | on | Marks pixels that stay put and keeps the game's own pixel there. Starts once the turn per count is measured. |

The software warp also leaves what is nearer than 0.75 m (the gun and arms) out of the warp; change the
distance in `framewarp-gun.txt` beside the add-on (0 leaves nothing out).

**Advanced** on the add-on's page, for looking at the warp rather than for play: Freeze the frame, Zoom out,
Black where nothing is warped and Gun held still (draws the gun and arms where the game put them while the world
is drawn ahead) are not kept between runs. Hide the small counters and Big fps and latency are saved. Record
mouse and frames (3 min) writes `framewarp-record.csv` for tuning Draw ahead, untick itself when done, and is
separate from the session recorder below.

## Session diagnostics recorder

An opt-in record of what a play session was like. It is **observation only**: the warp, pacing, hold-back,
extra-frames layer and presentation paths are unchanged, and the hooks never gate on it.

**Turning it on:** create an empty file named `framewarp-session.on` beside the add-on (next to
`FrameWarp.addon64`). Without that file nothing is created and no extra work is done. With it, the add-on
creates a folder `framewarp-sessions\` beside itself, and each run writes its own set of files named after the
local start time and process id (for example `20261231-194841-p276`). Delete the switch file to turn it off
again.

| File | Contents |
|---|---|
| `<run>-report.txt` | The whole-session report: totals, percentiles, worst windows, worst stalls, outcomes with reasons, marker and counter checks. |
| `<run>-events.log` | The run's `[FrameWarp]` lines plus lifecycle and state-change lines. |
| `<run>-frames.csv` | One row per hand-over: what was shown, when, the aim, the mouse, the camera. |
| `<run>-incident-<n>.txt` | Snapshot of the moments around a stall or failure (at most 20 per run). |

- Every 5 s window is written and flushed to disk, so a hard exit loses at most the current window; a clean
  exit closes the session and finishes the report.
- The newest 20 run sets are kept; older ones are deleted at the start of the next session.
- Size: a 10-minute run is about 4 MB of timeline and about 3 MB of event log.
- **Nothing is uploaded.** The files stay on your disk under `framewarp-sessions\`.
- What it records: the hand-over timeline (layer, extra-aim and game hand-overs), gaps and cadence, warp
  outcomes with reason codes, hold-back and the layer's own fence timings, card state (video and shared memory
  samples, present-hook and layer-thread cost, the recorder's own cost and drops), camera and mouse samples, and
  per-window display statistics (deltas of the swap chains' `GetFrameStatistics` counters).
- Things to know when reading a report: the gap and stall counts include the game's own frame cadence (at 30 fps
  the game's frames arrive about 33 ms apart, so the "stalls" count designed gaps too), and the game-chain
  counters are labelled as chain counters that can jump in bulk. A window summary line looks like this one from
  a recorded session:

```text
[   20.000] [15.000-20.000 s] Frame Warp card: video memory 2.51 of 3.30 GB in use (budget 3.30; peak sample 2.51), shared 0.10 of 3.57 GB; the recorder cost 0.5 us a record on average (at most 32.6 us; present hook 0.5, layer thread 0.5, logging 0.4, poller 0.0, marker 0.0 us) and 0 records were dropped; ...
```

The recorder was added on 31 December 2026 and its offline tests pass. Earlier builds were exercised in real
sessions; the clean-shutdown and hand-over check lines added in this baseline are test-verified, and one real
session on this build is still pending. The design notes are in
[docs/plan-session-diagnostics.md](docs/plan-session-diagnostics.md).

## Documentation

| Document | What is in it |
|---|---|
| [docs/advanced.md](docs/advanced.md) | Settings and technical notes: camera prediction, frame generation and the HUD, latency, extra frames, diagnostics. |
| [docs/gtx-software-warp.md](docs/gtx-software-warp.md) | The software warp: what the fallback does, raw input takeover, limits, checking the build. |
| [docs/base-fps.md](docs/base-fps.md) | How the Base FPS cap works. |
| [docs/plan-session-diagnostics.md](docs/plan-session-diagnostics.md) | The session recorder's design and file layout. |
| [docs/plan-upscaler-games.md](docs/plan-upscaler-games.md) | Bright Memory: Infinite findings (dated proposal; the Streamline 1.x hook now lives in `src/sl1hook.*`). |
| [docs/plan-v1.0.md](docs/plan-v1.0.md), [v1.1](docs/plan-v1.1.md), [v1.2](docs/plan-v1.2.md) | Dated work plans. |
| [docs/log-report-2026-12-26.md](docs/log-report-2026-12-26.md) | Analysis of one ULTRAKILL session log. |
| [docs/architecture-notes.md](docs/architecture-notes.md) | Contributor map: threads, locks, ownership, shared state. |
| [docs/manual-install.md](docs/manual-install.md) | Upstream manual install for Cyberpunk 2077 on RTX cards (reference). |
| [docs/research/](docs/research/) | Dated research notes: Frame Warp on Streamline 1.x, mouse-look smoothness, whether `nvngx_latewarp.dll` runs on Pascal, Reflex 2 on AMD, motion-aware reprojection, and more. |
| [AGENTS.md](AGENTS.md) | Repository map and build/test commands for contributors. |

## Releases and version history

| Release or tag | What it is |
|---|---|
| [v1.0-in-progress](https://github.com/rifataligamedev/WarpLatch/releases/tag/v1.0-in-progress) | **Version 1.0 in progress** (pre-release): the session diagnostics baseline. `FrameWarp.addon64` (built from `bdab835`) is attached. |
| [v1.0-beta](https://github.com/rifataligamedev/WarpLatch/tree/v1.0-beta) | 1.0 beta: trust and rate fixes, per-device lifecycle, extra-layer stop log, offline checks. Source only; not yet passed the gameplay checks in `docs/plan-v1.0.md`. |
| [v0.5](https://github.com/rifataligamedev/WarpLatch/tree/v0.5) | Fork version 0.5: refresh-paced extra layer, optional waitable swap chain, BGRA swap chains, steadier calibration verdicts. |

The upstream project's own releases (v0.6.0, Cyberpunk 2077 and RTX cards) are on
[chasmlol/reflex2-framewarp-reshade](https://github.com/chasmlol/reflex2-framewarp-reshade/releases) and do not
include this fork's work.

## Credits and licence

- **Upstream:** [chasmlol/reflex2-framewarp-reshade](https://github.com/chasmlol/reflex2-framewarp-reshade),
  MIT licence, Copyright (c) 2026 chasmlol. The runtime wrapper follows
  [chasmlol/reflex2-warp-lab](https://github.com/chasmlol/reflex2-warp-lab).
- **Bundled third-party code:** Microsoft Detours 4.0.1 in `third_party/detours/` (MIT, Copyright (c) Microsoft
  Corporation).
- **Fetched at build time (not in this repository):** ReShade 6.8.0 add-on headers (BSD 3-Clause), Dear ImGui
  1.92.5 (MIT), NVIDIA Streamline v2.12.0 NGX SDK headers and import library.
- **Not included and not covered by this repository's licence:** NVIDIA's runtime DLLs (`nvngx_latewarp.dll`)
  and Microsoft's shader compiler (`dxcompiler.dll`, `dxil.dll`).

The licence text is in [LICENSE](LICENSE) (MIT, plus a paragraph saying it covers only the files in this
repository; GitHub therefore shows it as "Other" rather than detecting MIT). Use it in single-player games only.
