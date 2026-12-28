# Plan: FrameWarp for games with upscaling / frame generation

Status: proposal, 26 Dec 2026. Nothing in the code or in any game folder has been changed for this plan.

## 1. What was verified about Bright Memory: Infinite

Installed copy: `<Steam>\steamapps\common\BrightMemoryInfinite` (build dated 2026-12-16).

| Tech | Files (in `Binaries\Win64` unless noted) | Version | Notes |
|---|---|---|---|
| NVIDIA Streamline | `Engine\Plugins\Runtime\Nvidia\Streamline\...\sl.interposer.dll`, `sl.common.dll`, `sl.reflex.dll`, `sl.dlss_g.dll`, `nvngx_dlssg.dll` | **1.5.0.0** (interposer, common, reflex); dlss_g 3.1.0 | **Streamline 1.x confirmed**, not 2.x |
| NVIDIA DLSS | `Engine\Plugins\Runtime\Nvidia\DLSS\...\nvngx_dlss.dll` | 14 MB | needs RTX; not usable on the GTX 1050 Ti |
| AMD FidelityFX | `amd_fidelityfx_upscaler_dx12.dll`, `amd_fidelityfx_framegeneration_dx12.dll`, `amd_fidelityfx_dx12.dll` (+ Vulkan variants) | 56 MB / 29 MB | exports are the small, generic set: `ffxCreateContext`, `ffxDestroyContext`, `ffxDispatch`, `ffxQuery`; works on GTX |
| Intel XeSS | `libxess.dll`, `libxess_fg.dll`, `libxell.dll`, `libxess_dx11.dll` (+ plugin copies) | 76 MB / 22 MB | exports `xessD3D12Init/CreateContext/Execute`, `xefgSwapChainD3D12*`; works on GTX |

How the game reaches Streamline: the exe does **not** import `sl.interposer.dll` or any `sl*` function. It loads the DLL by name at runtime (UTF-16 string `sl.interposer.dll` in the exe, plus `slSetConstants`), through Unreal's `FStreamlineCoreModule` (`RegisterStreamlineDLSSGHooks`, `FStreamlineLatencyMarker`, …). The interposer's `slSetConstants` takes `(const Constants*, uint32 frameIndex, uint32 viewport)` — the 1.x argument shape, not 2.x's `FrameToken`/`ViewportHandle` objects. `slSetTag` takes four plain arguments (tags pointer, count, frame index, viewport), and there is no `slGetFeatureFunction`, `slIsFeatureLoaded` or `slSetFeatureLoaded` in its export table.

So "Streamline 1" was right. It also ships FSR and XeSS, all three plugin-delivered.

### What the game's own logs already show on this GPU (added 26 Dec, after the user's note about OptiScaler)

The user remembers a working experiment with OptiScaler nightly hooking Streamline into reprojection. The game logs under
`%LOCALAPPDATA%\BrightMemoryInfinite\Saved\Logs\` (22 Dec 21:15 and 21 Dec 22:11 sessions) confirm Streamline is live in
Bright Memory: Infinite on the GTX 1050 Ti, with no OptiScaler files left on disk:

- `LogStreamlineRHIPreInit` resolves `slInit`, `slSetTag`, `slSetConstants`, `slEvaluateFeature`, … from `sl.interposer.dll`, then `Initializing Streamline`.
- `sl::Preferences::featuresToLoad = {eFeatureReflex (3), eFeatureDLSS_G (1000)}`; Streamline v1.5.0.1104d693; driver 582.66; GPU 0 (GTX 1050 Ti).
- `Loaded plugin 'sl.common'`, `Loaded plugin 'sl.reflex'`; `Disabling DLSS-G since it is not supported on current hardware`; `Ignoring plugin 'sl.dlss_g' since it is not supported on this platform`.
- Callback map: `sl.reflex:slSetConstants`, `sl.reflex:slGetSettings`; hooks `slHookPresent:before`, `slHookPresent1:before`, `slHookResizeSwapChainPre:before` installed; `Streamline interposer has been disabled` (the DXGI factory wrapper, not the API).
- Repeated in-play errors `commoninterface.h:360[set] Setting different 'common' constants multiple times within the same frame is NOT allowed` — so the
  game **is** calling `slSetConstants` with common (camera) constants during normal play even though DLSS-G is unavailable. These are the calls the
  add-on's M1 hooks would see. The error also warns the game may set different constants more than once in one frame, so the adapter must decide which
  call is the frame's final camera (e.g. last call before present, or the one carrying the frame's real view).

So the open question "does Streamline carry camera data on a 1050 Ti" is answered for Reflex at least: yes. M1 is now mainly about reading that camera out of
1.5's `Constants` and seeing tags/depth.

### Leftovers from an earlier experiment (not part of this workspace)

`Binaries\Win64\FrameWarp\FrameWarpPresenter.exe` ("FrameWarp presenter 2.5.0", 29 Nov 2026), `install.json` (installed 22 Dec 21:11), empty `profiles\`, `logs\crash.txt`, and a 0 KB `ReShadePreset.ini` in `Binaries\Win64`. `crash.txt` shows a `FrameWarp.addon64` loading on 22 Dec 21:13 with `dxgi.dll` and the Streamline DLLs present, then faulting at `FrameWarp.addon64+0x2d069` (access violation, game exe frames on the stack) and looping on exceptions. Its strings mention 2.x-style names (`sl_new_frame_token`, `sl_set_feature_loaded`, `sl_get_feature_function`) alongside NGX and FSR counters. No source for it exists on this machine that I could find. The `dxgi.dll` and `FrameWarp.addon64` it loaded are gone from the folder now.

The game's `Engine.ini` (`…\Saved\Config\WindowsNoEditor\Engine.ini`) has `r.Streamline.ForceTagging=1` under `[ConsoleVariables]`, almost certainly left by that experiment. Untouched.

### Streamline 1.5.0's `Constants` layout, verified offline (26 Dec)

Researched without running the game: the public SDK history (`github.com/NVIDIA-RTX/Streamline`, tag `v1.1.1`, `include/sl_consts.h`) has the plain 1.x struct; the 1.5.0 binaries were then checked against it.

- `sl.interposer.dll` 1.5.0: `slSetConstants(const Constants* values, uint32 frameIndex, uint32 viewport)` — forwards the game's pointer unchanged to the plugin callbacks; `slSetTag(tags, count, frameIndex, viewport)`.
- `sl.common.dll` 1.5.0: its constants store copies **0x1B0 = 432 bytes** from the game's pointer (`mov edx,1B0h` before the allocation/copy at RVA 0x181B8), and the validator reads floats at offsets **0x158, 0x164, 0x17C, 0x18C, 0x194** — camera pos.x, up.x, forward.x, far, aspect in the old plain layout. So 1.5.0 is the 1.1.1 layout, *without* the 2.x `BaseStructure` prefix (which arrived in 2.0).
- `docs/APIChangesAndImprovements.md` in the SDK repo: 2.0 is what introduced `FrameToken`, `ViewportHandle`, typed structs, `slSetFeatureConsts` removal etc. — consistent with the 1.5.0 export list.

Resulting layout of `sl::Constants` in 1.5.0 (row-major matrices, 432 bytes):

| Offset | Field | Size |
|---|---|---|
| 0x000 | `cameraViewToClip` (float4x4) | 64 |
| 0x040 | `clipToCameraView` | 64 |
| 0x080 | `clipToLensClip` | 64 |
| 0x0C0 | `clipToPrevClip` | 64 |
| 0x100 | `prevClipToClip` | 64 |
| 0x140 | `jitterOffset` (float2) | 8 |
| 0x148 | `mvecScale` (float2) | 8 |
| 0x150 | `cameraPinholeOffset` (float2) | 8 |
| 0x158 | `cameraPos` (float3) | 12 |
| 0x164 | `cameraUp` (float3) | 12 |
| 0x170 | `cameraRight` (float3) | 12 |
| 0x17C | `cameraFwd` (float3) | 12 |
| 0x188 | `cameraNear` (float) | 4 |
| 0x18C | `cameraFar` (float) | 4 |
| 0x190 | `cameraFOV` (float, radians) | 4 |
| 0x194 | `cameraAspectRatio` (float) | 4 |
| 0x198 | `motionVectorsInvalidValue` (float) | 4 |
| 0x19C | `depthInverted`, `cameraMotionIncluded`, `motionVectors3D`, `reset`, `notRenderingGameFrames`, `orthographicProjection`, `motionVectorsDilated`, `motionVectorsJittered` (Boolean, 1 byte each) | 8 |
| 0x1A8 | `ext` (void*, reserved, normally null) | 8 |

The add-on's `namespace sl` (2.x) has a 32-byte BaseStructure in front and different field offsets; a separate 1.x struct is needed, not a cast of the 2.x one.

## 2. Why the current add-on sees nothing in BMI

1. **Static import only.** `redirect_all()` patches the main exe's import table for the `sl*` functions. BMI imports none of them — it calls `GetProcAddress` on the loaded `sl.interposer.dll` — so no hook is ever installed.
2. **2.x ABI only.** `namespace sl` in `framewarp.cpp` lays out Streamline 2.x structures (`FrameToken` virtuals, `ViewportHandle`), and the hook typedefs call `slGetFeatureFunction` / `slIsFeatureLoaded` / `slSetFeatureLoaded`, which do not exist in 1.5.0. The 1.5 `Constants` / `ResourceTag` layouts must be confirmed before reading them.
3. **Streamline-game special cases.** `redirect_input_of_helpers()` returns immediately when `sl.interposer.dll` is loaded, and the HUD / draw-ahead assumptions come from Cyberpunk's behaviour. Those are fine to keep for Cyberpunk, but they cannot be the general rule.
4. **Warp engine on this GPU.** On the GTX 1050 Ti only the compute-shader warp (`shaderwarp.cpp`, "no NVIDIA runtime needed") runs; NGX latewarp (feature 15) requires RTX. Everything below is about getting a *real camera / depth feed* into that warp.

## 3. The shape of the change: one frame-feed model, several adapters

The add-on already has the right internal model in its real-camera path (Streamline camera → measured degrees-per-count → software or NGX warp). What is missing is a way to get that frame feed out of any upscaler API. So:

- Define one internal **frame feed** (camera position/orientation/FOV/aspect and matrices per frame, frame index; optional depth; optional HUD-less colour + UI; present marker).
- Write small **adapters**, one per API family, each translating that API's own arguments and structs into the frame feed. None of them touch input, prediction or the warp itself.
- Adapters are active only in the process they detect, and only log until explicitly enabled for warping.

Tiers, in the order they widen the net:

- **A. Streamline (1.x and 2.x)** — hook `sl.interposer.dll`'s export table *after it loads*, however it was loaded: watch for the module at present time (or via a DLL-notification / periodic `GetModuleHandleW`), read its version resource to pick 1.x or 2.x ABI, patch the EAT entries for `slInit`, `slSetConstants`, `slSetTag`, `slEvaluateFeature`, `slSetFeatureConstants`, `slSetFeatureEnabled`. 2.x games including Cyberpunk then stop depending on IAT patching. Covers every Streamline 1.x/2.x title, not just UE games.
- **B. AMD FidelityFX** — hook the four generic exports of `amd_fidelityfx_upscaler_dx12.dll` / `amd_fidelityfx_framegeneration_dx12.dll` (resolve the real target with `ffxQuery`/`ffxCreateContext` context-table pointers). FSR upscaler dispatch carries colour, depth, motion vectors, jitter, near/far and FOV; FSR frame generation carries HUD-less colour and UI, plus the frame's camera. Runs on GTX.
- **C. Intel XeSS** — hook `xessD3D12Init` / `xessD3D12Execute` in `libxess.dll`; `xeffSwapChainD3D12*` / `xefgSwapChainD3D12TagFrameResource` for XeSS FG. Runs on GTX.
- **D. Direct NGX** (later, mostly for other people's RTX machines) — hook `nvngx_dlss.dll` / `nvngx_dlssg.dll` entry points in games that call NGX without Streamline. On the 1050 Ti these calls normally never happen because DLSS/DLSS-G are not selectable; keep it as a thin adapter for the future.
- **E. Engine-level camera** (only if A–C prove unable to give a camera) — Unreal plugin hooks (`FStreamlineCoreModule`, FSR2, XeSS plugins) are build-specific and exactly the per-game offset trap we are leaving behind; last resort only.

## 4. Milestones

**M1 — Observe (no behaviour change).** Add an adapter loader that, once `sl.interposer.dll` is present in the process, logs version/exports, installs pass-through hooks on the 1.x functions and records the first calls: function, thread id, frame index, viewport, tag types and resource dimensions, and (for the constants pointer) whether the bytes look like a camera matrix block. Rate-limited summaries after startup. No warp change; normal play and the usual `ReShade.log`.
Questions M1 answers, on a GTX 1050 Ti:
- Does BMI issue Streamline calls at all when DLSS/DLSS-G cannot be selected, or only when DLSS is chosen in the menu? (If only with DLSS on, Streamline is not the feed on this GPU and we go straight to FSR/XeSS hooks, which do run on the 1050 Ti.)
- Does 1.5's `Constants` actually carry the camera (`viewToClip`, `clipToView`, `worldToView`, position, jitter), and with which field offsets?
- Do tag calls carry depth and a HUD-less picture when frame generation is on?
- Which of the (possibly several) `slSetConstants` calls per frame is the final camera the frame is drawn with? (The game logs show "different 'common'
  constants multiple times within the same frame" errors, so there is more than one call in some frames.)
- Do games with FSR or XeSS selected make those calls at all on the 1050 Ti (BMI ships both, plus Reflex via Streamline).

**M2 — First real warp in BMI.** Verify the 1.x `Constants` / `ResourceTag` layout against the actual bytes seen in M1, read camera per frame, feed the existing real-camera warp path with the compute-shader warp (rotation-only first, then depth reprojection once the depth tag is confirmed usable), draw-ahead 0 until degrees-per-count is calibrated from the game's own cameras. Check against the log (calibration trusted, presents warped, picture fits), not by feel. Known gap for the first pass: without a HUD-less frame the HUD turns with the picture; HUD hold / HUD-less compositing comes after.

**M3 — Widen to the other APIs.** FSR adapter (observe first, same pattern: log the dispatch arguments and resource sets in normal play, then wire the camera/depth), XeSS adapter, and the version-agnostic Streamline EAT hook for 2.x titles. Each needs its own small observe-then-wire step on a game that uses it; BMI is the test bed for all three since it ships all three.

**M4 — Frame generation and HUD.** Use HUD-less colour + UI textures that FSR FG / XeSS FG hand over (and DLSS-G where an RTX card is present) for clean HUD compositing. Optionally use the existing NGX latewarp runtime when the machine has RTX; on the 1050 Ti the compute warp stays the engine. The frame-generation route to actually run FSR 3 FG in BMI is section 7; once OptiScaler runs FG, the warp has to handle the pictures OptiScaler presents (section 7, "How the layers fit").

## 5. What is not known yet / risks

- Streamline 1.5's `Constants` layout: **resolved offline** (see the table in section 1; 432 bytes, plain 1.x layout, confirmed from `sl.common.dll`). `ResourceTag` layout in 1.5 still needs the same offline check (expected: plain `BaseStructure`-free struct from 1.1.1 with `resource`, `type`, `lifecycle`, `extent`).
- Whether BMI calls Streamline when only non-DLSS upscalers (FSR/XeSS) are selected. Its Unreal Streamline plugin may tag and set constants regardless, or may stay quiet; M1 tells us with the current `r.Streamline.ForceTagging=1` and without it.
- FSR's `ffxDispatch` is a generic dispatch with a description blob whose layout is versioned; the observe step must pin down which fields are where for the exact DLL versions in BMI.
- FSR/XeSS motion-vector and depth conventions differ per game (inverted depth, jitter sign, FOV vertical vs horizontal); the existing calibration hooks are the place to absorb that.
- Frame generation on GTX works (FSR FG, XeSS FG) but doubles presented frames — the warp/present logic must know which presents are generated frames before it is allowed to warp them (M4, not before).
- Anti-cheat titles are out of scope for hooking; stick to single-player games.
- Vulkan variants of FSR/XeSS in BMI are a different surface (no ReShade-addon swapchain path assumed); DX12 first.
- With OptiScaler as the DLSS-G provider, the add-on's existing frame-generation-aware path (built around NVIDIA's DLSS-G runtime functions) has to be re-checked against OptiScaler's replacement functions and its own FG swapchain (section 7).

## 6. Decisions to approve before any edit

1. Scope of M1 as described (logging hooks in `sl.interposer.dll` only, nothing warped, no change to input code or Cyberpunk paths).
2. Whether to leave the old `FrameWarp\` presenter folder, `ReShadePreset.ini` and `r.Streamline.ForceTagging=1` as they are during M1 (my suggestion: leave them; change only if M1's log shows the CVar matters). Removing them is destructive and needs an explicit yes.
3. Whether M1 may be built and deployed as a separate add-on build beside the existing one (so the Cyberpunk/ULTRAKILL state is untouched), with the usual `ReShade.log` brought back after one normal session in BMI.
4. Approval of the frame-generation route in section 7 (OptiScaler in `Binaries\Win64`, hosting ReShade; one of the two FG inputs chosen before install; nothing installed yet).

## 7. Frame generation in BMI: DLSS-G → FSR 3 (researched 26 Dec 2026; nothing installed)

The user confirms BMI's menu shows **DLSS Frame Generation** (the only frame-gen option the game exposes). The game logs show Streamline refuses to load `sl.dlss_g` on the GTX 1050 Ti, so that toggle does nothing today. The plan is to make the game believe DLSS-G works and service the requests with FSR 3 frame generation.

### What is already in the game folder
- AMD FidelityFX in `Binaries\Win64`: loader `amd_fidelityfx_dx12.dll` 2.3.0.4555, `amd_fidelityfx_framegeneration_dx12.dll` 4.0.2.4555 (FSR FG) and upscaler 4.1.2.4555. These are the libraries OptiScaler's `fsrfg` output asks for; both are present (Vulkan variants exist too; DX12 first).
- `nvngx_dlssg.dll` 3.1.0 and `sl.dlss_g.dll` are present but rejected on this GPU.
- No OptiScaler/Nukem/ReShade proxy DLLs are in `Binaries\Win64` right now (only `ReShadePreset.ini`, `reshade-shaders\`, the leftover `FrameWarp\` folder).

### Tool: OptiScaler (`github.com/optiscaler/OptiScaler`, read 26 Dec 2026)
- BMI is on OptiScaler's compatibility list: compatible, inputs DLSS / FSR2 / XeSS, note "Launch game with -dx12", OptiPatcher supported.
- BMI is listed among Streamline 1 games on the Frame Generation Options wiki. That page (stable 0.9 line) says SL1 games "will only work with Nukems, since DLSSG via SL doesn't support SL1": **FG Input = Nukem's DLSSG** (`dlssg_to_fsr3_amd_is_better.dll`, bundled with OptiScaler; OptiScaler locks the output to FSR3-FG via Nukem's) and the game's DLSS-FG toggle must be on.
- The nightly changelog (v10 WIP, 20 Dec 2026) adds **experimental SL1 DLSSG inputs** and names Bright Memory Infinite as a target ("A Plague Tale Requiem, Marvel's Midnight Suns, Bright Memory Infinite").
- Master `OptiScaler/hooks/Streamline_Hooks.cpp` shows what the SL1 path does: hooks the SL1 `slInit` / `slSetTag` / `slSetConstants` / `slEvaluateFeature` entry points, reads the SL1.5 `SystemCapsSl15` block and spoofs the architecture/GPU for DLSS-G, patches the `sl.dlss_g` plugin JSON (clears hooks, exclusive hooks, feature tags; sets vsync supported, hardware scheduling not required), and answers `slIsFeatureSupported` / `slIsFeatureLoaded` / `slGetFeatureRequirements` / `slGetFeatureVersion` / `slGetFeatureFunction` for DLSS-G itself (its own `slDLSSGSetOptions` / `slDLSSGGetState`), feeding FSR FG from the game's SL1 constants and tags.
- Spoofing: `[Spoofing] StreamlineSpoofing=auto` (GPU arch for Streamline; default on, architecture spoofed to Ada), `SpoofHAGS=auto` (on automatically when Nukem's / DLSSG input is used), `Dxgi=auto`.
- ReShade hosting: install OptiScaler as the proxy (e.g. `dxgi.dll`), rename ReShade's proxy to `ReShade64.dll` next to it and set `[Plugins] LoadReshade=true` in `OptiScaler.ini`. Add-ons must sit next to the game exe. (OptiScaler wiki: Compatibility with other mods / issue #177; ReShade add-ons require this method.)

### How the layers fit (the stack)
1. **Game** — draws its real frame and hands Streamline the camera (`slSetConstants`), the tagged pictures (HUD-less colour, depth, motion vectors — `slSetTag`) and asks for DLSS Frame Generation.
2. **OptiScaler** (new, proxy DLL in `Binaries\Win64`) — sits in front of the game's Streamline calls. It reports DLSS-G as supported on the 1050 Ti (GPU/arch/HAGS spoof, plugin JSON patch), answers the game's DLSS-G state calls itself, and runs the actual frame generation (FSR 3 FG). It presents the real frame and the made in-between picture.
3. **ReShade → FrameWarp add-on** (existing add-on, rebuilt for SL1) — hosted by OptiScaler (`ReShade64.dll` + `LoadReshade=true`), loaded from the exe folder as usual. The new Streamline-1.x adapter reads the same `slSetConstants` camera. FrameWarp warps the pictures at show time toward the newest mouse aim.
4. **Screen** — warped real frame + the FSR-made in-between picture: frame gen targets FPS smoothness, the warp targets turn latency. They are different jobs on the same frame.

Both OptiScaler and FrameWarp hook the same Streamline functions (`slSetConstants`, `slSetTag`, `slEvaluateFeature`, the DLSS-G feature functions). OptiScaler's own `slGetFeatureFunction` supplies its `slDLSSGSetOptions` / `slDLSSGGetState`; the add-on's existing frame-gen-aware path expects NVIDIA's runtime behind those. Whether the hooks chain cleanly in either order, and whether OptiScaler's generated presents pass through the ReShade present event the warp uses, is the main thing to confirm in one session's log (`ReShade.log` + `OptiScaler.log` + game log).

OptiScaler's nightly also carries its own WIP "Reprojection" output (Reflex-2-like mouse warp, `FGOutput=Reprojection`, needs DLSSG via SL input, first person, WIP). It solves the same problem as FrameWarp and must stay off so two warps never fight.

### Two candidate configurations (pick one before install; keep the other as fallback)
- **A (stable line, documented for SL1):** OptiScaler stable + `FGInput=nukems` → Nukem's FSR3-FG. BMI's DLSS-FG toggle drives it. Uses Nukem's DLL, not the game's FFX DLLs.
- **B (newest line):** OptiScaler nightly (v10) + `FGInput=dlssg` (experimental SL1 DLSSG input; names BMI) → `FGOutput=fsrfg` (uses the AMD FFX DLLs already in the folder). Cleaner hooking, but labelled experimental.

### Hardware notes
- FSR 3 FG does run on GTX 10-series unofficially (PC Gamer measured GTX 1060/1070 in 2023; a 1050 Ti user reported 43 → 70/101 fps with FSR upscaling in The Witcher 3). AMD officially supports RTX 20+ only, so results on Pascal are game-dependent; it needs a decent base frame rate or latency outweighs the smoothness. HAGS is spoofed by OptiScaler when needed.
- Single-player only; anti-cheat is out of scope.

### Unknowns to settle in the one log session
- Which configuration (A or B) actually exposes and services DLSS-FG on the 1050 Ti first time.
- Hook order between OptiScaler and FrameWarp, and whether OptiScaler's presented pictures reach the add-on's present hook.
- Whether FSR FG at BMI's achievable base frame rate on the 1050 Ti is a win.
- Whether OptiScaler needs any per-game tweak for BMI beyond `-dx12` (compatibility list says OptiPatcher supported).

## 8. What was done on 26 Dec 2026 (first log session build)

- OptiScaler nightly `nightly-20261225` (v10.0.0-dev, commit `586c83c8`) fetched from `github.com/optiscaler/OptiScaler-nightly` (SHA-256 54BCA570…, 69.6 MB archive, extracted with 7-Zip; `OptiScaler.dll` version 10.0.0-dev 586c83c8, unsigned as expected for a nightly). Installed as `dxgi.dll` with `OptiScaler.ini` + `OptiScaler\` + `Licenses\` in `Binaries\Win64`.
- The user's ReShade (`dxgi.dll` 6.9.1.2251, add-on build, verified by its exports) was renamed `ReShade64.dll`; `OptiScaler.ini`: `LoadReshade=true`.
- `OptiScaler.ini` frame generation: `FGInput=dlssg` (the nightly's experimental SL1 DLSSG input), `FGOutput=fsrfg`; `LogToFile=true`, `LogLevel=1` (Debug), `CreateDumps=true`, `CheckForUpdate=false`; Reprojection untuched (off).
- New `src/sl1hook.cpp` / `sl1hook.h` and a rebuilt `FrameWarp.addon64` (logging only): export-table hooks on `sl.interposer.dll` for the 1.0 API the game actually imports (`slInit`, `slSetConstants`, `slSetTag`, `slEvaluateFeature`, `slIsFeatureSupported`, `slIsFeatureEnabled`, `slSetFeatureEnabled`, `slSetFeatureConstants`, `slGetFeatureSettings`), installed only once OptiScaler's inline jumps are visible on those functions (or after ~1800 presents), each wrapper logging and passing through. Offline check with a fake `sl.interposer.dll`: pass-through 603/603, throttled log. The guessed-camera fallback is switched off in a Streamline 1.x process for this build.
- Why the 1.0 API: BMI's `sl.interposer.dll` 1.5.0 exports the old names (`slSetFeatureEnabled`, `slIsFeatureEnabled`, `slGetFeatureSettings`, `slSetFeatureConstants`; no `slGetFeatureFunction` / `slIsFeatureLoaded`), and the exe's wide strings name exactly those functions. Signature used: `slSetConstants(const Constants*, frameIndex, id)`, `slSetTag(const Resource*, tag, id, const Extent*)`, `slEvaluateFeature(CommandBuffer*, feature, frameIndex, id)`.
- OptiScaler's SL1 hooks (source at `586c83c8`, `OptiScaler/hooks/Streamline_Hooks.cpp`): Detours inline on `slInit`, `slSetTag`, `slSetConstants`, `slEvaluateFeature`; answers `slIsFeatureSupported` / feature-enabled state and manages DLSS-G for SL1.
- Install record and undo list: kept in the local session notes, not included in this repository.
- Next: one play session (user), then read `ReShade.log`, `OptiScaler.log`, and the game log in `%LOCALAPPDATA%\BrightMemoryInfinite\Saved\Logs\`.

### Follow-up the same day (before the first launch)

- Pre-launch review found the first build's export-table patch came too late (at the first presented frame; the game resolves Streamline's functions by name at startup, right after `LoadLibrary("sl.interposer.dll")`, and keeps them).
- Fix: `sl1hook.cpp` now registers `LdrRegisterDllNotification` at AddonInit and patches `sl.interposer.dll`'s export table inside its load notification — before the game gets the module back and before OptiScaler's LoadLibrary hook calls `hookInterposer`. OptiScaler's Detours then attach to the relay stubs; verified offline with real Microsoft Detours 4.0.1 (attach over the relays commit 0; hook -> wrapper -> real order; DetourDetach path still works). The first-present wait is kept only as a fallback.
- `OptiScaler.ini` line endings fixed for the 7 edited lines (CRLF like the rest, same file as the archive's except those 7 lines). New SHA-256 9BC06E6C…; add-on 2E92F20D…; both copied to the game folder 26 Dec 16:10–16:17.
