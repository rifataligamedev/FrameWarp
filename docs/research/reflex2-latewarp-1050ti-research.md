# Reflex 2 Frame Warp (`nvngx_latewarp.dll`) on the GTX 1050 Ti — research note

Date: 2026-12-27. Machine: NVIDIA GeForce GTX 1050 Ti (GP107, Pascal, compute capability 6.1 / `sm_61`), GeForce driver 582.66.

## Verdict

**Fundamentally blocked on this GPU.** NVIDIA's Frame Warp runtime (`nvngx_latewarp.dll`, NGX feature 15) is built for RTX-class cards (Turing and newer). On the GTX 1050 Ti it will not run through any supported path, and no practical hack was found that makes its GPU kernels execute:

- The runtime's own requirement check rejects Pascal's architecture (`0x130`) because the reported minimum is Turing (`0x160`).
- More importantly, the DLL ships CUDA kernels only for `sm_75`, `sm_86`, `sm_89` and `sm_120`. Those binaries cannot load on `sm_61`, and PTX cannot be JIT-compiled downward to an older architecture.
- Patching the support check only gets past the front door. Kernel creation/launch would still fail, so there is no path where a check bypass produces a working warp on the 1050 Ti.

This is about **using NVIDIA's DLL**, not about whether frame warping is possible on Pascal. This project already has its own D3D12 compute-shader warp for GPUs without Reflex 2 (`docs/gtx-software-warp.md`); that fallback remains the realistic option here.

## What was checked

### Local machine (read-only)

| Check | Result |
|---|---|
| `nvidia-smi` (name, driver, compute cap) | GTX 1050 Ti, 582.66, compute capability 6.1 |
| `NvAPI_GPU_GetArchInfo` via `nvapi64.dll` (32.0.15.8266) | `arch=0x130`, `impl=0x7` (GP107), `rev=0xA1` |
| `C:\ProgramData\NVIDIA\NGX\models\latewarp` | absent (NGX models present: dlss, dlssg, dlssd, dlisp, sl_sdk_0) |
| Driver-store files matching `*latewarp*` | none |
| `BrightMemoryInfinite` game folder | only `nvngx_dlss.dll`, `nvngx_dlssg.dll`, `sl.interposer.dll` (old versions); no Latewarp DLL |
| Project tree | no `nvngx_latewarp.dll` or NVAPI SDK files |

THE FINALS is not installed here, so the runtime DLL is not present on this machine in any form — consistent with it not being OTA-delivered to Pascal systems.

### NVIDIA primary sources

- **NGX requires an RTX GPU.** NGX Programming Guide §2.1, "Requirements": "NVIDIA RTX GPU (Quadro, Titan or GeForce)" — https://docs.nvidia.com/ngx/latest/programming-guide/index.html
- **Reflex 2 availability.** Launch article (Dec 9, 2026): "Reflex 2 is available on all GeForce RTX GPUs and RTX Spark systems" — https://www.nvidia.com/en-us/geforce/news/reflex-2-frame-warp-available-now-in-the-finals/ ; same wording in the THE FINALS guide — https://www.nvidia.com/en-us/geforce/news/reflex-2-the-finals-pc-latency-optimization-guide/
- **Architecture table.** The GeForce compare table lists "Reflex Frame Warp (Coming Soon)" as **Yes** for RTX 50/40/30/20 and **–** for GTX 16 and GTX 10 (Pascal) — https://www.nvidia.com/en-us/geforce/graphics-cards/compare.md . (The "Coming Soon" label is stale relative to the Dec 2026 launch, so treat the table as architecture-support evidence only.)
- **No public FrameWarp SDK yet.** The Reflex developer page still offers "Get Notified when Frame Warp is available for general integration"; the Reflex SDK download there covers Low Latency mode — https://developer.nvidia.com/performance-rendering-tools/reflex
- **NVAPI architecture IDs.** `NV_GPU_ARCHITECTURE_GP100 = 0x130`, `GV100 = 0x140`, `GV110 = 0x150`, `TU100 = 0x160`, `GA100 = 0x170`, `AD100 = 0x190`, `GB200 = 0x1B0` — https://docs.nvidia.com/nvapi/nvapi_8h_source.html ; `NvAPI_GPU_GetArchInfo` — https://docs.nvidia.com/nvapi/struct_n_v___g_p_u___a_r_c_h___i_n_f_o___v2.html
- **NGX feature is reserved/private.** Public NGX headers define `NVSDK_NGX_Feature_Reserved15 = 15`, the support bits (`CheckNotPresent=1`, `DriverVersionUnsupported=2`, `AdapterUnsupported=4`, `OSVersionBelowMinimumSupported=8`, `NotImplemented=16`), and `NVSDK_NGX_FeatureRequirement { FeatureSupported; MinHWArchitecture; MinOSVersion }`, where `MinHWArchitecture` uses `NV_GPU_ARCHITECTURE_ID` — https://github.com/NVIDIA/DLSS/blob/main/include/nvsdk_ngx_defs.h and https://github.com/NVIDIA/DLSS/blob/main/include/nvsdk_ngx.h . `NVSDK_NGX_GetFeatureRequirements` expects a physical adapter; `CreateFeature` can fail when the feature is unsupported on the current hardware.
- **Kernel launch API.** `NvAPI_D3D12_CreateCubinComputeShader(device, pCubin, size, ...)` / `NvAPI_D3D12_LaunchCubinShader(cmdList, hShader, grid..., pParams, paramSize)` take a cubin blob; there is no PTX-source parameter — https://docs.nvidia.com/nvapi/nvapi_8h.html
- **CUDA compatibility rules.**
  - "A cubin object generated for compute capability X.y will only execute on devices of compute capability X.z where z >= y." CUDA Programming Guide §1.3.4, https://docs.nvidia.com/cuda/cuda-programming-guide/01-introduction/cuda-platform.html
  - "PTX cannot be JIT compiled for compute capabilities lower than the PTX version. For example, PTX targeting compute_70 cannot be JIT compiled for a compute capability 5.x or 6.x GPU." NVIDIA Technical Blog, https://developer.nvidia.com/blog/understanding-ptx-the-assembly-language-of-cuda-gpu-computing/
  - "NVIDIA GPUs are not binary compatible between major compute capability versions." (both sources above)
- **Streamline.** Public Streamline has `kFeatureLatewarp = 6` (https://github.com/NVIDIA-RTX/Streamline/blob/main/include/sl_core_types.h, https://github.com/NVIDIA-RTX/Streamline_Sample/blob/main/src/NVWrapper.h) but no public `sl_latewarp.h`/plugin or Programming Guide (both 404). The sample's experimental `USE_SL=0` path needs a separate NVIDIA NGX FrameWarp SDK (`include`, `lib`) plus NVAPI R560+, and says Latewarp and DLSS-FG are mutually exclusive — https://github.com/NVIDIA-RTX/Streamline_Sample/blob/main/README.md . This is early-access material, not a route around the GPU requirement.

## Options and feasibility

| Option | Feasible on GTX 1050 Ti? | Why |
|---|---|---|
| Use the normal NGX/Streamline path | **No** — blocked by design | Adapter is `0x130` < `0x160`; NGX requires RTX; NVIDIA lists Pascal as not supported. |
| Patch `GetFeatureRequirements` / force `CreateFeature` with feature 15 | **No** — bypasses a check, not the kernel gap | The requirement check would pass, but no `sm_61` kernel exists to create or launch. Fails later with a driver/kernel error, or runs nothing. |
| Try another driver or DLL version | **No evidence it helps** | Every known runtime is RTX-targeted; no NVIDIA or community report of a Pascal build. A newer driver does not add kernels for an architecture the runtime was not built for. |
| Software adapter / WARP / d3d12on7 tricks | **No** | WARP is Microsoft's D3D12 software rasterizer; it cannot execute NVIDIA cubins or `NvAPI_D3D12_LaunchCubinShader`. NGX also requires a physical adapter. Even if something ran there, it would not be running on the 1050 Ti. |
| Extract the embedded PTX/fatbins and recompile for `sm_61` | **Not practically; not the DLL anymore** | The shipped targets are `sm_75`/`sm_86`/`sm_89`/`sm_120`; PTX at compute_75+ cannot be JIT-compiled for 6.x. Re-targeting needs NVIDIA's kernels rebuilt from source for Pascal — source is not published, the binaries are NVIDIA's, and a port would be a different, unauthorized program. |
| Call the kernels through another API/process (own D3D12 app, separate process, direct NvAPI) | **No** | Same cubin incompatibility; NvAPI takes cubin blobs, not PTX. The wrapper being a separate demo doesn't change what the DLL executes. |
| Use PureDark's 2025 demo or community bundles | **No Pascal evidence** | PureDark reported the reverse-engineered DLL ran on RTX 20-series; testers used RTX 5070 Ti / 2080 Ti / 3080 / 5090. No GTX 10-series success reported. Same runtime family and same architecture gate. |
| Use ReShade/Streamline add-ons wrapping the DLL (`JeanueOW/reflex2warp`, `xPoiler/Reshade-Asynchronous-Reprojection`, `larpcity/larp`) | **No** | They load `nvngx_latewarp.dll`; requirements list an NVIDIA RTX GPU (or their own non-NVIDIA fallback shader, which is not NVIDIA's DLL). |
| Use the project's own shader warp (`src/shaderwarp.*`, `docs/gtx-software-warp.md`) | **Yes — already the fallback** | A D3D12 compute-shader reprojection written in this project; runs on non-RTX GPUs. Different implementation, not NVIDIA's runtime. |

## Evidence quality: what is verified vs. reported vs. unknown

**Verified (NVIDIA primary docs, above):** NGX needs an RTX GPU; Reflex 2 is marketed for RTX GPUs and RTX Spark; Pascal/GTX 10 is excluded in NVIDIA's own table; feature 15 is reserved in public NGX headers; cubins are major-CC locked; PTX only JITs forward; NVAPI's cubin entry points accept cubins only.

**Third-party static analysis (not independently re-run here):** `chasmlol/reflex2-warp-lab` `docs/FINDINGS.md` analysed `nvngx_latewarp.dll` v310.7.0 (SHA-256 `4CD075C1602458F731480DB39C8C84965FB15C36E77C5ECC3304A6C199A893D2`, the same hash this project's `docs/manual-install.md` records) and reports:
- Feature-15 requirements routine at RVA `0x11CB0`: accepts only feature 15; `MinHWArchitecture = 0x160`; `MinOSVersion = "10.0.0"`; support bit 4 = adapter too old; no driver-version check in the DLL (section A8).
- GPU kernels shipped for `sm_75`, `sm_86`, `sm_89`, `sm_120` only (four kernels: scatter, resolve, composite, gather; section A), launched through `NvAPI_D3D12_LaunchCubinShader`.
- The repo's wrapper calls `GetFeatureRequirements` and returns early when `FeatureSupported != 0`; it does not offer a bypass.
- `sl.latewarp.dll` is Streamline plugin id 6 and not needed for a direct NGX call.

Note that this analysis is of the copies circulating from THE FINALS / ARC Raiders; it matches the local hash reference. I did not download or execute the DLL.

**Community/secondary reports:** PureDark reverse-engineered the DLL and demoed it, saying "even RTX 20 can run this demo" (https://www.patreon.com/PureDark/posts/reflex-2-demo-141812191); coverage tested RTX 5070 Ti / 2080 Ti (Tom's Hardware), RTX 3080 / 5090 (DSOGaming), and notes no Pascal result. `Davi-Emerick/OpenWarp` targets RTX 20/30 (`sm_75`/`sm_86`). `DavidS-Repo/WarpPulse` is a from-scratch reprojection with Pascal only as an untested generic tier. `theosw/theosrenderpipeline` runs Neural Rendering experiments on Pascal `sm_61` with a compatibility pack, but its Frame Warp mode uses its own TRP shader; the "NVIDIA Reflex 2" mode expects a compatible runtime supplied by the user and does not claim Pascal support. No report was found of `nvngx_latewarp.dll` itself running on GTX 10-series.

**Unknowns:** whether NVIDIA has any internal Pascal build; the exact failure code once a check is bypassed (predicted from the kernel list, not tested here); whether a future runtime version will change targets. As of 2026-12-27 none of this is public.

Why the check-bypass cannot work, in one paragraph: `CreateFeature` accepts feature 15 only after the architecture check, but the actual work is done by four embedded CUDA kernels shipped as `sm_75+` fatbins launched through NvAPI's cubin API. The driver will not load a `sm_75` cubin on `sm_61` (major compute capability differs), and the Pascal driver will not JIT PTX whose target is newer than the GPU. So bypassing `FeatureSupported != 0` only moves the error from "feature unsupported" to "kernel cannot be created/loaded".

A side note on GTX 16-series: NVIDIA's marketing table excludes GTX 16 even though those cards are Turing (`0x160`) and would meet the DLL's reported minimum architecture. That is product segmentation on top of the technical gate; it does not open a path for Pascal, which is a full major-ISA step behind Turing.

## Open question on the runtime's behaviour (does not affect the verdict)

NVIDIA's launch article describes Frame Warp as using prior-frame data with predictive in-painting of newly revealed areas. The `reflex2-warp-lab` runtime tests on an RTX 5090 report the opposite: four hand-written kernels, no memory of earlier frames, and no in-painting. This disagreement is worth watching as more independent testing appears, but it is orthogonal to the 1050 Ti question: either way, the shipped kernels do not target `sm_61`.

## What would change this verdict

1. **NVIDIA shipping Pascal-executable kernels in `nvngx_latewarp.dll`** — an `sm_61` cubin or forward-compatible PTX (compute_60 or lower) — and lowering `MinHWArchitecture` to `0x130`. Merely lowering the check is not enough.
2. **A public/authorized NVIDIA Frame Warp SDK or runtime that explicitly supports Pascal**, with a license permitting use on GTX 10-series.
3. **A reproducible, independently verified report of the actual `nvngx_latewarp.dll` warping frames on `sm_61`** (not a shader reimplementation, not a hybrid with DLSS-FG). None exists up to 2026-12-27.
4. A runtime reimplemented by NVIDIA on DirectX/HLSL compute or with a software fallback would be a different product and would no longer be the `nvngx_latewarp.dll` discussed here.

## Source list

NVIDIA:
- https://www.nvidia.com/en-us/geforce/news/reflex-2-frame-warp-available-now-in-the-finals/
- https://www.nvidia.com/en-us/geforce/news/reflex-2-the-finals-pc-latency-optimization-guide/
- https://www.nvidia.com/en-us/geforce/graphics-cards/compare.md
- https://developer.nvidia.com/performance-rendering-tools/reflex
- https://docs.nvidia.com/ngx/latest/programming-guide/index.html
- https://github.com/NVIDIA/DLSS/blob/main/include/nvsdk_ngx_defs.h
- https://github.com/NVIDIA/DLSS/blob/main/include/nvsdk_ngx.h
- https://docs.nvidia.com/nvapi/nvapi_8h.html and https://docs.nvidia.com/nvapi/nvapi_8h_source.html
- https://docs.nvidia.com/cuda/cuda-programming-guide/01-introduction/cuda-platform.html
- https://developer.nvidia.com/blog/understanding-ptx-the-assembly-language-of-cuda-gpu-computing/
- https://github.com/NVIDIA-RTX/Streamline_Sample/blob/main/README.md
- https://github.com/NVIDIA-RTX/Streamline/blob/main/include/sl_core_types.h

Third-party analysis / community:
- https://github.com/chasmlol/reflex2-warp-lab — `README.md`, `docs/FINDINGS.md`, `src/latewarp.cpp`, `src/latewarp.h`, `tools/fatbin.py`
- https://github.com/zeozeozeo/nvngx-latewarp-dll/releases/tag/v1 (public mirror of the DLL; not downloaded)
- https://github.com/tomk134/vodka-reflex2-framewarp-public
- https://www.patreon.com/PureDark/posts/reflex-2-demo-141812191 and https://www.patreon.com/PureDark/posts/first-unofficial-141675910
- https://www.tomshardware.com/pc-components/gpus/intrepid-modder-builds-frame-warp-demo-from-nvidia-reflex-2-binaries-tech-remains-mysteriously-shelved-despite-greatly-reducing-latency
- https://wccftech.com/unofficial-nvidia-reflex-2-tech-demo-reportedly-works-on-all-rtx-gpus-including/
- https://videocardz.com/newz/nvidia-finally-launches-reflex-2-after-23-months-supports-all-geforce-rtx-gpus
- https://github.com/Davi-Emerick/OpenWarp , https://github.com/JeanueOW/reflex2warp , https://github.com/xPoiler/Reshade-Asynchronous-Reprojection , https://github.com/theosw/theosrenderpipeline , https://github.com/DavidS-Repo/WarpPulse , https://github.com/larpcity/larp/blob/main/docs/agents/reflex2-framewarp.md
- https://www.dsogaming.com/news/first-nvidia-reflex-2-tech-demo-available-for-download/

Local project:
- `docs/gtx-software-warp.md` (own shader fallback), `docs/advanced.md`, `docs/manual-install.md` (runtime SHA-256)
