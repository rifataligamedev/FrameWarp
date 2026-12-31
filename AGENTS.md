# AGENTS.md

Notes for AI coding agents working in this repository. Read this first, then [README.md](README.md) for the
user-facing overview and the matching page in `docs/` for the area you are changing.

## What FrameWarp is

FrameWarp is a ReShade add-on (Windows x64, Direct3D 12, C++20 / MSVC) that updates a game's picture with the
player's most recent mouse or controller input just before display, so camera turns feel faster. One add-on,
several ways of doing the warp:

- **NVIDIA Reflex 2 Frame Warp** - calls NVIDIA's runtime `nvngx_latewarp.dll` (NGX feature id 15) right before
  the frame is presented. Works in games that use NVIDIA Streamline (DLSS); originally made for Cyberpunk 2077.
  MIT licence, Copyright (c) 2026 chasmlol; upstream: https://github.com/chasmlol/reflex2-framewarp-reshade
- **Software warp** (`src/shaderwarp.*`) - the same reprojection as a D3D12 compute shader, used when NVIDIA's
  runtime is not usable on the machine or GPU (games without Streamline, GPUs without Reflex 2). See
  `docs/gtx-software-warp.md`.
- **Streamline 1.x hook** (`src/sl1hook.*`) - for games that ship Streamline 1.x (the 1.0 API), such as
  Bright Memory: Infinite: patches the `sl.interposer.dll` exports on top of any other mod's hooks, so the
  add-on can read their cameras and depth. Uses the bundled Detours in `third_party/detours` (see "Third-party dependencies").
- **Extra frames** ("ExtraFps" in the config) - between real game frames the add-on can present warped copies of
  the newest frame, aimed at the mouse as it is at that moment. Menu slider; default 60, `0` turns it off.
  The value is a cap the layer is asked for, not a promise of what is shown.

## Repository layout

| Path | Contents |
|---|---|
| `src/framewarp.cpp` | The add-on itself (one file, about 620 KB): config, ReShade overlay, hooks, present loop, passes, HUD and Extra-frames layers. Most changes land here. |
| `src/descriptor_layout.h` | The descriptor ranges on each warp slot's `Own::views` heap: the heap size (64 descriptors) and one named, non-overlapping range per dispatch site (namespace `warp_views`), with `constexpr` fit and overlap checks held by `static_assert`. Header-only, so no compile-list change. Every dispatch on a slot's view heap uses its range's `first` offset (or a `constexpr` range constant); never pass a numeric offset and never reuse a range within one command list. See `docs/architecture-notes.md` Section 4.7. |
| `src/host.h` | Host seam for `framewarp.cpp`: the log line, setting get/save and the folder next to the module, behind hooks that default to ReShade's calls. The offline camera test replaces the hooks instead of rewriting the source (Step 1). |
| `src/calibration.cpp`, `calibration.h` | The turn per mouse count measured from the picture (games without Streamline): luma pass, grid fit, measurement ring and the trust decision. Reaches the add-on's device, fence, auto switch, turn value, clock and barrier helper through `CalibrationHost`. |
| `src/passes.cpp`, `passes.h` | The twelve shared compute passes: shader sources, root signatures, pipelines, and the once-only build (`pass_objects`) and release (`pass_forget`). The storage and build state (`PassBuildState`) are private; other code uses `PassId`, `pass_get` (borrowed raw pointers), `pass_build_state` and `pass_compile` (also used by the look's codes pass, which stays in `framewarp.cpp`). Reaches the add-on's device and slot-heap callback through `PassHost`; dispatch, pass order and `pass_heaps` stay in `framewarp.cpp`. A test-only failure hook (`FRAMEWARP_TEST_HOOKS`) is compiled only into the camera test. |
| `src/back_bridge.cpp`, `back_bridge.h` | The BGRA back-buffer bridge: its shader sources, root signatures, pipelines, view heaps and render-target heap, the once-only build (`back_objects`), the release (`back_forget`, release stage (e)) and the two helpers that use it (`back_to_colour`, `put_on_back`). The storage and build state (`BackBridgeState`) are private; other code uses `back_get` (borrowed raw pointers) and `back_build_state`. Reaches the add-on's device through `BackBridgeHost`; `bgra_format`, `picture_format` and the present paths stay in `framewarp.cpp`. |
| `src/smear.cpp`, `smear.h` | The edge smear: its shader source, root signature, pipeline, picture, the picture record, the build state (`SmearBuildState`), the build and picture remake (`smear_objects`), the release (`smear_forget`, release stage (f)) and the dispatch (`smear_edge`). The storage is private; other code uses `smear_get` (borrowed raw pointers) and `smear_build_state`. Reaches the add-on's device, texture maker and retired-picture callback through `SmearHost`; the `Edge blur` strength setting (`g_smear`) and the counter (`g_smears`) stay in `framewarp.cpp`. |
| `src/hold.cpp`, `hold.h` | Holding the HUD still without the game's help (games without Streamline): its explanation, shader source, root signature, pipeline, the frame-before picture and the mark's three textures, the timing constants, the build and picture remake (`hold_objects`), the per-frame mark (`hold_hud_frame`), the picture release (`hold_hud_forget`, also called by `forget_picture`), the full release (`hold_forget`, release stage (g)) and the build state (`HoldBuildState`). The storage is private; other code uses `hold_hud_get` (borrowed raw pointers) and `hold_hud_build_state`. Reaches the add-on's device, texture maker and retired-picture callback through `HoldHost`; the `HoldHudAuto` setting (`g_hold_hud`), the parked switch (`HOLD_HUD_TEST_PARKED`) and the call-site conditions stay in `framewarp.cpp`. |
| `src/plain_layer.cpp`, `plain_layer.h` | The plain layer: the list (and the thread-local flag that catches it as ReShade makes it), its four slots (allocators, view heaps, sent marks), the fence, the counters and the wait message's once flag, with the build state (`PlainBuildState`), the build (`plain_objects`), the copy and submit (`take_plain`), the list hook (`plain_made_command_list`) and the release (`plain_forget`, release stage (h)). The storage is private; other code uses `plain_get` (borrowed raw pointers; `forget_picture` waits on the fence through it), `plain_build_state` and `plain_objects`. Reaches the add-on's device, output picture, picture, wait event, picture record, texture maker, picture turn and layer hand-over through `PlainHost`; the present-path conditions and `plain_taken` (the Taken record) stay in `framewarp.cpp`. |
| `src/bare_hud.cpp`, `bare_hud.h` | The bare-HUD experiment (framewarp-hudlast): the list (and the thread-local flag that catches it), its eight slots (allocators, view heaps, sent marks), the fence, the wait event, the two pictures the last pass works in (`in`, `out`), their size-and-format record, the once-only-failed flag, the wanted flag, the counters and the tag of the HUD's copies at the last frame shown bare. The storage is private; other code uses `bare_get` (borrowed raw pointers), `bare_wanted`, `bare_set_wanted`, `bare_shown_tag`, `bare_note_shown`, `bare_note_missed`, `bare_take_counts`, `bare_objects` (lazy build), `bare_draw` (slot wait, copy, last pass, copy back and submit), `bare_made_command_list`, `bare_forget` (release stage (i)). Reaches the add-on's device, texture maker, retired-picture callback, `watcher_objects` and `three_into_one` through `BareHost`; the HUD-last decision, its settings (`g_bare_test`, `g_bare_nolay`, `g_bare_off`), `hud_last`'s log lines and `bare_picture` stay in `framewarp.cpp`. |
| `src/hud_look.cpp`, `hud_look.h` | The HUD-look diagnostic (`framewarp-hud.on`): the pipeline map (`HudLookPipeline` per handle), each list's state, the draws and copies collected, the look's state (not started, looking, done), its wanted flag, present count, size and counters, the thread-local handed-over flag, the handlers (init pipeline, bind, targets, render pass, draws, copies, reset), the start and the report (`hudlook_write`). The storage is private; other code uses `hudlook_enable` (called at start-up only when the file is next to the add-on), `hudlook_present` (each present), `hudlook_tagged` (a handed-over HUD-free frame), `hudlook_record_pipeline`/`hudlook_pipeline_count` and `hudlook_forget` (release stage (j), which clears the pipeline map). Reaches the add-on through `HudLookHost`: the callback that removes the trigger file when the look is done (`hudlook_trigger_done` in `framewarp.cpp`). |
| `src/depth_copies.cpp`, `depth_copies.h` | The frame's depth, copied: the tagged resource (`DepthTag`) and its state and size, the three copied textures and their size-and-format record, the copy counter, the format families (`depth_copy_format`) and the copying (`depth_copy`). The storage is private; other code uses `depth_get` (borrowed raw pointers, the record and the tag), `depth_set_tag`, `depth_copy`, `depth_copies_taken` and `depth_forget` (release stage (b2), which also clears the retired list and the frames' depth markers through the host). Reaches the add-on through `DepthHost`: the lock, the card's device, the texture maker, the retired-picture callback, the retired list's clear and the two frame-marker helpers (`retire_clear`, `frame_note_depth`, `frames_forget_depth` in `framewarp.cpp`). |
| `src/layer_objects.cpp`, `layer_objects.h` | The layer's own device objects: the queue, the fence and its sent mark, the list (and the thread-local flag that catches it as ReShade makes it), the list the card's queue takes, the allocator, the upload buffer record (`Own`, declared in `src/watcher_state.h`), the open flag, the tried flag and the test's count of builds. The storage is private; other code uses `layer_get` (borrowed raw pointers and the state), `layer_objects`, `layer_reset_list`, `layer_close_list`, `layer_submit`, `layer_drain`, `layer_made_command_list`, `layer_made_count` and `layer_forget` (release stage (b2)). Reaches the add-on through `LayerHost`: the device the list is made on, the card's device, the release-pending, stop and test flags, the card wait and the upload buffer's make and let-go helpers (`layer_make_own`, `layer_let_own` in `framewarp.cpp`). The layer's thread, window, swap chain and pictures stay in `framewarp.cpp`. |
| `src/device_record.cpp`, `device_record.h` | The record of the device the add-on works on: the card's own device (`g_device`), the game's device (`g_game_device`, ReShade's wrapper of the card's and Streamline's of that) and the device the add-on's own list and the modules' objects are made on (`g_list_device`). The storage is private; other code uses `device_get` (a snapshot), `device_card`, `device_game`, `device_list`, the slots (`device_card_slot`, `device_game_slot`, `device_list_slot`) and `device_card_set`, `device_game_from_list`, `device_game_from_queue`, `device_list_take`, `device_known` and `device_forget` (release stage (l)). Reaches the add-on through `DeviceHost`: the lock (`g_lock`). The pending-release state (`g_release_pending`, `g_release_device`, `g_release_said_stage`) stays in `framewarp.cpp`. |
| `src/watcher_state.cpp`, `watcher_state.h` | The core watcher/list/fence group: the warp's four slots (`Own`: allocators, upload buffers, view heaps and sent marks), the command list (and the thread-local flag that catches it as ReShade makes it), the list the card's queue takes, the fence the queue signals and the gate fence the card waits on, the card watcher thread (which re-aims each warp at the gate and times the card's completion), the wait and stop events, the gate times and the 64-entry timing rings, and the log's late and forced-gate counters (the lag, reach, delay and on-screen counters stay in `framewarp.cpp` and the watcher updates them through the binding). The storage is private; other code uses `watcher_get`, the raw accessors (`watcher_own`, `watcher_list`, `watcher_fence`, `watcher_sent`, `watcher_done` and the two slot accessors), `watcher_rings`, `watcher_take_counters`, the lazy build (`watcher_objects`), the remake (`watcher_remake`), the slot reset and list close (`watcher_reset_slot`, `watcher_close_list`), the gated hand-over (`watcher_run_gate`), the plain present signal (`watcher_signal_present`), the list hook (`watcher_made_command_list`), the notice and waits (`watcher_notice`, `watcher_wait`, `watcher_wait_all`, `watcher_finished`, `watcher_card_done`, `watcher_behind`), the gate openers (`watcher_open_all_gates`, `watcher_open_stale_gates`), the completion reads (`watcher_warp_report`, `watcher_completed_us`) and the release calls (`watcher_stop`, release stage (a); `watcher_forget`, release stage (c)). Reaches the add-on through `WatcherHost`: the late lock, clock, card and list devices, card wait, gate aim-again helper, pending-release finish, `forget_picture`, pass heaps, layer-thread start, device-list take and the watcher-updated counters. |
| `src/gate_aim.h` | The gate's decision about a warp's aim: `gate_aim::next_aim` (aim at the game's next camera) and `gate_aim::again_aim` (aim at the mouse and stick as they are at the gate) as pure inputs, outputs and arithmetic. `aim_next_camera` and `aim_again` in `framewarp.cpp` gather the inputs and write the result. |
| `src/axes.h` | Shared camera directions: `Vec3`, `vec`, `dot` and `Axes`, used by the warp math, camera profiles and `Own`. |
| `src/latewarp.cpp`, `latewarp.h` | Thin wrapper over NVIDIA's Frame Warp runtime (`nvngx_latewarp.dll`), called through NGX on D3D12. |
| `src/shaderwarp.cpp`, `shaderwarp.h`, `shaderwarp_shader.inl` | Software warp compute shader; the HLSL lives in the `.inl`. |
| `src/sl1hook.cpp`, `sl1hook.h` | Streamline 1.x function hooks, chained on top of other mods' hooks (e.g. OptiScaler); a partly placed set keeps its hooks and retries the missing essential ones about once a second. |
| `src/hud_rebuild.h` | Rebuilds Cyberpunk 2077's two HUD compute shaders with one more output (HUD cover in alpha) using Microsoft's shader compiler (`dxcompiler.dll`, `dxil.dll`). Optional at run time. |
| `src/base_cap.h` | Base FPS cap (rate limiter) arithmetic. See `docs/base-fps.md`. |
| `src/camera_profiles.h`, `src/native_cameras.h` | Camera tracking: view modes (first person, third person, driving, transition) and Cyberpunk's own camera calls. |
| `src/pc_latency.h` | Latency counter bookkeeping (which mouse report first reached which picture). |
| `src/spaced_2x.h` | "Spaced" 2x output bookkeeping (frame markers). |
| `src/ngx_compat.cpp` | Separate small add-on built with `build.bat --ngx-compat` (startup-crash workaround for RenoDX DLSS 5). |
| `third_party/detours/` | Microsoft Detours 4.0.1 (MIT, Copyright (c) Microsoft Corporation): `detours.cpp`, `detours.h`, `disasm.cpp`, `modules.cpp`, `LICENSE.md`. Compiled into the add-on for `src/sl1hook.cpp`. |
| `tests/` | Offline tests (no game, no GPU): `run.bat`, `logic.cpp` with the pure suites (`base_cap_tests.h`, `pc_latency_tests.h`, `spaced_2x_tests.h`, `movement_predict_tests.h`), `shaderwarp_math_check.py`, `camera.cpp` and the add-on-source suites, `hold.h`, `hud.h`, `sl1_stubs.cpp`, and `setup/` (.NET tests of installer logic). |
| `tools/` | `hud_rebuild_test` - standalone check of `src/hud_rebuild.h` against one of the game's shader files. |
| `installer/` | .NET 10 WPF setup / updater app (`FrameWarp-Setup.csproj`). See `installer/README.md`. |
| `scripts/` | `fetch-deps.bat` (third-party headers into `deps/`) and helpers for runtime-only files. |
| `docs/` | User and technical documentation, plus `docs/research/` (dated research notes). |
| `.github/workflows/build.yml` | CI: Python maths check, then `build.bat` on `windows-latest`. |

## Documentation

| File | Contents |
|---|---|
| `README.md` | Fork overview: what it is, warp paths, what the fork adds, limits, getting a build, install, settings, the session diagnostics recorder, documentation index, releases and credits |
| `docs/advanced.md` | Settings and technical notes, latency measurement |
| `docs/base-fps.md` | How the Base FPS cap works |
| `docs/gtx-software-warp.md` | Software warp: games without Streamline, GPUs without Reflex 2 |
| `docs/manual-install.md` | Manual installation |
| `docs/architecture-notes.md` | Shared state across `framewarp.cpp` and its extracted modules: threads, locks and lock order, atomics by role, device teardown and ownership, descriptor ranges, section map (module-based audit verified against `3028678`) |
| `docs/plan-upscaler-games.md` | Plan for games with upscaling / frame generation; Bright Memory: Infinite findings |
| `docs/plan-session-diagnostics.md` | Session diagnostics recorder: design, file layout, limits (implemented in `bdab835`, tag `v1.0-in-progress`) |
| `docs/log-report-2026-12-26.md` | Analysis of one session log |
| `installer/README.md` | The setup app and its tests |

### Research notes (`docs/research/`)

Dated snapshots written while the work was going on. They describe the state on their date and are not
updated afterwards; the game logs and session records they cite were local files and are not in this
repository.

| File | Subject |
|---|---|
| `streamline-framewarp-research.md` | Frame Warp on Streamline 1.x: where the time goes, what could be cheaper (Bright Memory: Infinite, GTX 1050 Ti) |
| `mouse-look-smoothness-report.md` | Options for smoother mouse-look at 30 fps on a GTX 1050 Ti |
| `reflex2-latewarp-1050ti-research.md` | Whether `nvngx_latewarp.dll` can run on a GTX 1050 Ti (Pascal) |
| `reflex2-amd-optiscaler-research.md` | Reflex 2 / Frame Warp in AMDNR, an OptiScaler fork |

## Build and test

Requirements: Windows 10/11 x64; Visual Studio 2022 or newer (or its Build Tools) with "Desktop development
with C++"; Git with Git LFS; Python 3 on PATH for the tests; .NET 10 SDK only for the installer.

| Command | Result |
|---|---|
| `build.bat` | `build\FrameWarp.addon64` - the main add-on (calls `scripts\fetch-deps.bat`) |
| `build.bat --ngx-compat` | `build\00-FrameWarp-NGX-Compat.addon64` - the separate small workaround add-on |
| `python tests\shaderwarp_math_check.py` | Offline maths check of the software warp's gather loop; pure Python, no compiler; also the first CI step |
| `tests\run.bat` | Builds and runs `build\logic_test.exe` (pure logic headers only, no add-on source) and `build\camera_test.exe` (includes `src\framewarp.cpp` directly with a test host). Success: exit code 0 and every check PASS |
| `tools\build.bat` | `build\hud_rebuild_test.exe`; run it with a folder holding `dxcompiler.dll` (or `-` for the Windows SDK's) and one of the game's shader blobs |
| `dotnet publish installer -c Release -o build/publish` | The setup executable |
| `dotnet run -c Release --project tests/setup` | Installer logic tests |

## Third-party dependencies

`scripts/fetch-deps.bat` (called by `build.bat` and `tests\run.bat`) fills `deps/`, which is git-ignored:

| Folder | What | Fetched from |
|---|---|---|
| `deps/reshade` | ReShade v6.8.0 add-on headers, `include/` only (BSD 3-Clause) | `crosire/reshade` (sparse clone) |
| `deps/imgui` | Dear ImGui 1.92.5 (docking), commit `3912b3d9a9c1b3f17431aebafd86d2f40ee6e59c` (MIT); ReShade 6.8.0's headers refuse any other version | `ocornut/imgui` |
| `deps/Streamline` | NVIDIA Streamline v2.12.0, `external/ngx-sdk` only: NGX headers and `nvsdk_ngx_d.lib` (stored with Git LFS) | `NVIDIA-RTX/Streamline` (sparse clone) |

**Bundled in this repository:** `third_party/detours/` - Microsoft Detours 4.0.1 (MIT, Copyright (c)
Microsoft Corporation; licence text in `third_party/detours/LICENSE.md`): `detours.cpp`, `detours.h`,
`disasm.cpp`, `modules.cpp`. `build.bat` adds `third_party\detours` to the include path and compiles
`detours.cpp`, `disasm.cpp` and `modules.cpp` for `src/sl1hook.cpp`. It is kept in the repository rather
than fetched into `deps/`, so a fresh clone needs only the downloads `scripts\fetch-deps.bat` makes.

## Files the add-on needs at run time (never committed)

- `FrameWarp.addon64` - built output; goes next to ReShade's `dxgi.dll` in the game folder
  (`docs/manual-install.md`).
- `nvngx_latewarp.dll` - NVIDIA's Frame Warp runtime, not redistributed here. `scripts\get-frame-warp-file.cmd`
  fetches it from Steam's content servers with DepotDownloader.
- `dxcompiler.dll` and `dxil.dll` - Microsoft's shader compiler, needed only for the HUD rebuild;
  `scripts\get-shader-compiler.cmd` fetches them.

## Conventions and rules of the project

- C++20, MSVC (`/std:c++20 /W3 /permissive-`). Source is plain ASCII; comments are short and factual. Keep
  comments that explain non-obvious behaviour. `.bat` / `.cmd` files use CRLF (`.gitattributes`).
- `src/framewarp.cpp` is one very large file: make small, targeted edits, and re-read the surrounding code
  before changing anything.
- Tests are offline and deterministic; they pull pure logic out of the sources. A passing offline test proves
  logic, not in-game behaviour. Never claim something works in a game without a real run log showing it.
- No binaries, DLLs, logs, frame dumps or third-party runtime files in the repository. `.gitignore` already
  excludes `*.dll`, `*.addon64`, `*.log`, `*.csv`, `*.bmp`, `build/`, `deps/`, `VSS/`, `Git/`,
  `artifacts/` and object / library files.
- Scripts and tests must stay relocatable: no absolute paths from a particular machine.
- Settings live under the `FrameWarp` section of the ReShade config; read them the way the existing code does.
