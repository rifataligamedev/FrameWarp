# Frame Warp on Streamline 1.x — where the time goes, and what could be cheaper

*Bright Memory: Infinite on a GTX 1050 Ti (4 GB) · 1080p · 60 Hz · Frame Warp add-on (build 7 logged; build 8 on disk) · 27 Dec 2026*

*Research note only — nothing in the add-on was changed and the game was not run for this note. Evidence is the add-on source, the local Streamline 2.12.0 SDK, the session 10 game log, and NVIDIA's public documentation.*

*Update (28 Dec 2026). The note below describes the add-on as it stood on 27 Dec 2026. Since then:*

- *§3.1 has been implemented. `pure_turn()` (`src/framewarp.cpp`) enables `rotationOnly` for Streamline 1.x frames when the target camera stays where the picture's camera stands (a mouse-aimed turn about the picture's own camera, or a next camera whose place is known and the same within 0.1 mm), and not while the view is frozen or zoomed out. The depth is then not copied, `ShaderWarp::evaluate` accepts a null depth texture on that path, and `Latewarp::evaluate` sends a depthless pure turn to the shader warp even when NVIDIA's runtime is available. Not yet seen in game.*
- *The depth loop's first guess changed: it now starts from the depth at the pixel's own screen position (read off the rendered depth as the target camera sees it) instead of a fixed `z = 0.5`, which for a moved camera was 0.2 in front of the camera and fell outside the rendered picture for almost every pixel of a large step. `tests/shaderwarp_math_check.py` mirrors the new loop, and `tests/cal_tests.h` (`test_shader_warp_translation`) runs a moved camera through the WARP device and checks the result against the plane's geometry. Offline only.*
- *`src/sl1hook.cpp`: a hook that cannot be placed (or a failed transaction) no longer ends the attempt; the hooks that are on stay on and the missing essential ones (`slSetConstants`, `slSetTag`, `slEvaluateFeature`) are tried again about once a second until they are all in place. Until then `sl1_process()` is false and the game is treated as one without Streamline. Also offline only.*
- *A swap chain in a BGRA format (`B8G8R8A8_UNORM` / `_SRGB`) is now warped too: two bridge passes carry the buffer's texels into and out of the add-on's RGBA pictures (`back_to_colour` / `colour_to_back` / `put_on_back` in `src/framewarp.cpp`), with the views made as plain UNORM so an sRGB buffer's stored values pass through unchanged. Verified on WARP only (`test_bgra_back_buffer` in `tests/cal_tests.h`: both formats, both directions, texel-exact); not yet seen in a real game.*

---

## Verdict

**Plain language.** The software warp does its job and is worth its cost. In session 10 it turned every steady-play frame to the newest mouse position, failed on none of them, and cut mouse-to-display latency from about 30 ms (warp off) to 17–20 ms (warp on). What is left is the price of the warp itself: the card finishes each warp about **9–10 ms after it is aimed**, and the add-on only aims it once the card has already reached the warp — so the warp pass is the last big block between the mouse and the picture.

Most of that time is spent on depth lookups this game does not need. In every measured window the camera only **turned on the spot** (its position moved 0.0 cm a frame), and the shader already contains a turn-only path that skips depth completely — but the add-on enables it only for games *without* Streamline. Turning it on for Streamline frames whose target camera stayed put is the first thing to try, followed by making the depth path cheaper for the frames where the camera does move. A separate fix — keeping the HUD still when the game tags its HUD-less frame in 8-bit — is already in build 8 but has not yet been seen in game.

**Technical.** Session 10 (build 7, 21:05:28–21:07:31): 27–30 fps, 57–151 warped per 5 s play window, 0 failed, 0 gates opened late, mouse 0.6–0.7 ms newer than the frame's own. The fence that closes the warp completes 5.8–10.2 ms after `aim_again` (9.0–9.8 ms as "GPU completion from late aim"), which is ~2.07 M px × (3–9 depth loads + 17 colour reads + 2 HUD reads) in `cs_5_0` at 8×8 threads. `in.rotationOnly` (`src/framewarp.cpp:9389`) is gated on `generic`, while `reach` already maps each ray in one matrix multiply with no depth load when `flags.z > 0.5` (`src/shaderwarp_shader.inl:101–110`, set at `src/shaderwarp.cpp:209–211`). The HUD-less tag was format 90 (8-bit BGRA typeless) for the whole of play and build 7 refused it (`hud = have[0] && (!pq || hud_cover_surface(...))`, L9519), so "HUD left out of the warp" was 0 in every play window.

---

## 1. What was checked

### 1.1 Runtime evidence — session 10 `ReShade.log` (549 lines, 21:05:28:002–21:07:31)

Build 7 was logged (the HUD-less format-90 acceptance in `hud_cover_surface` is build 8, written afterwards at 21:21 and not yet run in game). Line numbers are from the log as it stood.

| Fact | What the log says | Where |
|---|---|---|
| Add-on / loader | "Frame Warp" v0.0.0.0, ReShade 6.9.1.2251, API version 20 | L1, L42 |
| Streamline hooked | `sl.interposer.dll`: 9 exports chained (`slInit`, `slSetConstants`, `slSetTag`, `slEvaluateFeature`, `slIsFeatureSupported`, `slIsFeatureEnabled`, `slSetFeatureEnabled`, `slSetFeatureConstants`, `slGetFeatureSettings`); "Streamline 1.x is in this game: its camera, depth and frames come through the add-on's hooks on sl.interposer.dll (the guessed camera stays off)" | L44, L134 |
| Swap chain | 1920x1080, format 24 (`R10G10B10A2`) for every play window | L128–132, L231 |
| Depth | followed through ReShade's events: 1920x1080, format 19 (read as 16-bit); "0 depth copies" in every window | L173, L233, L412–536 |
| HUD-less tag (tag 2) | 1920x1080 **format 24** until 21:06:09:648; 1920x1080 **format 90** (`B8G8R8A8_TYPELESS`) from then on, never changing back → build 7: "the game no longer hands over the frame without its HUD: the HUD is warped with the picture" | L181, L196, L333–334 |
| Depth / MVec tags (0, 1) | 1920x1080 until 21:06:16:497; **960x540** from then on (so throughout the warped play windows) | L351–352, L423–424, L485–486 |
| UIHint tag (23) | 1920x1080, state 0xC0, every frame; format never logged; not read by the add-on | L355 etc. |
| DLSS-G probe | `slIsFeatureSupported(1000, null) -> true` on every call; `slSetFeatureConstants` for feature 3 (Reflex) and 1000 | L151–160 |
| Reflex markers seen | SimulationStart(0), SimulationEnd(1), RenderSubmitStart(2)/End(3), PresentStart(4), PresentEnd(5), InputSample(6), id 4096 (Sleep) | log-wide |
| Play windows | 21:06:43–21:07:28, 5 s each, **27–30 fps** | L396–536 |
| Warped | 57–151 per window; **0 failed** in every steady window (13 "switched off", 0 failed, in the 21:07:23 toggle window) | L396–536 |
| Turn | 0.23–1.62° average, 5.11–7.82° max (first ramp window 1.57°); mouse motion **0.6–0.7 ms newer** than the frame's own | L413–536 |
| Calibration | 0.08893° per count sideways (trust 23 of 24), 0.08669° up and down (trust 24 of 24); next camera foretold 104–149 times sideways (0–8 missed), 37–151 up/down (0 missed) | L413 etc. |
| Next camera | the game's next camera was the target at **0 presents** in every play window; gate aimed at the next camera at 0 presents (4 at 0.05°, last window); **no next camera handed over at 131–151** | L475, L536 |
| Gate | aimed again when the card got to the warp for **121–151** warps a window, 17.0–18.4 ms after the hand-over; **0 gates opened late**; "presents waited at the gate" 0–69 in play (227–248 loading, 339–361 menu) | L413–536, L330–383 |
| Camera place | "the camera's place was in the warp for 0 frames (0.0 cm on average, at most 0.0)"; "the camera went 0.0 cm a frame"; agreement 0 of 60 | L450 etc. |
| HUD | "the HUD was left out of the warp for **0** (0 copies of the game's layers)" in every play window; "the gun's mask was given for 121–151" | L396–536 |
| Warp timing | "the card had each warp **finished 5.8–10.2 ms after it was aimed**" (at most 9.9–10.6 in steady windows, 121–151 timed), with 0.00 earlier warps unfinished; "GPU completion: 27.0–29.9 ms from simulation, **9.0–9.8 ms from late aim**" | L396–536 |
| Mouse | "the add-on's own for 150–151 presents (0.5–1.4 reports newer than the game had read; 258–559 reports passed on, 0 kept back, arriving at the add-on first)" | L396–413 |
| Turn latency | warp on **17.20 / 16.95 / 19.13 / 17.31 / 19.65 / 18.06 / 18.96 ms**; warp off **30.17 / 30.77 ms** (menu 25.58, loading 41.17) | L459–525 |
| Menu / loading | 50–72 fps, warped 0, "the mouse not trusted" | L330–383 |

One thing the log cannot settle: *why* the game switched the HUD-less tag to format 90 at 21:06:09:648. The build-8 code comment attributes format 90 to FSR-off play; the session 10 sequence pairs it with depth/MVec tags at 960x540 (the FSR-upscaled signature) from 21:06:16:497. The recommendation in §3.3 does not depend on which state that was — build 8 accepts format 90 at 1080p under a 10-bit back buffer either way.

### 1.2 Add-on source (`src/`)

| Place | Lines | What it does today |
|---|---|---|
| `sl1hook.cpp` export table | L246–256 | hooks the 9 SL 1.x exports above |
| `sl1hook.cpp` logging | L165–181, L200+ | per-tag lines only for `seen <= 2 \|\| seen % 600 == 0`, per-feature `seen <= 3 \|\| seen % 600 == 0` → logging overload is negligible |
| `sl1_set_tag` | `framewarp.cpp` L3933–3983 | tag 2 → `sl1_hudless_tag` (L3925), logged once per format; tag 0 → depth tag; tag 1 (MVec) and tag 23 (UIHint) ignored |
| `sl1_set_constants` / `sl1_evaluate` | L3835 / L3985 | camera matrices / Reflex markers; `on_evaluate_feature` L3740 copies depth only for SL DLSS / DLSS-RR |
| `hud_surface` / `hud_cover_surface` | L2074–2082 / L2089–2095 | cover accepted for 8-bit RGBA under 8-bit output, or 16F/10-bit under R10G10B10A2; **build 8 adds** 8-bit BGRA/RGBA under R10G10B10A2 |
| `hud` | L9519 | `have[0] && (!pq \|\| hud_cover_surface(written, scene->GetDesc().Format))`; `worked_out = hud && !have[1]` L9520 |
| Present: copy in | L9565 | `CopyResource(g_colour.Get(), back)` every present |
| Present: shader inputs | L9374, L9590–9640 | `in.backbuffer = g_colour`; `in.colour = scene` (HUD-less) and `in.uiColorAlpha = held layer` / cover when `hud`, else `in.colour = g_colour` and no HUD inputs |
| `hold_on` | L9578 | generic path only |
| `in.rotationOnly` | L9389 | `generic && !frozen && moved == 0 && !walking` |
| `g_warp.evaluate` | L9738 | dispatch of the compute warp |
| Present: copy out | L9771 | `CopyResource(back, g_output.Get())` (or `g_smeared`, L9765) |
| Warp decision | L9220–9224 | `sl1_here`, `next_here = sl1_here && has_next && next_angle < 0.6`, `wait_next = sl1_here && !has_next && !mouse_now` |
| Hand-over | L9434–9452 | `own.aim_next = sl1_here`; `own.aimed_us = own.handed_us = now` |
| Gate (CPU side) | L9805–9814 | `Signal(g_fence, g_sent)`; `Wait(g_gate, gate)`; `ExecuteCommandLists` (the warp list) |
| `open_gate` | L6620 | signals the gate fence |
| `aim_next_camera` / `aim_again` | L6675 / L6719 | re-aim at newest camera or mouse; sets `own.aimed_us = now` (L6714, L6818) |
| `watch_the_card` | L6842–6954 | TIME_CRITICAL thread; on fence `kind == 1`: `aim_again`, `g_late_count++`, `g_late_sum_us += done - own.handed_us` (L6883), `g_gate->Signal(gate)` (L6892); lag for `kind == 2` warps L6902–6912; OSD averages L6928–6933; `open_stale_gates` 250 ms L6943–6954 |
| Stats strings | L8234–8282 | "finished X ms after it was aimed", "GPU completion", "next camera" |
| Turn latency | L11071+, logged L8177 | mouse arrival → DXGI `GetFrameStatistics` flip time |
| Shader | `shaderwarp_shader.inl` L1–213 | see §2.4 |
| `ShaderWarp::evaluate` | `shaderwarp.cpp` L159–240 | `m = inverse(vp_target) * vp_rendered`; `how.flags[2] = rotationOnly` (L209); `flags[3] = targetViewToClip[10] / [11]` (L211); `Dispatch((w+7)/8, (h+7)/8)` (L234) |

### 1.3 Streamline 2.12.0 SDK (local; HEAD `e8aaa6e`, "Streamline SDK 2.12.0 Release")

Files were read from `git -C deps/Streamline show HEAD:<path>` (partial clone; the worktree is empty; `deps/` is fetched by `scripts/fetch-deps.bat`).

| File | Lines | Fact used |
|---|---|---|
| `include/sl_core_types.h` | L66–208 | buffer types: Depth 0, MotionVectors 1, HUDLessColor 2, **UIColorAndAlpha 23**, InvalidDepthMotionHint 33, HiResDepth 48, LinearDepth 49, BidirectionalDistortionField 50, Backbuffer 53, **NoWarpMask 54** ("Optional - Mask for pixels to skip warping"), UIAlpha 69 |
| `include/sl_core_types.h` | L232–243 | features: Reflex 3, PCL 4, **Latewarp 6**, DLSS_G 1000 |
| `include/sl_pcl.h` | L62–81 | markers `eLateWarpPresentStart` 15, `eLateWarpPresentEnd` 16, `eCameraConstructed` 17, `eLateWarpRenderSubmitStart` 18, `eLateWarpRenderSubmitEnd` 19 |
| `include/sl_consts.h` | L182–255 | `Constants`: row-major, no TAA jitter in the matrices; `jitterOffset` L202; `cameraFOV` in radians L221; `motionVectorsInvalidValue` L226; `minRelativeLinearDepthObjectSeparation` L255 |
| `docs/ProgrammingGuide.md` | L751+ | `slSetTag` deprecated; `slSetTagForFrame` + `eUseFrameBasedResourceTagging`; frame tracking §2.10 L1085 |
| `docs/ProgrammingGuideDLSS_G.md` | L36–40, L238, L330, L595, L611, L736–740 | Win10 20H1 + HWS required; cost table measured on RTX 4090/5080/5090 only; HUD-less "critical" to provide; prefers UIAlpha; UIColorAndAlpha enables menu detection; `enableUserInterfaceRecomposition`; HDR note not to use R10G10B10A2 for UIColorAndAlpha |
| `docs/ProgrammingGuideReflex.md` | L98+ | "Reflex Low Latency is dependent on GPU hardware, vendor, and driver version, PCL Stats is supported on all GPU hardwares, vendors, and driver versions" |
| `changelog.txt` | L80–90, L332–336, L540, L606 | DLSS-G Dynamic MFG + UI Recomposition 2.11.0; `slSetTagForFrame` 2.7.30, `slSetTag` deprecated; PCL plugin 2.3.0; UIColorAndAlpha 2.2.1; **no entry mentions Latewarp, NoWarpMask or "Frame Warp"** |
| `include/sl_core_api.h` | L83–240 | export list (2.x only; the game ships a 1.x interposer) |

### 1.4 Online sources (NVIDIA, fetched 2026-12-27)

| Source | Claim used |
|---|---|
| [DLSS 4 FAQ](https://forums.developer.nvidia.com/t/dlss-4-faq/321939) | "DLSS Frame Generation is available for GeForce RTX 40 Series and RTX 50 Series GPUs." |
| [DLSS 4 MFG announcement](https://www.nvidia.com/en-us/geforce/news/dlss4-multi-frame-generation-ai-innovations/) | DLSS 3 FG needs the RTX 40 Optical Flow Accelerator; Blackwell hardware Flip Metering |
| [Reflex Low Latency Platform](https://www.nvidia.com/en-us/geforce/news/reflex-low-latency-platform/) and [support note](https://nvidia.custhelp.com/app/answers/detail/a_id/5189) | Reflex SDK supports GPUs back to GTX 900 (Maxwell) for DX11/DX12 |
| [Reflex supported products](https://www.nvidia.com/en-us/geforce/technologies/reflex/supported-products/) | Bright Memory: Infinite listed with Reflex Low Latency + PC Latency Stats; "GeForce 900 Series GPUs and newer" |
| [Reflex 2 Frame Warp in The Finals](https://www.nvidia.com/en-us/geforce/news/reflex-2-frame-warp-available-now-in-the-finals/) (2026-12-09) | Frame Warp available on all GeForce **RTX** GPUs and RTX Spark; not compatible with DLSS Frame Generation; only reduces camera **rotation** latency; recommends >70 FPS |
| [Streamline v2.12.0 release](https://github.com/NVIDIA-RTX/Streamline/releases/tag/v2.12.0) | published 2026-06-23, commit `e8aaa6e` |

---

## 2. What the add-on does today

**2.1 Hooks and inputs.** The game ships Streamline 1.x (`sl.interposer.dll`); the add-on chains 9 exports and reads the camera from `slSetConstants`, the game's HUD-less frame and depth tag from `slSetTag` (the UI hint tag, 23, is seen and ignored), and Reflex markers from `slEvaluateFeature`. It does **not** use the game's depth tag (960x540 while FSR is active) or motion vectors: depth comes from ReShade's events at 1920x1080 format 19, read directly as 16-bit, so there are no depth copies (log: "0 depth copies").

**2.2 Aim.** The camera is built from the measured mouse (per-count turn calibrated on the fly: 0.08893° sideways, 0.08669° up/down, trust 23–24 of 24; next-camera foretelling: 104–149 of 104–151 sideways told, 0–8 missed). Each SL 1.x frame is handed over at the present with `aimed_us = now`; the GPU then runs the game's own frame up to the gate (`Signal(g_fence)`, `Wait(g_gate)`, then the warp list). When the card reaches the gate — 17.0–18.4 ms after hand-over in play — `watch_the_card` wakes, calls `aim_again` with the mouse position of that moment (121–151 times a window, every warped frame), and opens the gate. So the warp is aimed at the newest mouse report, which is why mouse motion is only 0.6–0.7 ms newer than the frame's own at present, and why 0 mouse reports are kept back.

**2.3 Gate for a "next camera".** If the game's next camera is known, that is the target; if not and the mouse did not move, the frame is counted `wait_next` and still waits at the gate for a camera that arrives in time. In session 10 the next camera was the target at **0 presents** in every play window and none was handed over at the gate (121–151 none). The gate itself opened in time every frame (0 late).

**2.4 The software warp.** `ShaderWarp::evaluate` builds `m = inverse(vp_target) * vp_rendered` (target clip → rendered clip, with its inverse) and dispatches `WARP_SOURCE` at 8×8 threads over 1920×1080. Per pixel (`shaderwarp_shader.inl`):

- `hole = !reach(own)` (L150). `reach` (L95–129) has two modes. If `flags.z > 0.5` (pure turn) it maps the pixel's ray through `M` in **one multiply, no depth** (L101–110). Otherwise it runs a **3-iteration loop**, each iteration doing **one `depth[...]` load** plus two matrix multiplies, and rejects the pixel as a hole when the last iteration does not converge (`abs(zt - z) > 0.02*max + 0.01`). (Since 28 Dec 2026 the loop's first guess is the depth at the pixel's own screen position, not `z = 0.5`; see the update note at the top.)
- Dither probes (L152–179): for every non-hole pixel, two further pixels a fixed short way off (radius `max(1, size.x*32/2160)`) each run the **full `reach`** again → up to 6 more depth loads.
- Colour: `bicubic` (L35–59), 16 texels (Catmull-Rom), plus `colour[own]`; `bicubic_unmarked` (L62–90) when the picture still holds HUD pixels (not used today, §2.5).
- HUD composite (L205): `o = with_hud.rgb + (warped.rgb - here.rgb) * (1 - a)` from `backbuffer[own]` and `ui[own].a`.

So a non-masked pixel costs **3–9 depth loads + 1 + 16 colour reads + 2 HUD reads**; a pixel that is masked (the gun) costs 1. The pure-turn path would cost **0 depth loads** and turn both probes into a single multiply each. `in.rotationOnly` is currently set only for the `generic` (no-Streamline) path (L9389), so **every SL 1.x warp in session 10 took the 3–9 depth-load path**. (Since 28 Dec 2026 `pure_turn()` also enables it for SL 1.x frames that only turn; see §3.1 and the update note at the top.)

**2.5 HUD.** The HUD-less tag is used if `hud = have[0] && (!pq || hud_cover_surface(written, scene->GetDesc().Format))` (L9519). With the 10-bit back buffer (format 24) and the HUD-less picture in format 90 in all play windows, build 7's `hud_cover_surface` returned false → `hud = false` → the game's frame with the HUD was warped as one picture ("the HUD was warped with the picture"), and "HUD left out of the warp" was 0. (The menu at 21:05:43–21:06:09, with format 24, had `hud = true` but warped 0 frames.) Build 8 adds 8-bit BGRA/RGBA (87/28) to `hud_cover_surface` so the same comparison can work out the HUD's cover from the 8-bit HUD-less picture and the 10-bit frame; this is **not yet verified in game**.

**2.6 What else is paid every present.** One `CopyResource` of the back buffer into `g_colour` (8.3 MB at 1080p), then one `CopyResource` of `g_output` back into the back buffer (L9771) — the warp writes into a UAV resource (`g_output`), not the back buffer. The gate fence signal/wait and the `watch_the_card` thread are cheap; the `wait_next` frames still do the full copy + warp + gate.

---

## 3. Ranked opportunities

Each item says what is done today, what the evidence shows, what could change, what it should be worth, the risk, and how to measure. All are recommendations only.

### 3.1 Turn-only warp for Streamline frames when the target camera did not move — **biggest win**

- **Today.** `in.rotationOnly = generic && !frozen && moved == 0 && !walking` (L9389). In SL 1.x mode `generic` is false, so the shader's `flags.z` path (L101–110) is never taken.
- **Evidence.** Session 10, every play window: "the camera's place was in the warp for **0 frames** (0.0 cm on average, at most 0.0)"; "the camera went **0.0 cm** a frame"; the target for a mouse-aimed SL 1.x frame is `turned(frame.axes, ...)` (L9259), which keeps the position. The log line is exactly the add-on saying the target camera is a rotation of the rendered one.
- **What could change.** Enable `rotationOnly` for SL 1.x frames whose target camera has the same position as the rendered camera (the log's own "camera's place in the warp" check), i.e. for mouse-aimed turns and for `next_here` frames whose next camera position is unchanged; keep the depth path when the camera translates or the check says otherwise. The shader needs nothing new: `flags.z`, `flags.w = targetViewToClip[10]/[11]` (`shaderwarp.cpp:211`) and the one-step ray mapping are already there.
- **Done since (28 Dec 2026).** `pure_turn()` (`src/framewarp.cpp:1030`) now decides `rotationOnly` (`warp_at_present`: `!looking && pure_turn(generic, sl1_here, frozen, moved, walking, next_here, frame.has_pos, next.has_pos, frame.pos, next.pos)`): a mouse-aimed SL 1.x frame (`turned()`, place kept) takes it, a frame aimed at the game's next camera only when both places are known and within 0.1 mm, and never while frozen, walked or moved. No depth copy is made for such a frame, and the shader warp runs with a null depth texture (the one-step path reads none). Offline check: `tests/cal_tests.h` (`test_shader_warp_translation`) runs a pure turn with and without a depth texture and gets the same picture. **Not yet run in game**: the latency figures above are what to compare against in the next session.
- **Expected.** Removes 3–9 of ~28 texture reads per moving pixel (and both probes become a single multiply). The warp is dominated by these gathers, so a large part of the **9–10 ms** "finished after aimed" should go; turn latency (17–20 ms today) would fall by the same amount until it meets the display.
- **Risk.** Exact only for pure rotation; a frame with camera translation must keep the depth path (the position check covers it). Holes disappear in the turn-only path by construction (a camera turning on the spot never reveals anything behind an object) — that is part of the gain.
- **How to check.** Existing log lines: "finished X ms after it was aimed", "GPU completion … from late aim", "turn latency". Run the same look-around window as session 10 with the log, and confirm "camera's place was in the warp for 0 frames" still holds while warping.

### 3.2 Cheaper depth path when the camera does translate

- **Today.** `reach` = 3 iterations × 1 depth load; each of two dither probes calls `reach` again (L166–179). A non-hole pixel therefore does 9 depth loads; a probe that finds a hole breaks early.
- **What could change, in order of simplicity.** (a) Write a per-pixel hole flag in a small first pass (or the same pass into a second UAV), and let the probes read the two probe pixels' flags instead of re-running `reach` — 3 depth loads + 2 mask reads instead of up to 9 loads; costs one more dispatch and barrier. (b) Run the probes with a single depth test at the probe's own screen position instead of the full 3 iterations (a coarser "is this a hole" answer for the scatter only). (c) Reduce the loop to 2 iterations with the convergence test at the second; more pixels rejected as holes at steep depth edges. (d) Cheaper filtering: `linear_clamp` is declared (L14) but unused; bilinear instead of 16-tap bicubic would cut 16 colour reads to 4, at the cost of sharpness on large turns.
- **Expected.** (a) roughly halves the depth work relative to today; (c)/(d) are larger but change the picture's quality.
- **Risk.** (a)/(b) change which pixels fall back near holes (the dithered seam moves slightly); (c) increases the hole region; (d) softens the warped picture. Each needs a visual check, not only timings.
- **How to check.** Same log lines as 3.1, plus the "0 failed" count and the turn angle lines.

### 3.3 Keep the HUD out of the warp when the game tags an 8-bit HUD-less frame (build 8 — verify first)

- **Today (build 7, logged).** HUD-less picture format 90 at 1080p under the 10-bit back buffer → `hud_cover_surface` false → HUD warped with the picture; "the HUD was left out of the warp for 0" in every play window.
- **Build 8 on disk.** `hud_cover_surface` (L2089–2095) now also accepts 8-bit BGRA/RGBA (87/28) under `R10G10B10A2_UNORM`; the cover is worked out by comparing the 8-bit HUD-less picture with the 10-bit frame. Offline tests pass (install record `bmi-install-2026-12-26.md`, not included, "Not yet verified in game"). **Not yet seen in game.**
- **Evidence.** Log: format change at 21:06:09:648, "the HUD is warped with the picture" line straight after, 0 HUD-left-out in all 9 play windows, and "the gun's mask was given for 121–151" (the gun mask is separate and already worked). Session 10's attribution of format 90 to FSR state is ambiguous (§1.1).
- **What could change.** Nothing further until session 11 runs: launch with FSR in the same state as session 10 and look for "the HUD was left out of the warp for N" > 0. Only if the 8-bit and 10-bit pictures then fail to match (HUD drags with the world, or the world stops warping) would a fallback be needed. One further option, not planned: the game's `UIHint` (tag 23, `kBufferTypeUIColorAndAlpha`) — the add-on ignores it and its format is never logged; the SL guide warns that UIColorAndAlpha must not be R10G10B10A2 under HDR (§11), so it is only worth a look if the cover path disappoints.
- **Expected.** HUD stays still while the world turns, and the HUD composite's 2 extra reads remain; timing impact is neutral.

### 3.4 Stop paying for the next-camera gate on this game

- **Today.** `wait_next` (L9224) frames (mouse still, no next camera yet) still get the full copy + identity warp + gate wait, and `own.aim_next` (L9434) arms the gate for every SL 1.x frame.
- **Evidence.** Session 10: next camera was the target at **0 presents** in every play window; the gate aimed at the next camera at 0 presents in 8 of 9 play windows (4 at 0.05° in the last); none was handed over at 131–151 per window. The gate work is therefore pure overhead on this game, and "presents waited at the gate" (0–69 a window) counts frames that could have gone straight out.
- **What could change.** Arm `aim_next` only when a next camera has actually been seen in recent frames (a small hit counter), and skip the warp list when nothing is to be warped and `hud` is off. Not a latency win for aimed frames (the gate opened in time in all of them) — it removes idle waiting and wasted GPU time in still-mouse frames.
- **Risk.** If a future game or scene does hand over next cameras, the gate must be armed again; a recent-hit counter handles that.

### 3.5 Write the warp straight into the back buffer — **small**

- **Today.** The warp writes to `g_output` (UAV texture, `written` format) and `CopyResource(back, g_output)` copies 8.3 MB back (L9771), after an earlier 8.3 MB copy in (L9565).
- **What could change.** Render the warp into the back buffer (or into `g_colour` and skip the second copy) where the format and state allow it.
- **Expected.** A copy of 8.3 MB at 1080p is on the order of a few tenths of a ms on this card — small next to the 9–10 ms warp. Worth doing only alongside 3.1/3.2, and only if the back buffer can be a UAV in the required format/state.

---

## 4. Dead ends

| Idea | Why it is closed |
|---|---|
| Use NVIDIA's own late-warp runtime (`nvngx_latewarp.dll`, `kFeatureLatewarp` 6) | RTX-class only; see `reflex2-latewarp-1050ti-research.md` (runtime rejects Pascal, ships `sm_75+` kernels only). In SL 2.12.0 there is only the enum, `kBufferTypeNoWarpMask` (54) and the PCL markers (15–19) — no public plugin, guide or sample for Frame Warp. `nvngx_latewarp.dll is not next to the add-on` (session 10 log) |
| DLSS Frame Generation / Multi Frame Generation | RTX 40/50 only (DLSS 4 FAQ); also not compatible with Reflex 2 Frame Warp. The game's 1.5.0 interposer answers `slIsFeatureSupported(1000, null) -> true` every call — a blind true, not a real capability (SL 2.x needs AdapterInfo and `slGetFeatureRequirements`) |
| The add-on's own "Extra frames" layer | Tried in session 9, felt worse than without (separate layered window, free-running timer, tearing); not a candidate again |
| Move the add-on to the 2.x API (`slSetTagForFrame`, `eUseFrameBasedResourceTagging`, `kBufferTypeUIAlpha`, `Backbuffer`, `NoWarpMask`, `slDLSSGSetOptions`) | The game ships a Streamline 1.x interposer; those entry points do not exist in it |
| Use the game's own SL1 depth tag (960x540 with FSR), MVec, jitter or `clipToPrevClip` | Not needed: ReShade-event depth is 1920x1080 with 0 copies, and the SV warp uses its own `Constants`; the 0.6–0.7 ms mouse freshness and 0–8 foretell misses show the camera is already good |
| Admin / driver changes, FSR or game-settings changes as part of this note | Out of scope (read-only research) |

---

## 5. Evidence quality

| Status | Items |
|---|---|
| **Verified** (read directly this session) | Every number in §1.1 (session 10 `ReShade.log`); every line reference in §1.2 (source read); every SDK line in §1.3; every online claim in §1.4 |
| **Reported by prior session** (not re-run here) | Build 8's `hud_cover_surface` change and its offline test results (install record `bmi-install-2026-12-26.md`, not included); session 9 findings (ExtraFps "felt worse", lag rise 17.5 → 28–39 ms); the FSR on/off attribution of format 90 vs 24 |
| **Inferred** | The split of the 9–10 ms between depth loop, bicubic, composite, barrier and the final copy: the log metric ("finished after aimed" to fence complete) bundles them. The expected savings of 3.1/3.2/3.5 are estimates from read counts, not measurements |
| **Unknown** | Whether the 8-bit HUD-less picture and the 10-bit frame carry the same signal (build 8's assumption); the format and usefulness of the `UIHint` tag; whether "camera's place 0.0 cm" holds in scenes with stairs, ladders or forced camera moves; the actual shader savings (must be measured with the existing log/OSD lines) |

---

## 6. Sources

**Local**
- `<Steam>\steamapps\common\BrightMemoryInfinite\BrightMemoryInfinite\Binaries\Win64\ReShade.log` — session 10, 21:05:28–21:07:31, 549 lines
- `src/framewarp.cpp`, `sl1hook.cpp`, `shaderwarp.cpp`, `shaderwarp_shader.inl`, `latewarp.h`
- `deps/Streamline` @ `e8aaa6eaac968711fb62473d4ae8256dde20919b` — `include/sl_core_types.h`, `sl_consts.h`, `sl_pcl.h`, `sl_core_api.h`; `docs/ProgrammingGuide.md`, `ProgrammingGuideDLSS_G.md`, `ProgrammingGuideReflex.md`; `changelog.txt`
- `docs/research/reflex2-latewarp-1050ti-research.md`; `docs/research/mouse-look-smoothness-report.md`; install record `bmi-install-2026-12-26.md` (not included)

**Online**
1. https://forums.developer.nvidia.com/t/dlss-4-faq/321939
2. https://www.nvidia.com/en-us/geforce/news/dlss4-multi-frame-generation-ai-innovations/
3. https://www.nvidia.com/en-us/geforce/news/reflex-low-latency-platform/
4. https://nvidia.custhelp.com/app/answers/detail/a_id/5189
5. https://www.nvidia.com/en-us/geforce/technologies/reflex/supported-products/
6. https://www.nvidia.com/en-us/geforce/news/reflex-2-frame-warp-available-now-in-the-finals/
7. https://github.com/NVIDIA-RTX/Streamline/releases/tag/v2.12.0
