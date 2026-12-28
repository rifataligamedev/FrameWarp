# FrameWarp improvement research: calibration, pacing, and Streamline paths

*Context: 28 Dec 2026. Bright Memory: Infinite on a GTX 1050 Ti (4 GB), 1080p, 60 Hz, game running near 30 fps, with the add-on's extra layer producing about 60 pictures/s. Research note only: no source was changed, nothing was built, and the game was not run for this note. Code references are to the current `src/framewarp.cpp`; Streamline references are to the local `deps/Streamline` copy (2.12.0) unless a public URL is given.*

## Verdict

**Plain language.** The best value is not a new renderer or an RTX-only path. It is making calibration stop trusting the wrong things when the gun scope changes field of view (FOV), and when mouse reports and camera frames are sampled at slightly different times. Those two problems explain the "calibration trust collapse" and the frequent "miss" verdicts better than the warp math does. The extra layer's 55-60 pictures/s display is mostly by design: identical aim is skipped and the layer is capped at 60. A waitable swapchain is a cheap experiment for queueing, not a promised frame-rate fix. Streamline 2.x camera prediction is real and useful for future SL2 games, but it is not a drop-in for this game's Streamline 1.x hook, and public Frame Warp integration is still experimental and RTX-only. Display-vehicle swaps (DirectComposition, Magnification) add complexity without a demonstrated benefit over the current layered flip window.

**Technical summary.**

- `measured()` scales old calibration history by a new FOV ratio, while the look-hook path scales by a zoom ratio; a scope change can therefore mix two different sensitivity models and then apply a -6 trust penalty to the first mismatching sample.
- The verdict tolerance is based only on `per_count` and `told`, not on observed angular noise, mouse-report age, or FOV stability. At 55-60 fps game rate, a one-frame camera/mouse time offset is a large fraction of a frame and can fail the current `1.5*|per_count| + 0.1*|told|` test.
- Streamline 2.x exposes Reflex camera and predicted-camera data, but the current game path is Streamline 1.x. Public Streamline 2.12-2.14 headers/docs do not include a public Frame Warp header or guide; the public sample marks Latewarp experimental, mutually exclusive with DLSS Frame Generation, and separate from the public SDK.
- The layer already uses a topmost, layered, click-through, no-redirection-bitmap window with flip-discard and `ALLOW_TEARING` when available. Waitable-swapchain pacing is the only low-risk display experiment worth trying before more invasive changes.

## What the code does now

| Area | Current behaviour | Where |
|---|---|---|
| Calibration state | Per-axis `Axis` state and trust constants `TRUST_MOST=24`, `TRUST_ON=12`, `TRUST_CUT=6`. | `src/framewarp.cpp:1138`, `:1156-1157` |
| Verdict and trust | `measured()` computes the verdict, scales history when FOV changes, and applies +1 on a hit and -6 on a miss. | `src/framewarp.cpp:1190` |
| Look-hook scaling | The camera thread sets `per_count` from the look rate and a zoom ratio, and sets trust directly when its conditions hold. | `src/framewarp.cpp:2960-3130`, especially `:3010-3011` |
| Calibration feed | The SL1 constants path calls `measured()` with mouse sums and the current frame FOV. | `src/framewarp.cpp:3956-3957` |
| Extra layer window | Topmost layered click-through window with `WS_EX_NOREDIRECTIONBITMAP`; only `R8G8B8A8_UNORM` and `R10G10B10A2_UNORM` are accepted. | `src/framewarp.cpp:8400-8625` |
| Extra layer swapchain | Flip-discard, three buffers, `DXGI_SCALING_STRETCH`, `ALPHA_MODE_IGNORE`, `ALLOW_TEARING` when supported; no waitable flag and no colour-space call. | `src/framewarp.cpp:8535-8635` |
| Pacing | `refresh_slots()` reads `DwmGetCompositionTimingInfo(nullptr, ...)` and QPC vblank values; `over_thread` waits on its fence, presents, then sleeps to the next slot; identical pictures are skipped. | `src/framewarp.cpp:8780-9095` |
| Extra queue | The layer's own direct queue is `D3D12_COMMAND_QUEUE_PRIORITY_HIGH`. | `src/framewarp.cpp:8100` |
| Frame statistics | Game swapchain statistics are used only when `GetFrameStatistics` succeeds and `PresentRefreshCount == SyncRefreshCount`. | `src/framewarp.cpp:12455` |
| Pure-turn path | `pure_turn()` was added on 28 Dec; it is not yet proven in game. | Existing research note and repository history |

## 1. Calibration

### 1.1 What is verified

- `measured()` compares a new sample with a window of recent samples, requires at least 8 samples, and treats the window as settled only when at least 60% of samples are within 15% of the median (`src/framewarp.cpp:1190`).
- The quick verdict is `off <= 1.5*|per_count| + 0.1*|told|`. A sample inside that band, or inside it plus `SWAY`, is treated as open/zero verdict; only after `said_count >= 8` does a least-squares fit reject a result when `|fit-1| > max(0.15, 3.5*unsure)` (`src/framewarp.cpp:1190`).
- A hit raises trust by 1; a miss lowers it by 6. Trust below `TRUST_ON=12` makes the hand-over and per-frame paths stop using the axis (`src/framewarp.cpp:1157`, `:3966`, `:9870-9930`).
- When FOV changes and the ratio is between 0.25 and 4, `measured()` multiplies the window, `did[]`, `per_count`, and `axis.fov` by the new/old FOV ratio. The SL1 feed only calls `measured()` for consecutive frames with the same FOV, so the first stable new-FOV sample is the point where the old window is rescaled and then judged against that sample (`src/framewarp.cpp:1190`, `:3915-4000`).
- The look-hook path has a separate scaling rule: `per_count = rate * (zoom_at / zoom)` when zoom is present, and sets trust to `TRUST_MOST` when its conditions hold (`src/framewarp.cpp:3009-3011`). That is a zoom ratio, not the FOV ratio used by `measured()`.
- The SL1 feed can hand over a zero `per_count` once trust falls below `TRUST_ON` (`src/framewarp.cpp:3966`). This is the mechanism by which a calibration verdict turns into a lost Draw Ahead hand-over.

### 1.2 What this implies (inferred, not yet isolated in a test)

- **Scope switches hit the worst possible moment.** The old FOV window is rescaled to the new scope FOV, then a single sample is judged against it. If the scope's degrees per count do not exactly follow the FOV ratio, the rescaled history is internally inconsistent. The session observation of scoped degrees per count around 0.0523 versus an expected 0.0565 is the kind of mismatch that matters here. After that, one miss costs 6 trust, so two misses drop a healthy trust of 12 to 0.
- **Two scaling models can disagree.** A scope change can update Draw Ahead through the zoom-ratio path while `measured()` uses the FOV-ratio path. Even without a verdict failure, the two paths can produce different `per_count` values for the same state.
- **The tolerance does not model time.** The mouse sum used by `sl1_set_constants` and the camera frame are not timestamp-aligned. At 30 game fps the camera frame may be separated from the newest mouse report by a noticeable fraction of a 33 ms frame; the current tolerance has no term for that age. A large mouse movement makes any timing offset look like a calibration error. This is the leading explanation for the 15-50% verdict failure seen around 55-60 fps game rate; the exact rate has not been reproduced under instrumentation.
- **Small movements are noisy.** A small count total makes angular rounding and frame timing a larger fraction of the prediction. The current tolerance is proportional only to `per_count` and `told`, so it does not shrink or widen with an estimate of observed residual noise.

### 1.3 Recommendations

| Priority | Change | Why it helps | Evidence status |
|---|---|---|---|
| Do first | **Add a FOV-settling guard.** On a meaningful FOV change, do not score misses; keep the verdict open and mark the axis as settling until the new FOV has been stable for a small number of samples. | Prevents scope switches from draining trust through a -6 miss while the old window is being rescaled. | Inferred from code; needs A/B logging. |
| Do first | **Use an epoch or hard reset for calibration history on FOV change.** Keep a stable base-FOV model and derive scope sensitivity explicitly, or reset the window and require new samples. Do not rescale `did[]` and old samples as if they were measured at the new FOV. | Removes contaminated history and makes the two scaling paths comparable. | Inferred from code. |
| Do first | **Make trust penalties conditional.** Do not apply the -6 miss when FOV changed, when the sample count is tiny, or when the sample is the first after settling. Consider requiring two consecutive bad samples before cutting trust during unstable periods. | Cuts false collapses without lowering the bar for a sustained real mismatch. | Inferred; constants need tuning. |
| Do first | **Add sample diagnostics.** Log FOV, FOV ratio, zoom ratio, mouse counts, angle and predicted angle, residual, window median, `fit-1`, `unsure`, trust, and time since the last mouse report. | Gives a direct measurement of whether misses cluster at FOV edges or at time offsets. No player-visible risk. | Diagnostic; needs in-game run. |
| Worth trying | **Estimate and remove mouse-to-camera lag.** Keep timestamps for raw mouse counts and interpolate cumulative counts to the camera sample time, or fit `angle = a*counts(t-lag)+b` over a short rolling window and report the fitted lag. | Directly addresses the high-game-rate verdict failures that remain after the FOV guard. | Inferred; requires proof that the observed failure rate drops. |
| Worth trying | **Use a robust residual tolerance.** Derive the open band from recent residuals (for example a median/MAD or trimmed fit), with a fixed angular floor and a count-proportional floor. Ignore very small counts when updating the fit. | Reduces both false rejections from a single outlier and false acceptance from a lucky few samples. | Inferred; must be tuned against real logs. |
| Worth trying | **Keep trust per FOV regime.** Carry a "pending" state for a different scope FOV rather than immediately reusing the old trust. | Lets the add-on learn a scope independently without discarding base-FOV trust. | Inferred; more state, later than the guards above. |
| Not recommended now | **Changing the -6 penalty or trust thresholds globally without logs.** | Without the per-sample causes, lower penalties hide real miscalibration and higher penalties worsen the collapse. | Not supported by current evidence. |

**Acceptance measure for calibration work:** on the same game route and scope switches, the share of verdict misses should fall without an increase in wrong Draw Ahead hand-overs; trust should recover within a bounded number of stable samples; and scope-on time with `per_count == 0` should drop. Those metrics are more meaningful than changing the number of displayed pictures.

## 2. Streamline 2.x, camera prediction, Frame Warp, and DLSS-G

### 2.1 What is verified

| Claim | Evidence |
|---|---|
| Local Streamline 2.12.0 exposes `ReflexCameraData` (current and previous world/view matrices), `ReflexPredictedCameraData`, `slReflexSetCameraData()`, and `slReflexGetPredictedCameraData()`. | `deps/Streamline/include/sl_reflex.h` at local HEAD; same API names are present in public main at `https://raw.githubusercontent.com/NVIDIA-RTX/Streamline/main/include/sl_reflex.h`. |
| The public Reflex programming guide retrieved from main does not describe a camera-data workflow; its supported-configuration table is limited to VRR, frame generation, and Reflex latency results. | `https://raw.githubusercontent.com/NVIDIA-RTX/Streamline/main/docs/ProgrammingGuideReflex.md` (section 9.0 in the retrieved file). |
| The latest public Streamline release is 2.14.16 (16 Oct 2026). The 2.14.0 changelog entries reviewed mention DLSS neural rendering, Dynamic MFG VSync, Vulkan Reflex, arm64, and a DLSS-G waitable-swapchain fix, but no Frame Warp or Latewarp entry in the inspected top entries. | `https://github.com/NVIDIA-RTX/Streamline/releases/tag/v2.14.16`; `https://raw.githubusercontent.com/NVIDIA-RTX/Streamline/main/changelog.txt`. |
| Public Streamline main did not serve `include/sl_latewarp.h` or `docs/ProgrammingGuideLatewarp.md` at the URLs checked (HTTP 404). The public sample still carries `STREAMLINE_FEATURE_LATEWARP`, `#include <sl_latewarp.h>`, and experimental Latewarp option/evaluation hooks. | `https://raw.githubusercontent.com/NVIDIA-RTX/Streamline_Sample/main/src/NVWrapper.h`; checked raw Streamline paths. |
| The public sample README says `STREAMLINE_FEATURE_LATEWARP` and `STREAMLINE_FEATURE_DLSS_FG` are mutually exclusive, and that its `USE_SL=0` path is only for an NGX-only Frame Warp (Latewarp) integration. | `https://github.com/NVIDIA-RTX/Streamline_Sample/blob/main/README.md`. |
| NVIDIA's public Reflex 2 pages position Frame Warp on GeForce RTX GPUs, as a camera-rotation latency feature, and state that it is not compatible with DLSS Frame Generation; DLSS Frame Generation is limited to RTX 40/50 series. | `https://www.nvidia.com/en-us/geforce/news/reflex-2-frame-warp-available-now-in-the-finals/`; `https://forums.developer.nvidia.com/t/dlss-4-faq/321939`; earlier research notes in this repository. |
| Bright Memory: Infinite is handled here through the Streamline 1.x hook, not as a native Streamline 2.x game. | `src/sl1hook.*` and `docs/research/streamline-framewarp-research.md`. |

### 2.2 What this means for FrameWarp

- **For the current game, Streamline 2.x camera data is not a usable shortcut.** The game ships a Streamline 1.x interposer. The add-on cannot assume that `slReflexSetCameraData()` or `slReflexGetPredictedCameraData()` is exported by that interposer, or that an SL2-style camera struct would be accepted through it. This needs an export check and a version probe before any code depends on it; it is not established by the current notes.
- **Do not chase SDK 2.14.16 for this fork yet.** The local 2.12.0 and public main headers have the same Reflex camera API names, and the public SDK still lacks a Frame Warp integration guide or plugin header. Updating the SDK would not by itself give the current game camera prediction or Frame Warp.
- **For a future Streamline 2.x game, prediction is worth designing for.** If a game initialises SL2 and calls the camera-data path, `slReflexSetCameraData()` plus `slReflexGetPredictedCameraData()` could replace the hand-rolled `told` Draw Ahead lead, because the game and NVIDIA runtime would share the camera history. That should be a feature-gated second path, not a rewrite of the current SL1/software path.
- **Keep Frame Warp and DLSS-G mutually exclusive.** The public sample explicitly marks the two feature flags mutually exclusive. There is no reason to enable both in any future integration.
- **Pascal remains outside the RTX Frame Warp path.** The GTX 1050 Ti should stay on software warp and the extra layer. Public Reflex 2 material does not list Pascal as a supported Frame Warp target.

**Small experiment:** add a read-only probe that records whether the loaded game interposer exports the Reflex camera APIs and which module/version supplied them. That costs little and settles whether SL2 integration is even testable in this game.

## 3. Display, pacing, and overlay vehicle

### 3.1 What is verified

- **Current window and swapchain.** The extra layer creates a `WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP` window, accepts only `R8G8B8A8_UNORM` and `R10G10B10A2_UNORM`, and creates a flip-discard swapchain with three buffers using `CreateSwapChainForHwnd` on its own direct queue (`src/framewarp.cpp:8400-8625`, `:8100`).
- **Present mode.** It calls `Present(0, screen.tearing ? DXGI_PRESENT_ALLOW_TEARING : 0)` and uses `DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING` when the factory reports support (`src/framewarp.cpp:8535-8805`). Microsoft requires the swapchain `ALLOW_TEARING` flag, sync interval 0, and windowed or borderless presentation for `DXGI_PRESENT_ALLOW_TEARING`; it is also required for variable refresh rate (`https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/dxgi-present`, `https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/variable-refresh-rate-displays`).
- **Pacing is DWM-timing-based prediction.** `refresh_slots()` calls `DwmGetCompositionTimingInfo(nullptr, &info)` and reads `qpcRefreshPeriod` and `qpcVBlank`; Microsoft says that since Windows 8.1 the `hwnd` parameter must be `NULL`, otherwise the call returns `E_INVALIDARG` (`https://learn.microsoft.com/en-us/windows/win32/api/dwmapi/nf-dwmapi-dwmgetcompositiontiminginfo`). `DWM_TIMING_INFO` describes refresh period and vblank timing (`https://learn.microsoft.com/en-us/windows/win32/api/dwmapi/ns-dwmapi-dwm_timing_info`).
- **Pacing is not a fixed timer.** The loop re-reads DWM timing and extrapolates from `qpcVBlank`, rounds intervals to whole refresh periods, waits with a high-resolution waitable timer, and spins briefly near the deadline before `Present` (`src/framewarp.cpp:8780-9095`). It is therefore a DWM-informed phase predictor, not a one-time calibration.
- **Identical pictures are skipped.** `over_thread` does not present a fresh copy when the aim has not changed (`src/framewarp.cpp:8642-9095`). At 30 game fps, only every other refresh has a new game picture; skips of unchanged aim are expected. A display rate of 55-60 pictures/s is consistent with a 60/s ceiling and variable identical-aim skips, not necessarily a missed schedule.
- **Frame statistics have limits.** `IDXGISwapChain::GetFrameStatistics` is for flip-model or full-screen use, and Microsoft warns that statistics are unreliable in several multi-monitor scenarios and when other full-screen apps run (`https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-idxgiswapchain-getframestatistics`). Flip-model statistics report `PresentRefreshCount`, `SyncRefreshCount`, and `SyncQPCTime` (`https://learn.microsoft.com/en-us/windows/win32/api/dxgi/ns-dxgi-dxgi_frame_statistics`). The add-on already gates on `PresentRefreshCount == SyncRefreshCount`, which is the sensible conservative use.
- **DWM timing is discouraged as a primary scheduling API.** Microsoft's queued-present deprecation guidance recommends DXGI flip-model presentation and present statistics instead of `DwmGetCompositionTimingInfo`; the old DWM present-parameter setters are not implemented (`https://learn.microsoft.com/en-us/windows/win32/w8cookbook/queued-present-model-is-being-deprecated`). This does not make the current use invalid, but it argues against building finer control on it.
- **Waitable swapchains.** `DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT` (value 64) lets the app wait on `GetFrameLatencyWaitableObject()` before rendering; the default maximum latency is 1, and `SetMaximumFrameLatency()` is valid only when the flag was set (`https://learn.microsoft.com/en-us/windows/win32/api/dxgi/ne-dxgi-dxgi_swap_chain_flag`, `https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_3/nf-dxgi1_3-idxgiswapchain2-setmaximumframelatency`). Microsoft's guidance is to wait before rendering each frame, including the first (`https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_3/nf-dxgi1_3-idxgiswapchain2-getframelatencywaitableobject`).
- **D3D12 presentation.** D3D12 swapchains support only flip presentation; Microsoft recommends `ALLOW_TEARING` with `Present(0, DXGI_PRESENT_ALLOW_TEARING)` for the lowest latency because it bypasses compositor vsync, and the back buffer must be in `D3D12_RESOURCE_STATE_PRESENT` (`https://learn.microsoft.com/en-us/windows/win32/direct3d12/swap-chains`). The add-on already follows the tearing part.
- **Queue priority.** The layer queue is already `D3D12_COMMAND_QUEUE_PRIORITY_HIGH` (100). `GLOBAL_REALTIME` (10000) requires sufficient privilege and hardware preemption and can fail to create (`https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ne-d3d12-d3d12_command_queue_priority`).

### 3.2 Recommendations

| Priority | Change or experiment | Rationale | Risk / proof needed |
|---|---|---|---|
| Do first | **Separate "skipped because identical aim" from "late or missed slot" in diagnostics.** Count fresh presents, identical-aim skips, late wake-ups, and queue waits separately. | Stops 55-60/s from being read as failure. The logs already distinguish `same` from late hand-overs. | Low risk; needs in-game log run. |
| Do first | **Keep `ALLOW_TEARING` with `Present(0, ...)` and keep the flip-discard swapchain.** | Lowest-latency documented path for a layered, windowed presenter on D3D12, and the workable path for VRR displays. | Already implemented; no change unless testing shows trouble. |
| Worth trying | **Trial a frame-latency waitable object on the layer swapchain.** Add the flag, wait on `GetFrameLatencyWaitableObject()` before `over_draw`, and leave maximum latency at 1. Keep the existing fence wait and resource gating. | Gives DXGI back-pressure when the compositor or display queue falls behind, instead of accumulating presented frames or spinning on the fence. This targets occasional late hand-overs and queue backlog, not the game's frame rate. | Moderate-low risk. Must verify on the GTX 1050 Ti that the layer still presents smoothly, that `ResizeBuffers` paths keep the flag, and that the wait does not delay fresh pictures. |
| Worth trying | **Add an optional `IDXGIOutput` sanity check or resync.** Use the window's output refresh description to detect a refresh-rate mismatch or an unexpected monitor change, and log it. Do not make `WaitForVBlank` the main clock: it blocks until the next vblank but returns no timestamp, so it cannot replace a phase timer. | Catches wrong-slot pacing after monitor changes or mixed-refresh setups. | Low risk; only useful with logging. |
| Worth trying | **Log DWM timing and present statistics side by side.** Record `qpcRefreshPeriod`, chosen interval, actual present intervals, and `GetFrameStatistics` when available. | Establishes whether DWM prediction is drifting, especially on mixed-refresh or multi-monitor setups. | Low risk. |
| Not recommended now | **DirectComposition as the overlay vehicle.** Composition swapchains support only flip-sequential presentation and bind through a visual in the calling process's target tree; moving the current layered window onto that tree adds visual/content management without a demonstrated latency or z-order win over the existing topmost layered flip window. | Extra moving parts; `WS_EX_NOREDIRECTIONBITMAP` already removes the redirection surface. | Only reconsider if transparency, animation, or child-window composition is needed. Sources: `https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_2/nf-dxgi1_2-idxgifactory2-createswapchainforcomposition`, `https://learn.microsoft.com/en-us/windows/win32/api/dcomp/nf-dcomp-idcompositiondevice-createtargetforhwnd`. |
| Not recommended now | **Magnification API or a capture-and-reinject overlay.** The Magnification API magnifies existing screen content; it is not a way to present the add-on's warped GPU frame directly. | Would introduce capture semantics and extra latency. Source: `https://learn.microsoft.com/en-us/windows/win32/winauto/magapi/magapi-intro`. | Not a fit for this project. |
| Not recommended | **Raise the queue to `GLOBAL_REALTIME` or rely on the high-resolution timer alone for display sync.** | Creation can fail and the timer still does not know when the display consumes a frame. The current HIGH queue, fence, timer, and slot pacing are already the sensible combination. | No expected gain. |

**Multi-monitor and VRR caveats to test:** the window may move between outputs with different refresh rates; DWM timing is not a per-window contract since Windows 8.1, and DXGI frame statistics can be unreliable in multi-monitor or other-fullscreen scenarios. Log the current output and its refresh description alongside the selected 60 Hz slot period, and verify that moving the window or toggling fullscreen does not leave the layer on a stale slot. VRR should continue to work only while `ALLOW_TEARING` is set and `Present(0, ALLOW_TEARING)` is used.

## 4. GPU cost on the GTX 1050 Ti

### 4.1 What is verified

- The layer has its own direct command queue, allocator, command list, and fence (`src/framewarp.cpp:8080-8135`).
- The pure-turn path can skip depth usage on a turn about the picture's own camera and can send a depthless turn to the shader warp; this was added on 28 Dec but has not yet been observed in game (existing research note; current `pure_turn()` in `src/framewarp.cpp`).
- The earlier GPU figure in the session notes is 0.7-2.4 ms per picture for the warp card. At about 60 pictures/s that is roughly 42-144 ms of GPU work per second, before allowing for copies and presentation. This is a session observation, not a fresh benchmark.

### 4.2 Recommendations

| Priority | Change or experiment | Rationale |
|---|---|---|
| Do first | **Measure the pure-turn path before optimising shaders further.** Compare GPU time and frame pacing with the previous full warp on the same scene and mouse motion. | The implemented pure-turn shortcut may already capture most of the available saving; further shader changes should be judged against it. |
| Worth trying later | **Instrument pass-level cost.** Separate depth preparation, warp shader, output copy, and presentation in timestamps or GPU markers where the D3D12 debug/ETW tooling allows it, on this Pascal card. | Tells whether the remaining cost is the warp itself or the extra copy into the layered back buffer. |
| Worth trying later | **Look for a one-copy presentation path.** If the warp shader can write directly to the swapchain back buffer for the layer, the separate intermediate-to-back-buffer copy may be removable. | Copy volume at 1080p RGBA8 is about 8.3 MB per picture, or around 0.5 GB/s at 60/s; removing it matters more on Pascal than on newer cards. Feasibility depends on UAV support for the swapchain format and on the existing RTV/UAV state transitions, so it needs proof before any rewrite. |
| Not recommended now | **Lower warp quality, half-resolution warping, or skipping the OSD/present for some slots.** | On a 30 fps game with 60 Hz output, the extra layer is already at about 60 pictures/s and skips unchanged aim. A visible quality regression is a poor trade for a cost that is not yet isolated. |

Keep the existing fence set/wait discipline: the layer waits for its own queue before reusing shared resources, and the fence is also used to bound the wait when the queue is behind. A waitable swapchain adds back-pressure, but it does not replace that resource fence.

## 5. Compatibility and portability

| Topic | Current state | Recommendation | Evidence / status |
|---|---|---|---|
| BGRA back buffers | Layer accepts only `R8G8B8A8_UNORM` and `R10G10B10A2_UNORM` (`src/framewarp.cpp:8400-8625`). | Cheap compatibility win: add `B8G8R8A8_UNORM` to both the screen swapchain and the warp bridge where the bridge's copy/warp format families allow it. Flip-model swapchains support BGRA formats, and BGRA scan-out has been supported since Windows 7. | Verified DXGI support: `https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/for-best-performance--use-dxgi-flip-model`, `https://learn.microsoft.com/en-us/windows-hardware/drivers/display/bgra-scan-out-support`. Needs in-game test with a BGRA game. |
| HDR and colour space | The layer never calls `IDXGISwapChain3::SetColorSpace1` and does not accept FP16 formats. | If an HDR game or display is in scope, propagate the game's colour space to the layer and consider `R16G16B16A16_FLOAT`. For 10-bit HDR10 with `R10G10B10A2_UNORM`, Microsoft requires `DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020`; otherwise RGB10 is treated as sRGB-like. | Primary: `https://learn.microsoft.com/en-us/windows/win32/direct3darticles/high-dynamic-range`, `https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_4/nf-dxgi1_4-idxgiswapchain3-setcolorspace1`. Bright Memory's actual HDR state is unverified. |
| VRR | `ALLOW_TEARING` is requested when supported and used in `Present(0, ...)`. | Keep it; do not add a mode that uses sync interval 1 in windowed mode without rechecking latency. Any resize path must preserve the tearing flag. | Primary: `https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/variable-refresh-rate-displays`, `https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/dxgi-present`. |
| Multiple monitors / refresh changes | Pacing uses desktop DWM timing and a 1-100 ms accepted period. | Add output logging and a mismatch warning; test moving the overlay across a 60 Hz and a non-60 Hz monitor. Do not assume one timing source is right for every output. | DWM and DXGI caveats cited in section 3; actual mixed-monitor behaviour needs in-game proof. |
| Topmost overlay z-order | Current own-window topmost layered approach is process-local and click-through. | Keep it. DirectComposition target creation expects the calling process's own window, so it is not a simple way to attach to another process's game window. | Primary: `https://learn.microsoft.com/en-us/windows/win32/api/dcomp/nf-dcomp-idcompositiondevice-createtargetforhwnd`. |
| Window compatibility | `WS_EX_NOREDIRECTIONBITMAP` is used with a layered topmost window and `DXGI_ALPHA_MODE_IGNORE`. | Keep unless the layer needs per-pixel alpha. This flag creates a window without a redirection surface, which is the right fit for a flip-model overlay. | Primary background: `https://learn.microsoft.com/en-us/archive/msdn-magazine/2014/june/windows-with-c-high-performance-window-layering-using-the-windows-composition-engine`. |
| Shader/profile rebuilds | The HUD rebuild path is separate from the layer swapchain. | No change recommended here; calibration and pacing are higher-value work. | Current code inspected in prior research; not re-tested in game. |

## 6. Prioritised work list

### Do first (cheap wins)

1. **FOV-settling guard and calibration epochs.** Stop scoring misses while a new FOV is settling; reset or re-base calibration history instead of rescaling old samples.
2. **Conditional trust penalties.** Do not apply the -6 miss at an FOV boundary, on the first settled sample, or on very small counts; require a sustained mismatch for trust cuts.
3. **Per-sample calibration diagnostics.** One compact log line per sample is the cheapest way to confirm the FOV and time-offset hypotheses and to evaluate every later change.
4. **Split layer counters.** Report fresh presents, identical-aim skips, late slot wake-ups, and fence waits separately so 55-60/s is interpreted correctly.
5. **Probe Streamline camera exports.** Read-only check for `slReflexSetCameraData` and `slReflexGetPredictedCameraData` in the game's interposer before planning any SL2 integration.
6. **BGRA format support in the layer path**, if it can be added without disturbing the existing RGBA/RGB10 paths.

### Worth trying later

1. **Waitable frame-latency swapchain** on the layer with maximum latency 1 and the wait placed before `over_draw`.
2. **Mouse-to-camera time alignment** for calibration, using timestamps or a fitted lag.
3. **Robust residual tolerance and trimmed/weighted fit** for `measured()`.
4. **Per-FOV-regime trust** and scope-specific sensitivity models.
5. **Output-refresh/multi-monitor logging and colour-space propagation.**
6. **SL2 camera prediction** as a feature-gated second path for future Streamline 2.x games.
7. **Pass-level GPU timing and a possible one-copy presentation path**, after pure-turn is measured in game.

### Not recommended or risky

1. **Replacing the layer with DirectComposition or the Magnification API** without a concrete transparency/animation requirement.
2. **Raising the extra queue to `GLOBAL_REALTIME`**, or replacing the slot timer with `WaitForVBlank()`.
3. **Enabling Frame Warp/Latewarp and DLSS Frame Generation together**, or planning Frame Warp for Pascal.
4. **Assuming Streamline 2.14.16 gives this game Frame Warp or camera prediction** without a compatible interposer and game integration.
5. **Global tuning of trust constants without sample logs**, or lowering warp quality before isolating the remaining GPU cost.
6. **Treating the 55-60 pictures/s display rate as a bug by itself.** Identical-aim slot skipping and the 60/s ceiling are the current intended pacing behaviour.

## 7. Evidence quality

| Status | Items |
|---|---|
| **Verified in code or primary documentation** | Current calibration formulas and constants in `measured()`; FOV-ratio scaling versus zoom-ratio scaling; `pure_turn()` being new and unproven; layer formats, window flags, swapchain flags, DWM timing use, timer/fence pacing, HIGH queue; Streamline 2.12/current header camera APIs; public sample Latewarp experimental flag and mutual exclusion with DLSS-G; latest public SDK release 2.14.16; Microsoft DXGI flip-model, tearing, waitable-object, colour-space, DWM timing, composition, and Magnification documentation cited above. |
| **Inferred from code and session observations** | FOV switching as the main trust-collapse cause; mouse/camera sample offset as the main 55-60 fps verdict-failure cause; the look-hook and `measured()` scaling paths disagreeing in practice; a settling guard or robust tolerance reducing false misses; a waitable swapchain reducing queue backlog; a direct-to-back-buffer path saving meaningful time on the GTX 1050 Ti. |
| **Needs in-game proof** | Actual effect of any calibration change on verdict failure rate and hand-over quality; whether the game's interposer exports SL2 camera APIs; whether pure-turn removes enough GPU work; whether a waitable swapchain improves late hand-overs without adding presentation latency; BGRA game compatibility; Bright Memory's HDR state and colour-space needs; multi-monitor and VRR behaviour on this machine; the exact pass-level GPU cost breakdown. |
| **Not independently verified here** | Third-party reverse-engineering descriptions of `sl.latewarp.dll` internals and plugin callback order are secondary and were not used as authority. Public Frame Warp integration details beyond the NVIDIA newsroom/Reflex pages and the public Streamline sample were not available in the examined SDK release. No build or game run was performed for this note. |

## 8. Open questions for the next in-game run

1. Do verdict misses cluster within a few samples of a scope FOV change, or do they also happen at steady FOV?
2. What is the mouse-report age distribution at camera sample time, and does adding a fitted lag reduce the miss rate?
3. Does the look-hook zoom-ratio `per_count` agree with `measured()`'s FOV-ratio `per_count` at base and scoped FOV?
4. Does pure-turn reduce the 0.7-2.4 ms warp card time, and by how much?
5. Do late hand-overs coincide with fence waits, skipped slots, or DWM phase drift?
6. Does a waitable object at latency 1 change present timing, skipped-slot count, or input-to-display feel?
7. Does the game interposer export the SL2 camera APIs, and does Bright Memory expose an HDR swapchain?

## Sources

### Primary NVIDIA sources

- Streamline latest release: `https://github.com/NVIDIA-RTX/Streamline/releases/tag/v2.14.16`
- Streamline release list: `https://github.com/NVIDIA-RTX/Streamline/releases`
- Streamline main Reflex header: `https://raw.githubusercontent.com/NVIDIA-RTX/Streamline/main/include/sl_reflex.h`
- Streamline main changelog: `https://raw.githubusercontent.com/NVIDIA-RTX/Streamline/main/changelog.txt`
- Streamline main Reflex guide: `https://raw.githubusercontent.com/NVIDIA-RTX/Streamline/main/docs/ProgrammingGuideReflex.md`
- Streamline Sample README: `https://github.com/NVIDIA-RTX/Streamline_Sample/blob/main/README.md`
- Streamline Sample experimental wrapper: `https://raw.githubusercontent.com/NVIDIA-RTX/Streamline_Sample/main/src/NVWrapper.h`
- Reflex 2 Frame Warp availability: `https://www.nvidia.com/en-us/geforce/news/reflex-2-frame-warp-available-now-in-the-finals/`
- Reflex 2 technical overview: `https://www.nvidia.com/en-us/geforce/news/reflex-2-the-finals-pc-latency-optimization-guide/`
- Reflex product page: `https://www.nvidia.com/en-us/geforce/technologies/reflex/`
- DLSS 4 FAQ (Frame Generation GPU support): `https://forums.developer.nvidia.com/t/dlss-4-faq/321939`
- NGX programming guide: `https://docs.nvidia.com/ngx/latest/programming-guide/index.html`
- Reflex developer page: `https://developer.nvidia.com/performance-rendering-tools/reflex`

### Primary Microsoft sources

- DXGI flip model: `https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/dxgi-flip-model`
- Best performance with flip model: `https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/for-best-performance--use-dxgi-flip-model`
- `DXGI_PRESENT` constants: `https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/dxgi-present`
- Variable refresh rate displays: `https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/variable-refresh-rate-displays`
- D3D12 swap chains: `https://learn.microsoft.com/en-us/windows/win32/direct3d12/swap-chains`
- `D3D12_COMMAND_QUEUE_PRIORITY`: `https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ne-d3d12-d3d12_command_queue_priority`
- Swapchain flag enumeration: `https://learn.microsoft.com/en-us/windows/win32/api/dxgi/ne-dxgi-dxgi_swap_chain_flag`
- `GetFrameLatencyWaitableObject`: `https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_3/nf-dxgi1_3-idxgiswapchain2-getframelatencywaitableobject`
- `SetMaximumFrameLatency`: `https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_3/nf-dxgi1_3-idxgiswapchain2-setmaximumframelatency`
- Reduce latency with DXGI 1.3 swap chains: `https://learn.microsoft.com/en-us/windows/uwp/gaming/reduce-latency-with-dxgi-1-3-swap-chains`
- `GetFrameStatistics`: `https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-idxgiswapchain-getframestatistics`
- `DXGI_FRAME_STATISTICS`: `https://learn.microsoft.com/en-us/windows/win32/api/dxgi/ns-dxgi-dxgi_frame_statistics`
- `DwmGetCompositionTimingInfo`: `https://learn.microsoft.com/en-us/windows/win32/api/dwmapi/nf-dwmapi-dwmgetcompositiontiminginfo`
- `DWM_TIMING_INFO`: `https://learn.microsoft.com/en-us/windows/win32/api/dwmapi/ns-dwmapi-dwm_timing_info`
- Queued present model deprecation: `https://learn.microsoft.com/en-us/windows/win32/w8cookbook/queued-present-model-is-being-deprecated`
- `IDXGIOutput::WaitForVBlank`: `https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-idxgioutput-waitforvblank`
- `CreateSwapChainForComposition`: `https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_2/nf-dxgi1_2-idxgifactory2-createswapchainforcomposition`
- `IDCompositionDevice::CreateTargetForHwnd`: `https://learn.microsoft.com/en-us/windows/win32/api/dcomp/nf-dcomp-idcompositiondevice-createtargetforhwnd`
- High dynamic range and colour space: `https://learn.microsoft.com/en-us/windows/win32/direct3darticles/high-dynamic-range`
- `IDXGISwapChain3::SetColorSpace1`: `https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_4/nf-dxgi1_4-idxgiswapchain3-setcolorspace1`
- BGRA scan-out support: `https://learn.microsoft.com/en-us/windows-hardware/drivers/display/bgra-scan-out-support`
- Window layering using the composition engine: `https://learn.microsoft.com/en-us/archive/msdn-magazine/2014/june/windows-with-c-high-performance-window-layering-using-the-windows-composition-engine`
- Magnification API overview: `https://learn.microsoft.com/en-us/windows/win32/winauto/magapi/magapi-intro`
- Composition swapchain examples: `https://learn.microsoft.com/en-us/windows/win32/comp_swapchain/comp-swapchain-examples`
- `CreateWaitableTimerExW`: `https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-createwaitabletimerexw`

### Repository-local evidence

- `src/framewarp.cpp` (current working tree).
- `src/sl1hook.*` for Streamline 1.x export hooking.
- `deps/Streamline/include/sl_reflex.h`, `include/sl_core_types.h`, `changelog.txt` at local HEAD (Streamline SDK 2.12.0).
- `docs/research/streamline-framewarp-research.md` for prior session measurements and GPU cost notes.
- `docs/research/reflex2-latewarp-1050ti-research.md` for Pascal/RTX Frame Warp limits.
- `docs/research/mouse-look-smoothness-report.md` for extra-frame and pacing history.
- `docs/research/reflex2-amd-optiscaler-research.md` for rotation-only and fence-gated design comparisons.
- `docs/advanced.md` and `README.md` for current user-facing ExtraFps and layer limitations.
