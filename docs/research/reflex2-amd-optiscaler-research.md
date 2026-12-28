# Reflex 2 / Frame Warp in AMDNR (an OptiScaler fork) — research note

Date: 2026-12-28.

Repository: <https://github.com/3zwr1/AMD-NR---OptiScaler> · clone HEAD `ebad44824d06bfd22fd45c4532cd96548f6827c7` (2026-12-16 09:34:23 +0300, 15 commits, 38 tracked files).
Artifact inspected: release `Alpha0.3.5.8.32`, asset `AMDNR-v0.3.5.8.32.zip` (451,275,821 bytes; asset last updated 2026-12-15T22:11:28Z). The archive's `OptiScaler.dll` (41,822,320 bytes) was string-dumped; references like `@ 38,456,624` are decimal byte offsets of plaintext strings in that file.

## Summary

- **The repository contains no product source code.** At HEAD it is 38 files: README/changelog/FAQ, an encrypted launcher manifest (`Launcher/manifest.json`), licence notices, and three patches against a Magpie capture-host fork (the only compilable code in the clone). Source is promised for a future release (`README.md:143` says v0.3.6; `Licenses/AMDNR_NOTICE.txt:365` says 0.5.0).
- **AMDNR's answer to Reflex 2 on AMD is a userspace D3D12 compute engine inside its fork of `OptiScaler.dll`** (namespace `DlssNr::FrameWarp`), not a driver feature. It exposes itself two ways: as an **NGX Feature 15 ("Latewarp") provider** that answers "Supported" to games calling the Reflex 2 / NGX Latewarp API, and as a **built-in Present-mode warp** for D3D12 games that do not call NGX.
- **The parameter contract is NVIDIA's NGX Latewarp layout** (`Latewarp.Depth`, `Latewarp.HudlessColor`, `Latewarp.ViewToClipMatrix`, `Latewarp.PrevRenderedViewToClipMatrix`, `Latewarp.NoWarpMask`, `Latewarp.UIColorAlpha`, …) implemented by AMDNR itself, so the game's frame-submission code runs unchanged on RDNA 2–4 cards with no NVIDIA runtime present.
- **Frame Warp is only claim-level auditable here.** The release notes and binary strings describe GPU late-latch mouse reprojection, 5-tap Catmull-Rom sharpening, temporal background history recovery, depth-aware background-only inpainting and a HUD lock; the engine's HLSL/C++ is not in the repo and its shader text is not in the plaintext string dump. Only OptiScaler's older embedded reprojection HLSL (mouse-delta + calibration rotation) is readable.
- **Core ideas transfer to our 1050 Ti Frame Warp add-on; code mostly does not.** The strongest transfers are conceptual (NGX parameter checklist, yield-to-frame-generation rule, fence-guarded resource retirement, building the rotation once per frame on the GPU from the newest mouse total) and one readable HLSL pattern. Nothing AMD-specific (Adrenalin, Anti-Lag, FSR/XeFG, launcher, Mochi/NeuralHub) is needed or useful for us.
- **Bugs found: 3 major, 4 minor, 0 critical, 0 latent** — all packaging/legal/documentation. No confirmed memory-safety, concurrency, logic or hook bug in the three bundled patches; the Frame Warp engine itself is not auditable ("none found" is not claimed for it).

## What the project is

AMDNR ("Adaptive Motion & Depth Neural Renderer", commits `16b73f2`/`b45389f`, 2026-12-16) is a Windows-only, single-player-only mod suite for AMD Radeon GPUs (`README.md:119-122`). It is a fork of OptiScaler under GPL-3.0 (`Licenses/AMDNR_NOTICE.txt:8-11`); the launcher is licensed separately as "source-available, all rights reserved" (`NOTICE:368-375`).

- **Target hardware:** RDNA 4 (RX 9000), RDNA 3 (RX 7000), RDNA 3/3.5 handheld APUs, RDNA 2 (RX 6000); DX12, "DX11 via DX12 bridge" and Vulkan via DX12 bridge; Windows 10/11 with current Adrenalin (`README.md:85-88`, as summarised in the feature table; no NVIDIA/Pascal row exists).
- **Delivery:** `OptiScaler.dll` placed in the game folder, either renamed to a free proxy slot (`dxgi`, `d3d12`, `winmm`, `winhttp`, `version`) or staged by AMDNR Launcher (`README.md:68,96,112`). The .32 archive also ships `OptiScaler.ini`, `OptiScaler/` (FSR, XeSS/XeFG, `amdnr_dlssg_fsr3.dll`, …), `dlssnr-amd/`, `FSR4Fast/`, and docs.
- **Features:** neural-rendering runtimes (Mochi `MochizukiNrRuntime.dll`, `lmxxf`, Daniel Blanco NeuralHub), FSR 4 / FSR 3.1, XeSS, frame generation (FSR-FG, XeFG 2–6×, DLSS-G and multi-frame FG via FSR 3 conversion), Ray Regeneration (FSR-RR / WrongGPU-RR), Play Anywhere (Magpie-based window capture), Desktop NR, Video NR, and **Native Frame Warp** (`README.md:7,65`).
- **Release history relevant to Frame Warp:** `05ac410` (2026-12-15 15:11 +0300) released .32 mentioning "FrameWarp/Reflex 2 support"; `a77d7f0` (16:56 +0300) removed that note as inaccurate; `0b1fba8` (2026-12-16 01:13 +0300) "Refresh Alpha0.3.5.8.32 with AMDNR Native Frame Warp (Reflex 2 on AMD D3D12)". All three touch only `Launcher/manifest.json` (encrypted). Later releases are Linux launcher builds (`linux-alpha6.x`) without Frame Warp notes.
- **Claim against NVIDIA's files:** "never ships or redistributes NVIDIA DLLs or neural model weights" (`README.md:27`); `CONTRIBUTING.md:14` forbids committing NVIDIA DLLs, converted weights or PTX/cubin. Some optional features fetch third-party packages at runtime (HelixSR builds from NVIDIA's DLSS; d4r bundles DLSS/NGX run via ZLUDA) — `NOTICE:328-356`.

## How Reflex 2 is made to work on AMD

### 1. A userspace D3D12 compute engine in `OptiScaler.dll`

The engine lives in an anonymous-namespace host object, `DlssNr::FrameWarp::`anonymous-namespace'::PresentHostState`, with methods `EnsureInfraLocked`, `RenderPresent`, `RetirePresentResources`. Its own log lines (all `OptiScaler.dll` @ offsets below):

- `@ 38,456,688`: `…EnsureInfraLocked [AMDNR-FRAMEWARP] Initialized Built-In AMDNR Native Frame Warp engine ({}x{})`
- `@ 38,456,848`: `…EnsureInfraLocked [AMDNR-FRAMEWARP] Failed to initialize D3D12 Frame Warp compute engine ({}x{})`
- `@ 38,458,976`–`38,459,199` (menu text): `Native AMD D3D12 Reflex 2 Frame Warp with GPU Late-Latch mouse reprojection, 5-tap Catmull-Rom sharpness, Temporal Background Recovery, and HUD lock.` / `Built-in Present mode works when Frame Generation is off (<0.5 ms cost); native Reflex 2 / NGX Feature 15 apps always use AMDNR's Latewarp provider.`

The release body for `Alpha0.3.5.8.32` adds "full native NGX Feature 15 (Latewarp) provider - zero NVIDIA DLLs required" and a cost claim of "~0.28 ms (1440p) / ~0.61 ms (4K) on RX 9070 XT". **None of this is a driver feature**: it is a D3D12 compute pipeline that runs inside the game process at Present time, and nothing in the readable strings ties it to an AMD-specific driver interface — AMDNR simply only supports AMD cards.

### 2. NGX Feature 15 ("Latewarp") provider

Games with native Reflex 2 call NVIDIA's NGX API for feature 15. AMDNR intercepts that contract and supplies its own implementation:

- `@ 38,457,008`: `DlssNr::FrameWarp::GetNgxFeatureRequirements [AMDNR-FRAMEWARP-NGX15] GetFeatureRequirements(Latewarp/15): Supported (AMDNR Native Frame Warp)`
- `@ 38,457,248`: `DlssNr::FrameWarp::CreateNgxFeature [AMDNR-FRAMEWARP-NGX15] Created AMDNR Native Frame Warp feature (handle=0x{:08X}, {}x{})` (and `CreateFeature failed to init engine ({}x{})` @ 38,457,376)
- `DlssNr::FrameWarp::ReleaseNgxFeature [AMDNR-FRAMEWARP-NGX15] Deferred-retired feature handle=0x{:08X}` (offset not recorded)
- Menu/status text: `Off (NGX 15 provider ready)` @ 38,458,688, `NGX Feature 15 Active (%llu frames)` @ 38,458,720.

**Parameters the provider consumes** (string block @ 38,457,480–38,457,984; names as embedded): `Latewarp.Output.Height`, `Latewarp.Output.Width`, `Latewarp.Backbuffer`, `Latewarp.Output`, `Latewarp.Depth`, `Latewarp.HudlessColor`, `Latewarp.DepthInverted`, `Latewarp.MatrixBuffer`, `Latewarp.NoWarpMask`, `Latewarp.UIColorAlpha`, `Latewarp.ViewToClipMatrix`, `Latewarp.WorldToViewMatrix`, `Latewarp.EvalFlags`, `Latewarp.UsePremultiplyUIAlpha`, `Latewarp.IsRenderedFrame`, `Latewarp.PrevRenderedViewToClipMatrix`, `Latewarp.PrevRenderedWorldToViewMatrix`. Availability keys: `Latewarp.NeedsUpdatedDriver` @ 38,456,624, `Latewarp.Available` @ 38,456,656, `Latewarp.FeatureInitResult`, `Latewarp.MinDriverVersionMajor/Minor` @ 38,457,152–38,457,216.

So the game still does the Reflex 2 render-thread half (camera matrices for current and previous rendered frame, depth, HUD-less colour, UI mask) and AMDNR substitutes the backend that NVIDIA's `nvngx_latewarp.dll` would otherwise provide. How game binaries reach this provider (hook of `nvngx` query/create calls inside OptiScaler vs. an export shim) is not visible in strings.

### 3. Built-in Present mode, and yielding to Frame Generation

If the game does not call NGX 15, AMDNR warps in its own Present hook. The binary's state strings (@ 38,458,528–38,458,952) show the state machine:

- `Debug (Zone Overlay)`, `Ultra (Temporal + Depth Pyramid)` — quality modes;
- `Waiting for D3D12 Streamline camera/depth` @ 38,458,760 — the built-in path is **D3D12 only** and wants camera/depth camera data from Streamline (the same `sl.interposer` source our add-on reads; exact tags/hooks unverified);
- `Yielded (FG Output = Reprojection)` @ 38,458,808 and `Yielded while Frame Generation is active` @ 38,458,848 — it stands down when frame generation is interpolating;
- `Paused while menu/cursor open (Fit %.0f%%)`, `Auto-calibrating ` + ` move mouse briefly (%.0f%%)`, `Frame Warp: %s`, `Active `, ` %.2f ms `, `Fit %.0f%%`, `Lag %uf`.

Menu labels (@ 38,458,496–38,459,576): `AMDNR Native Frame Warp (Reflex 2)%s`, `Weapon/hand exclusion (m)##fw_gun`, `Draw ahead##fw_ahead`, `Warp quality%s`, `Recalibrate mouse##fw_recal`, `Edge softness##fw_soft`, `Max warp angle (deg)##fw_deg`, plus advanced/friendly toggle IDs `##fw_adv`, `##fw_friendly`. `DrawMenuControls [AMDNR-FRAMEWARP] Menu toggle enabled={}` @ 38,459,280.

Config key names sit in one contiguous string region (@ 39,256,088–39,256,648): `FrameWarp`, `ThirdPersonDetection`, `DrawAhead`, `NgxProviderEnabled`, `DirectionCache`, `LateLatch`, `ParallaxScale`, `ParallaxAuto`, `FillMode`, `CutoffExpand`, `DepthCutoff`, `AllowOnThisGame`, `MaxWarpDegrees`, `GunExclusionMeters`, `EdgeSoftness`. The first eight / last seven share the region with OptiScaler's `[Reprojection]` keys (`LateLatch`, `DirectionCache`, `ParallaxAuto`, `ParallaxScale`, `FillMode`, `CutoffExpand`, `DepthCutoff`, `ThirdPersonDetection`), implying the Frame Warp keys also live under `[Reprojection]` (inferred from string adjacency, not confirmed).

### 4. Late-latch mouse rotation and auto-calibration

The menu offers `Recalibrate mouse` and shows `Auto-calibrating … move mouse briefly (%.0f%%)`, i.e. the engine learns per-game mouse-to-angle calibration from a short deliberate mouse move. A `Lag %uf` read-out suggests a smoothed latency estimate. The only readable rotation code is OptiScaler's embedded reprojection HLSL (next section), selected by `LateLatch` / `DirectionCache`; it uses a CPU-maintained running mouse total and builds a single rotation per frame in a 1-thread compute pass right before reprojection. That this same shader drives AMDNR's native engine is **not established**.

### 5. Warp image pipeline — release claims vs. what can be verified

Release notes claim: "GPU Late-Latch mouse reprojection, 5-tap Catmull-Rom sharpness, Temporal Background History Recovery, Depth-Aware Background-Only Pyramid Inpainting (zero foreground bleed, zero dark border seam), and Exact Differential HUD Lock (SDR / HDR10 / FP16 scRGB)". The binary corroborates only the vocabulary (`Ultra (Temporal + Depth Pyramid)`, `Debug (Zone Overlay)`, `5-tap Catmull-Rom sharpness`, `HUD lock`). No HLSL attributable to the Frame Warp engine appears in the plaintext dump: the dump's `Catmull` and `Inpaint` hits belong to other features (FSR frame-generation optical-flow `rw_inpainting_pyramid` resources, neural-rendering periphery), and searches for Frame Warp history-recovery/HUD-lock code found nothing. The engine's passes are presumably compiled DXIL or stored encoded, so the math cannot be checked.

### 6. HUD and UI

Inputs exist for both paths: NGX supplies `Latewarp.HudlessColor`, `Latewarp.NoWarpMask`, `Latewarp.UIColorAlpha`, `Latewarp.UsePremultiplyUIAlpha`; the built-in path receives Streamline HUD-less colour/depth and ships `[OptiFG]` HUD-fix keys (`OptiScaler.ini:98-128`). The claimed "Exact Differential HUD Lock" in SDR/HDR10/scRGB has no inspectable implementation in the clone or string dump.

### 7. GPU resource lifetime guards

Three log strings show the engine fences its Present-side resources and refuses to free them early:

- `…RetirePresentResources [AMDNR-FRAMEWARP] GPU retirement timed out; keeping Present resources alive to prevent GPU UAF`
- `…RetirePresentResources … Queue fence signal failed during retirement; refusing to destroy GPU resources`
- `@ 38,458,352`: `DlssNr::FrameWarp::RenderPresent [AMDNR-FRAMEWARP] CommandQueue::Signal failed after ExecuteCommandLists; halting Present warp until drain`

Combined with `Deferred-retired feature handle` in `ReleaseNgxFeature`, this indicates deferred destruction gated on a queue fence, with warp disabled until the GPU drains on failure. Behaviour is only visible from these strings.

### 8. No NVIDIA runtime, no redistribution of NVIDIA code

The engine is AMDNR's own code inside a GPL-3.0 OptiScaler fork; the release archive contains no `nvngx_latewarp.dll`. `OptiScaler.dll` does import `NvAPI_D3D_QueryLateLatchSupport`, `NvAPI_D3D_CreateLateLatchObject` and `NvAPI_D3D12_SetCreateCommandQueueLowLatencyHint` (name strings @ ~39,074,647); whether those are used only by OptiScaler's NVIDIA path or also by Frame Warp is not verified. `Licenses/AMDNR_NOTICE.txt` covers upstream components and the launcher exception.

## Code-level notes on the warp/reprojection math and pipeline

Readable code in the binary: a plaintext HLSL block at **`OptiScaler.dll` @ 38,878,508–38,880,863** (first shader) and `@ 38,880,865+` (second pass constant buffer). It matches `[Reprojection]` INI keys and options (`FillMode`, `DepthCutoff`, `CutoffExpandPx`, `ParallaxScale`, `CameraDelta`, `CacheSize`, `PrevViewX/Y/Z`, `OrbitPivotDepth`, `FakeFrame // need to provide fakePresent`, `ShowStaticElements`), and is structurally OptiScaler's reprojection shader rather than the `DlssNr::FrameWarp` engine. Offsets are given per line; text is verbatim from the string dump, which keeps only runs of four or more printable characters, so single-character lines such as braces are not shown.

```hlsl
// @ 38,878,861 .. 38,879,036  (within cbuffer Params)
float4 Calibration; // yawFromX, yawFromY, pitchFromX, pitchFromY
float PixelAngle;
float YawSign;
float PitchSign;
uint LateLatch;
int2 MouseDelta;
int2 SimStartMouse;

// @ 38,879,064 .. 38,879,206
// Running mouse total, written by the CPU on every mouse event
cbuffer LiveInput : register(b1)
    int2 LiveMouse;
    int2 _LivePad;
RWStructuredBuffer<float4> Latched : register(u3);

// @ 38,879,713 .. 38,880,063
// Late latch pass, runs right before the reprojection so that it can use the newest mouse data
// that has reached the GPU, and builds the rotation once so the whole image uses the same value
[numthreads(1, 1, 1)]
void CSMain(uint3 dispatchThreadID : SV_DispatchThreadID)
    // int subtraction wraps around just like the running total on the CPU
    int2 delta = LateLatch != 0 ? LiveMouse - SimStartMouse : MouseDelta;

// @ 38,880,138 .. 38,880,565
    float2 mouse = float2(delta) * PixelAngle;
    float yaw = mouse.x * Calibration.x + mouse.y * Calibration.y;
    float pitch = mouse.x * Calibration.z + mouse.y * Calibration.w;
    float3x3 viewToWorld = float3x3(CameraRight.xyz, CameraUp.xyz, CameraForward.xyz);
    float3x3 rotPitch = RotationNormal(CameraRight.xyz, pitch * PitchSign);
    float3x3 rotYaw = RotationNormal(float3(0.0f, 0.0f, 1.0f), yaw * YawSign);
    float3x3 rotation = mul(mul(mul(viewToWorld, rotPitch), rotYaw), transpose(viewToWorld));

// @ 38,880,660 .. 38,880,792
    Latched[0] = float4(rotation[0], 0.0f);
    Latched[1] = float4(rotation[1], 0.0f);
    Latched[2] = float4(rotation[2], 0.0f);
    Latched[3] = float4(float2(delta), 0.0f, 0.0f); // for debugging
```

Notes on what this does (reading the code, not a runtime test):

- `RotationNormal` is "Same as XMMatrixRotationNormal, row vector convention" (@ 38,879,258), i.e. Rodrigues' formula via `sincos`.
- **One rotation per frame, computed on the GPU at the last moment.** The 1-thread pass reads the CPU's running mouse *total* (`LiveMouse`) from a constant buffer and subtracts the simulated-frame start (`SimStartMouse`), so the warp uses the newest mouse sample that reached the GPU rather than the sample the game simulated with. Signed 32-bit wrap-around is explicitly relied on.
- **Camera-space composition.** Pitch rotates about the camera's own right vector; yaw rotates about world Z; the two are conjugated into view space by `viewToWorld * rotPitch * rotYaw * transpose(viewToWorld)`, giving a 3×3 rotation written as three `float4` rows to a structured buffer, plus the raw `delta` in `Latched[3]` for debugging.
- **Calibration.** `Calibration` is four gains (yaw from mouse X/Y, pitch from mouse X/Y) and `PixelAngle` scales counts to radians; off-axis terms allow a yawed camera basis. Sign and invert flags are separate. This matches the menu's "Recalibrate mouse" / "Auto-calibrating" strings.
- **Second pass inputs** (@ 38,880,865+): current and previous view orientation (`PrevViewX/Y/Z`), camera translation since the previous rendered frame (`PrevViewMove`), `MvToUv`, depth pyramid size (`DepthWidth/Height`), an orbit pivot depth for third-person cameras, a static-element cache (`CacheSize`, `CacheReset`, `CacheDecay`, `CacheMaxDistance`), `UiDiffThreshold`, `EdgeMode`, `ShowStaticElements`, `InvertedDepth`. These are OptiScaler reprojection options, not the Frame Warp engine's inputs.

What is **not** readable: the native engine's reprojection/inpainting/HUD-lock shaders; whether it reuses `Latched` or builds rotations from `PrevRenderedViewToClipMatrix`/`PrevRenderedWorldToViewMatrix` directly; its sampling kernel or history-recovery logic.

## Bugs found in the repository

| Severity | Count | IDs |
|---|---|---|
| Critical | 0 | — |
| Major | 3 | FW-01, FW-02, FW-03 |
| Minor | 4 | FW-04, FW-05, FW-06, FW-07 |
| Latent | 0 | — |

Only verified findings are listed. Every one is in documentation, licensing or packaging; none is in the Frame Warp engine (no source published). None of these bugs can be "copied" into our add-on because none is product code.

### FW-01 — GPL-3.0 binaries shipped without corresponding source or a valid offer (Major)

- **Where:** `README.md:143`; `Licenses/AMDNR_NOTICE.txt:365`; shipped `SOURCE-AVAILABILITY.txt:13-22` inside `AMDNR-v0.3.5.8.32.zip`.
- **Excerpt:** "> **Source Code Release:** Public source code publication is scheduled for **`v0.3.6`**." (`README.md:143`) / "AMDNR's source code will be published on GitHub with AMDNR 0.5.0." (`AMDNR_NOTICE.txt:365`) / "For GPL-3.0 corresponding source inquiries covering the distributed GPL-covered … No Source.zip is claimed as attached to this package." (`SOURCE-AVAILABILITY.txt:13,22`)
- **Why it is a bug:** the release ships a 41.8 MB modified OptiScaler (GPL-3.0 per `NOTICE:9-11`) and the shipped notice offers only "open an issue" plus a source stage "retained by the project" for version .24. The repo holds no product source at HEAD, and two pages quote two different future versions. As written this looks short of GPL-3.0 §6 (not a legal opinion). Affects every downloader of .32.
- **Fix:** publish the corresponding source for the shipped binary (or a §6-compliant written offer naming that same release) and make README, NOTICE and `SOURCE-AVAILABILITY.txt` agree on one version.
- **Copyable to our add-on?** No (legal/packaging); but if we ever reuse OptiScaler code, GPL-3.0 obligations follow.

### FW-02 — Launcher source directory promised by the notice does not exist (Major)

- **Where:** `Licenses/AMDNR_NOTICE.txt:371-374`; repo tree shows `Launcher/` contains only `manifest.json` (line 1 `AMDNR-MANIFEST-AESGCM-V1`, line 2 a 67,380-character ciphertext).
- **Excerpt:** "The AMDNR Launcher's source is in Launcher/OpenSource/ of AMDNR's GitHub / repository. It is NOT covered by the repository's GPL-3.0 LICENSE … See Launcher/OpenSource/LICENSE.txt."
- **Why it is a bug:** neither `Launcher/OpenSource/` nor that `LICENSE.txt` exists at HEAD, and `README.md:136-143` does not list it either. The claim is unfulfilled.
- **Fix:** add `Launcher/OpenSource/` with its licence, or state where the launcher source actually is.
- **Copyable?** No.

### FW-03 — The .32 archive ships stale documentation and no Frame Warp docs (Major)

- **Where (inside `AMDNR-v0.3.5.8.32.zip`):** `README.md:1`, `CHANGELOG.md:1`, `DISCORD-ANNOUNCEMENT.md:1`, `SOURCE-AVAILABILITY.txt:1,21-22`, `KNOWN-ISSUES.md:3` (identical to `KNOWN-LIMITS.md`). Repo: `CHANGELOG.md` and `docs/FAQ.md` have no Frame Warp / Latewarp entry at HEAD.
- **Excerpt:** "AMDNR 0.3.5.8.24 source availability and upstream notices" (`SOURCE-AVAILABILITY.txt:1`) / "AMDNR 0.3.5.8.25 and Launcher 0.3.5.112 deliver major stability, GPU spoofing, runtime, and UI upgrades…" (`README.md:3`) / "The version string is now 0.3.5.8R14." (`KNOWN-ISSUES.md:3`)
- **Why it is a bug:** the archive labelled .32 carries docs for .24/.25/R14, none mentioning the headline Frame Warp feature, its hardware/API requirements, limits, rollback or tuning. Users get no guidance and the bundled source notice names a different release's binaries.
- **Fix:** regenerate archive docs from the shipped release and add a Frame Warp section to CHANGELOG, FAQ, KNOWN-ISSUES and the repo README.
- **Copyable?** No.

### FW-04 — Host corresponding-source offer names a base commit that does not exist (Minor)

- **Where:** `docs/legal/anywhere-legacy-magpie-source/SOURCE-OFFER.md:17,22`; compare `Licenses/AMDNR_NOTICE.txt:301-302`.
- **Excerpt:** "| Base | `SAOG0721/Magpie` tag **`v0.6.8-experimental.1`**, commit **`06095c17c16923108645027503de1de2a119d02f`** |" / "Anyone can reproduce it: clone the fork, check out that commit, apply the three patches in order…"
- **Why it is a bug:** GitHub returns 422 for `06095c17…` in `SAOG0721/Magpie`; the tag `v0.6.8-experimental.1` resolves to `3841698348bfb246623d4acf791984c8b68a577b`, which is what `NOTICE:301-302` cites and what the patches actually apply to (raw files fetched at that SHA hash to all eight `index` pre-images in the three patches). The documented checkout fails for anyone trying to rebuild the host.
- **Fix:** replace the commit hash with `3841698348bfb246623d4acf791984c8b68a577b`.
- **Copyable?** No (host side project, not in our code path).

### FW-05 — Documented `patches\BuildOptions.props.user` is missing from the repo (Minor)

- **Where:** `SOURCE-OFFER.md:18-19,22-23`; directory `docs/legal/anywhere-legacy-magpie-source/` contains only `SOURCE-OFFER.md` and three `.patch` files.
- **Excerpt:** "| On top | the three patches in `patches\`, and nothing else |" / "| Build options | `patches\BuildOptions.props.user` (the fork's own `BuildOptions.props` defaults every `Enable*` to false; this file is what turns the shipped features on) |"
- **Why it is a bug:** the build options file the offer says is required to reproduce the shipped host is neither tracked in the repo nor beside the patches, so "apply the three patches and build" cannot turn the shipped features on. Not verified: whether it ships inside the separate host package `AMDNR-Anywhere-0.3.5.6.zip` (not downloaded).
- **Fix:** commit `patches\BuildOptions.props.user` or state exactly where it is published.
- **Copyable?** No.

### FW-06 — Notice points to a host package that is not attached to the release (Minor)

- **Where:** `Licenses/AMDNR_NOTICE.txt:299-300`; `Alpha0.3.5.8.32` asset list (GitHub API, checked 2026-12-28): `AMDNR-v0.3.5.8.32.zip`, `AMDNR-Launcher-0.3.5.144.exe`, `AMDNR-Mochi-0.1.1-component.zip`, `SHA256SUMS.txt`.
- **Excerpt:** "AMDNR publishes its own build of the host package on its GitHub releases / (AMDNR-Anywhere-0.3.5.6.zip for this release)."
- **Why it is a bug:** no `AMDNR-Anywhere-0.3.5.6.zip` (nor `Anywhere-host-source/`) is in the release assets or the repo, so the GPL corresponding-source path described in the notice (which also cites `Anywhere-host-source/` beside the host, `NOTICE:313-314`) is not reachable from this release. Also `NOTICE:303-308` lists four host fixes while `SOURCE-OFFER.md:7,18,25-41` describes three — suspected documentation mismatch, not confirmed which is right.
- **Fix:** attach the host package and its source bundle to the release, or correct the notice.
- **Copyable?** No.

### FW-07 — Shipped `OptiScaler.ini` and docs omit the Frame Warp keys (Minor)

- **Where:** shipped `OptiScaler.ini:87-95` (`[Reprojection]` lists only `FillMode`, `DepthCutoff`, `CutoffExpand`, `LateLatch`, `DirectionCache`, `ParallaxAuto`, `ParallaxScale`, `ThirdPersonDetection`); binary config-key strings @ 39,256,088–39,256,648 include `FrameWarp`, `NgxProviderEnabled`, `DrawAhead`, `AllowOnThisGame`, `MaxWarpDegrees`, `GunExclusionMeters`, `EdgeSoftness`.
- **Why it is a bug (UX):** the new feature cannot be enabled/disabled or tuned from the INI or any shipped doc; it is discoverable only through the in-game menu. (That these keys belong under `[Reprojection]` is inferred from string order in the binary, not confirmed.)
- **Fix:** emit the Frame Warp keys under `[Reprojection]` with documented defaults and ranges.
- **Copyable?** No.

### Systematic audit pass by category

| Category | Available code (3 Magpie patches; 38 files) | Frame Warp engine (no source) |
|---|---|---|
| Memory safety | **none found** — patch 0001 only adds a fallback font path; 0002 adds string comparison/logging; 0003 adds atomics and index bounds; no raw pointers added | **not auditable**; binary strings show fence-gated retirement ("keeping Present resources alive to prevent GPU UAF") but correctness cannot be verified |
| Concurrency | **none found** — patch 0003 adds an atomic `_stoppedByUser` set before state change notification and reads it synchronously; the auto-restart tally `_ShouldRearmAutoScale` runs on the UI dispatcher; briefly suspected "auto-restart resets the 3-retry cap" was **disproved**: auto-scale calls `_StartScaleImpl` with `force=true` (`src/Magpie/ScalingService.cpp:288` at base `38416983…`) and the patch resets the tally only when `!force` | **not auditable**; deferred feature retirement and "halt until drain" strings suggest deliberate GPU-lifetime handling only |
| Logic / math | **none found** — class-name normalisation reuses `ParseClassName` symmetrically; settle/rearm timers (100 ms settle, 400 ms cap, 10 s reset, max 3 rearms) are consistent with their comments | **not auditable**; only the OptiScaler reprojection HLSL is readable and it is internally consistent (int wrap-around subtraction, row-vector Rodrigues, conjugation) |
| Robustness / hooks | **none found** — 0001 degrades to ImGui default font and skips font-cache save; 0002 caps no-profile logging at 8; 0003 clears stop state only when the same source window is foreground again | **not auditable**; hook mechanics (how NGX feature 15 and Present are intercepted) are not visible from strings |
| Integration / build | **FW-01 to FW-07** above | **not auditable**; package-side observations (stale docs, missing source) are recorded under FW-01/03/06 |

Not bugs, noted for completeness: the tests added by patch 0002 hard-code a workspace path (`.tools/068-v4e-profile/…`); the `0.3.5.8.32` performance figures are unverified claims, not defects we can demonstrate.

## What transfers to our Frame Warp add-on and what does not

### Transfers (design validation and patterns, in priority order)

1. **One rotation per frame, computed late on the GPU from the newest mouse total.** Our add-on already runs a D3D12 compute warp on the 1050 Ti and hooks mouse input. The readable late-latch pass (`OptiScaler.dll` @ 38,878,508–38,880,863) is a compact reference to compare against our own camera-delta path: CPU keeps a running `int2` total per mouse event; shader does `delta = LiveMouse - SimStartMouse` (wrapping `int2`); yaw/pitch are `(mouse.x, mouse.y) · Calibration`; rotation is `viewToWorld * rotPitch(right) * rotYaw(world Z) * transpose(viewToWorld)`; the result is written once to a structured buffer used by the reprojection pass. Worth checking our shader uses the same convention (row-vector `XMMatrixRotationNormal`) and that our mouse total is maintained on the CPU rather than reconstructed from a simulated-frame delta. If our per-game camera calibration is manual, AMDNR's "move the mouse briefly" auto-calibration and per-axis gains are a useful UX model.
2. **Turn-only warping is the right default; inpainting is only needed when the camera translates.** "Temporal Background History Recovery" and "background-only depth-aware pyramid inpainting" are claims for the general case. Our measurements (every sampled window in Bright Memory was a pure turn, 0.0 cm/frame) mean our existing rotation-only path should stay the primary, cheap route; AMDNR's list of motion inputs (`PrevViewMove`, `MvToUv`, depth-pyramid size, orbit pivot depth, a decaying static-element cache) is a checklist of what a translation-capable warp would need if we ever extend past turns.
3. **NGX Latewarp parameter checklist as a requirements list.** The `Latewarp.*` names enumerate what a complete frame-warp provider needs: output/backbuffer and dimensions, depth (+ inverted flag), HUD-less colour, current and **previous-rendered** view-to-clip and world-to-view matrices, UI colour/alpha with premultiplied-alpha flag, a no-warp mask, and eval flags. Useful to audit our Streamline-fed add-on for equivalents (notably explicit previous-frame matrices and a UI mask rather than only our 50%-scale HUD-less gate-cell cover from build 16).
4. **Yield when frame generation is active.** AMDNR explicitly stands down ("Yielded while Frame Generation is active", "Yielded (FG Output = Reprojection)"). Our add-on runs alongside OptiScaler FSR 2.2 (an upscaler, not frame generation), so this is not a current conflict, but a guard that disables warp when FSR-FG / DLSS-G is active is the safe pattern; it is worth confirming our add-on has one.
5. **Fence-gated retirement of Present-side GPU resources.** Three strings describe keeping resources alive on retirement timeout, refusing to destroy them when the queue fence signal fails, and halting warp until the queue drains. Our latewarp path (warp compute → Present) should apply the same rule on swapchain resize, disable, or feature unload — especially relevant on a 1050 Ti where a stalled queue on a 2 GB/4 GB card turns a small bug into a crash.
6. **HUD-less plus UI-mask plus no-warp mask as the HUD strategy.** AMDNR accepts both a HUD-less colour target and explicit UI/no-warp masks, and advertises HDR (SDR/HDR10/scRGB) coverage. Our build 16's HUD-gate cover issue is the kind of thing these inputs are meant to avoid; the concept transfers, the implementation does not.

### Does not transfer

- **Any of the Frame Warp engine's actual code or shaders** — not in the repository (source promised later), not in plaintext in the binary. The Catmull-Rom sharpening, history recovery, inpainting and "Exact Differential HUD Lock" cannot be copied or benchmarked.
- **The embedded OptiScaler reprojection HLSL as drop-in code** — it reads as OptiScaler's reprojection pass (constant-buffer layout, `FakeFrame`, parallax cache), not AMDNR's native engine; and OptiScaler is GPL-3.0, so copying it into our add-on carries licence obligations. Use it as a reference only.
- **AMD-specific and adjacent machinery:** Adrenalin/Anti-Lag behaviour, RDNA 2–4 shader paths, FSR 4 / FSR-RR / XeSS / XeFG / DLSS-G-to-FSR3 conversion, Mochi/lmxxf/NeuralHub runtimes, the encrypted launcher and its manifest, the Magpie capture host and its patches, proxy-DLL deployment and OptiScaler hook framework.
- **The NGX provider wrapper itself** only matters for games calling NGX feature 15; it is not a route around NVIDIA's driver requirement for NVIDIA's own `nvngx_latewarp.dll`, and nothing in AMDNR makes that DLL run on Pascal. Running AMDNR itself on a GTX 1050 Ti is outside its supported hardware table and was not attempted.

## Open questions / not verified

- How the built-in Present mode obtains Streamline camera/depth (which `sl.interposer` entry points, tags, or hooks) — only the status string "Waiting for D3D12 Streamline camera/depth" is visible; we did not disassemble the binary.
- How games reach the NGX Feature 15 provider (hook of NGX queries vs. an export shim), and whether `Latewarp.NoWarpMask`/`Latewarp.UIColorAlpha` normally come from the game or are synthesised when absent.
- The native engine's shader math, sampling kernel, history-recovery/inpainting algorithm, HUD-lock algorithm, and whether it has a separate low-latency (Reflex sleep/marker) component. Not readable from the clone or the string dump.
- Whether the `NvAPI_D3D_*LateLatch*` and `NvAPI_D3D12_SetCreateCommandQueueLowLatencyHint` imports are used by Frame Warp or only by OptiScaler's NVIDIA paths.
- Whether the native engine consumes OptiScaler's `[Reprojection]` late-latch `Latched` buffer or its own rotation code (only KEY names overlap in the binary).
- Frame Warp's minimum AMD hardware/driver, behaviour together with OptiScaler upscaling and FSR/HUD-less low-resolution input (our 960×540 setup), and whether it works on older GCN/polaris-class AMD cards — the release notes give none of this.
- The performance claims (~0.28 ms at 1440p on RX 9070 XT) and "zero foreground bleed, zero dark border seam" were not reproduced (no AMD GPU here).
- Launcher internals: `Launcher/manifest.json` is AES-GCM ciphertext ("AMDNR-MANIFEST-AESGCM-V1"). A plain ASCII/UTF-16 string scan of `AMDNR-Launcher-0.3.5.144.exe` for Frame Warp, manifest, AES-GCM, OpenSource and source-offer terms returned no hits, which suggests the executable is packed or compressed — so the scan is inconclusive (not evidence of absence) and the launcher is not audited here.
- The `AMDNR-Anywhere-0.3.5.6.zip` host package and its `Anywhere-host-source/` bundle were not downloaded or checked; whether `BuildOptions.props.user` lives inside them is unknown.
- Whether the promised source release (v0.3.6 per README, 0.5.0 per NOTICE) has appeared: not as of clone HEAD `ebad448`, 2026-12-16.

## Sources

- Repository: <https://github.com/3zwr1/AMD-NR---OptiScaler> — clone HEAD `ebad44824d06bfd22fd45c4532cd96548f6827c7` (2026-12-16 09:34:23 +0300); earlier commits cited: `8c7c27c`, `c83e94f`, `05ac410`, `a77d7f0`, `0b1fba8`, `16b73f2`, `b45389f`.
- Files at HEAD: `README.md` (lines 7, 27, 68, 85-88, 96, 112, 119-122, 136-143), `CONTRIBUTING.md:14`, `CHANGELOG.md`, `docs/FAQ.md`, `SECURITY.md`, `Launcher/manifest.json`, `Licenses/AMDNR_NOTICE.txt` (lines 8-12, 297-319, 328-375), `docs/legal/anywhere-legacy-magpie-source/SOURCE-OFFER.md` (lines 7, 17-23, 25-41) and `patches/0001…`, `0002…`, `0003…`.
- Releases: <https://github.com/3zwr1/AMD-NR---OptiScaler/releases/tag/Alpha0.3.5.8.32> — GitHub API metadata: published 2026-12-15T12:09:42Z, updated 2026-12-15T22:11:51Z; assets `AMDNR-v0.3.5.8.32.zip` (451,275,821 bytes, created 22:07:23Z, updated 22:11:28Z), `AMDNR-Launcher-0.3.5.144.exe` (79,412,144 bytes), `AMDNR-Mochi-0.1.1-component.zip`, `SHA256SUMS.txt`. Release body quoted for the Frame Warp claims.
- Shipped artifact evidence: `AMDNR-v0.3.5.8.32.zip` → `OptiScaler.dll` (41,822,320 bytes; string offsets as cited), `OptiScaler.ini:87-95`, `README.md:1-3`, `CHANGELOG.md:1-3`, `DISCORD-ANNOUNCEMENT.md:1`, `SOURCE-AVAILABILITY.txt:1-22`, `KNOWN-ISSUES.md:1-3`, `GITHUB-DESCRIPTION.md`. The local dump of the DLL's strings (`dll-strings.txt`, printable ASCII ≥ 4 chars, `offset text`) stayed with the local session notes and is not included.
- Upstream Magpie fork: <https://github.com/SAOG0721/Magpie> — tag `v0.6.8-experimental.1` = `3841698348bfb246623d4acf791984c8b68a577b`; `GET /repos/SAOG0721/Magpie/commits/06095c17c16923108645027503de1de2a119d02f` → HTTP 422; raw files at `38416983…` (`src/Magpie/ScalingService.cpp`, `src/Magpie.Core/ScalingRuntime.cpp`, `src/Magpie.Core/SrcTracker.cpp`, `src/Magpie.Core/OverlayDrawer.cpp`, `src/Magpie/ProfileService.cpp` and headers) matched the patch pre-image hashes (`git hash-object`). <https://github.com/Blinue/Magpie>.
- Issue search (GitHub API): `framewarp`, `"frame warp"`, `"Native Frame Warp"` → 0 results; `reflex` → 3 unrelated issues (#72, #2, #35).
- Priority framing for our side: `docs/research/reflex2-latewarp-1050ti-research.md`, `docs/research/streamline-framewarp-research.md`.
