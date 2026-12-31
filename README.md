# FrameWarp

FrameWarp is a ReShade add-on that updates the game's picture with the player's most recent mouse or controller
input just before display, so camera turns feel faster even when the game renders at a lower frame rate. Clicks,
movement and the game simulation still run on the game's schedule.

This repository is a **fork** of [chasmlol/reflex2-framewarp-reshade](https://github.com/chasmlol/reflex2-framewarp-reshade)
(upstream v0.6.0, MIT licence). Upstream FrameWarp uses **NVIDIA Reflex 2 Frame Warp** (`nvngx_latewarp.dll`)
and was built for Cyberpunk 2077 on RTX cards: NVIDIA's runtime is RTX-only, and the game has to hand its camera
and depth to Streamline. This fork keeps that path and adds independent work so the same idea runs on Pascal
cards (developed on a GeForce GTX 1050 Ti) and in games the NVIDIA runtime cannot reach.

| Warp path | How it works | Needs |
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
  interval rather than in bursts; the setting is the upper limit (on a 144 Hz screen, 60 comes to every third
  refresh, 48 a second). The pacing is checked offline only; its in-game timing has not been measured yet.
- **Raw mouse input takeover** - for games that read the mouse in batches through `GetRawInputBuffer` (Unity
  games such as ULTRAKILL): the add-on hooks `GetRawInputData`, `GetRawInputBuffer` and
  `RegisterRawInputDevices`, keeps the reports, and hands them back to the game in the same order it reads them,
  so it knows which report each frame's camera was drawn from.
- **Streamline 1.x hook** (`src/sl1hook.cpp`) - patches the `sl.interposer.dll` exports with Microsoft Detours
  (bundled in `third_party/detours/`), chained on top of any other mod's hooks such as OptiScaler's, so cameras,
  depth and layer tags from a Streamline 1.x game reach the add-on. Hooks that are placed stay placed; if an
  essential one (`slSetConstants`, `slSetTag`, `slEvaluateFeature`) is missing, the game is treated as one
  without Streamline and the missing ones are tried again about once a second.

The software warp's limits are stated plainly in the docs: HUD parts that are see-through or anti-aliased over a
moving scene are not held, pixels revealed at the screen edge keep the nearest edge colour (or smear with **Edge
blur**), moving objects ghost, and the fallback needs a game that turns the view with the mouse and draws its HUD
in the same place from frame to frame. A BGRA swap chain (`B8G8R8A8_UNORM` or `_SRGB`) is warped too: two
small bridge passes carry the buffer's texels into and out of the add-on's RGBA pictures, with sRGB values left
as stored; that path has been tested on WARP only, not yet in a game.

### Where to read more

- [Software warp: games without Streamline and GPUs without Reflex 2](docs/gtx-software-warp.md) - what the
  fallback does, its limits, the `ReShade.log` lines that say which path is in use, and the offline tests.
- [Plan: FrameWarp for games with upscaling / frame generation](docs/plan-upscaler-games.md) - what was verified
  about Bright Memory: Infinite and Streamline 1.5 (a dated proposal; the 1.x hook now lives in `src/sl1hook.*`).
- [Plan: session diagnostics](docs/plan-session-diagnostics.md) - the proposed opt-in record (a per-picture
  hand-over timeline, cadence and stall counts, not-shown reason codes, card state, incident snapshots,
  markers) that lets a play session be described accurately afterwards; a dated plan, not implemented yet.
- [docs/research/](docs/research/) - dated research notes: Streamline 1.x Frame Warp on a GTX 1050 Ti, whether
  `nvngx_latewarp.dll` can run on Pascal, mouse-look smoothness at 30 fps, and Reflex 2 / OptiScaler on AMD.
- [docs/log-report-2026-12-26.md](docs/log-report-2026-12-26.md) - analysis of one ULTRAKILL session log.
- [Advanced settings and technical notes](docs/advanced.md) and [AGENTS.md](AGENTS.md) - settings details and a
  map of the repository for contributors.

## Getting this fork

This fork has **no GitHub Releases of its own yet**. Its builds are numbered from 0.5: the tree tagged
`v0.5` is the 0.5 build, and the tree tagged `v1.0-beta` is the **1.0 beta** build (source only, no add-on
binary attached). It is labelled beta, not a final 1.0, because it has not yet passed the gameplay checks in
[docs/plan-v1.0.md](docs/plan-v1.0.md). The download links in
[the upstream README](#upstream-readme-cyberpunk-2077-and-nvidia-reflex-2-v060) below point to the upstream
v0.6.0 downloads (Cyberpunk 2077 / RTX) and do **not** include this fork's software-warp or Streamline 1.x work.

- **Prebuilt add-on:** GitHub Actions runs `.github/workflows/build.yml` on every push (software warp maths
  check, `build.bat`, offline tests). On GitHub open **Actions -> Build add-on**, pick the latest successful
  run and download **FrameWarp-addon64** from its **Artifacts** section; the ZIP contains `FrameWarp.addon64`.
  Put it next to ReShade's `dxgi.dll` and the game's executable.
- **Build yourself:** Windows 10/11 x64, Visual Studio 2022 or newer (or its Build Tools) with "Desktop
  development with C++", Git with Git LFS, and Python 3 on PATH for the test script. Run `build.bat`, then
  `tests\run.bat`; both fetch the ReShade, ImGui and Streamline NGX headers and import library into `deps/`
  first. The add-on is written to `build\FrameWarp.addon64`. See [AGENTS.md](AGENTS.md) for the build table.

In `ReShade.log`, one of these lines says which warp path was used:

- `Frame Warp: NGX initialised for the add-on` - NVIDIA's runtime was used (RTX card);
- `Frame Warp: shader warp ready (compute shader; no NVIDIA runtime needed)` - the software warp is in use;
- `Frame Warp: neither NVIDIA's runtime nor the shader warp is usable here: ...` - with the reason.

The offline tests cover the logic (calibration on turning scenes, the HUD mark rule, the renormalised bicubic
resample, the warp maths, camera tracking, the limiter, latency); they run on D3D12 WARP without a GPU. A passing
offline test proves logic, not in-game behaviour.

---

## Upstream README: Cyberpunk 2077 and NVIDIA Reflex 2 (v0.6.0)

The text below is the upstream project's README for v0.6.0, kept for reference. It describes the RTX /
Cyberpunk 2077 path only; release links go to `chasmlol/reflex2-framewarp-reshade`, the installer and Discord
belong to upstream, and this fork's settings defaults can differ (for example **Extra frames** starts at 60 fps
here; see `src/framewarp.cpp` and [AGENTS.md](AGENTS.md)).

FrameWarp is a ReShade add-on that uses NVIDIA Reflex 2 Frame Warp to update your view with recent mouse or controller input just before display. Camera turns can feel faster even when the game renders at a lower frame rate. Clicks, movement and the game simulation still run on the game's schedule.

**[Download v0.6.0](https://github.com/chasmlol/reflex2-framewarp-reshade/releases/tag/v0.6.0)** · [Manual install](docs/manual-install.md) · [Settings](#settings) · [Troubleshooting](#troubleshooting) · [Discord](https://discord.gg/zd5C6dv3y)

> **Enable DLSS and DLSS Frame Generation in Cyberpunk's graphics settings.** The separate **Frame generation** checkbox in ReShade is optional. [Why are there two switches?](#first-launch)

### Install or update

Use Windows 10 or 11 x64, a GeForce RTX GPU with DLSS Frame Generation available in Cyberpunk, and ReShade with **full add-on support**. Tested on Cyberpunk 2077 PC 2.51 (Steam `3.0.5832351`) with ReShade 6.8.0. Game updates can affect camera and HUD support.

Close Cyberpunk and choose **one** download.

| Download | Best for |
|---|---|
| [FrameWarp-Setup.exe](https://github.com/chasmlol/reflex2-framewarp-reshade/releases/download/v0.6.0/FrameWarp-Setup.exe) | **Easy install or update.** Finds Cyberpunk and installs missing dependencies. Launch your game normally afterwards. |
| [FrameWarp-v0.6.0.zip](https://github.com/chasmlol/reflex2-framewarp-reshade/releases/download/v0.6.0/FrameWarp-v0.6.0.zip) | **Manual install.** Includes the add-on, [instructions](docs/manual-install.md) and optional download scripts. |
| [FrameWarp.addon64](https://github.com/chasmlol/reflex2-framewarp-reshade/releases/download/v0.6.0/FrameWarp.addon64) | **Manual update.** If the dependencies are already installed, replace only this file in `Cyberpunk 2077\bin\x64`. |

#### Using setup

1. Run the unsigned Windows installer. Check the game folder or browse to `bin\x64\Cyberpunk2077.exe`.
2. Select **Install FrameWarp** or **Update FrameWarp**. Leave existing files in place. Setup keeps your settings and skips Steam sign-in when it verifies `nvngx_latewarp.dll` in the game folder.
3. If the runtime is missing, setup can reuse a copy from THE FINALS or **Use a local NVIDIA file**. Otherwise add [THE FINALS](https://store.steampowered.com/app/2073850/) to your Steam library for free. Scan the QR code with Steam Guard and approve the DepotDownloader sign-in you started. Only the runtime file is requested from the game.

Setup includes FrameWarp, checks GitHub for updates and verifies file hashes. It fetches ReShade 6.8.0, Microsoft's x64 shader compiler files and [DepotDownloader](https://github.com/SteamRE/DepotDownloader) as needed. If it flags an existing graphics mod, check which files that mod needs before replacing anything. You can use the [manual route](docs/manual-install.md) with a compatible ReShade installation.

### First launch

1. In **Cyberpunk → Settings → Graphics**, turn on **DLSS** (DLAA works too) and **DLSS Frame Generation**. FrameWarp uses DLSS for depth and the game's Frame Generation setting to receive the scene without the HUD.
2. Load a save. Open **Home → Add-ons → Frame Warp**. Leave **Frame generation** unchecked for warp alone, or check it and choose a **Multiplier** to display generated frames too.
3. Close the menu and pan past a nearby object. Press **F10** to compare Frame Warp on and off. Your base FPS cap stays in effect either way.

### Settings

Fresh installs use the defaults below. Updates keep saved choices in `ReShade.ini` and the existing FrameWarp text files.

| Setting | Default | What to change |
|---|---|---|
| Frame Warp | On | Press **F10** to toggle during play. |
| Frame generation | Off | Enable to warp generated frames. Available multipliers depend on your GPU and game files. |
| Frame generation timing | Original | If you see outlines, ghosting or judder when turning with frame generation, try [Spaced](#frame-generation-timing). |
| Base FPS cap | Off | Limit real frames before generation. [Choosing a cap](#base-fps-cap) |
| Draw ahead | 0.70 | **Page Up / Page Down** adjust prediction by 0.10 for all cameras. Lower it if the view overshoots when you stop. |
| Input delay | 0 ms | Increase to reduce edge smearing at the cost of a slower mouse turn. |
| Edge blur | Off | Soften the exposed strip at the edge of the screen. |
| Controller | On | Follow the game's right-stick turn rate when the look code is available. |
| Movement | Off | Include first-person position changes on real frames. |
| Extra frames | Off | Reuse the latest frame with updated aim. [Restrictions and overlay conflicts](docs/advanced.md#extra-frames) |
| Counters | Small on, big off | Under **Advanced**, use **Hide the small counters** and **Big fps and latency** independently. Both checkboxes start unchecked. |

#### Frame generation timing

With **Frame generation** checked, look below **Multiplier**. **Original** spaces input samples across pictures delivered together. **Spaced** reads input as each picture arrives. At 2×, it also tracks the halfway camera position when frame markers shift. You choose the mode and ReShade remembers it. GPU model and HDR never select it automatically.

If Original feels smooth, leave it there. To compare, stand still and pan past a high-contrast object in the centre of the screen. Switch modes in the same scene. Spaced helped on a reported RTX 4090 Laptop setup at 2×, though some uneven pacing remained. Combining FrameWarp with frame generation is experimental.

#### Base FPS cap

Disable Cyberpunk's Maximum FPS setting and other limits such as RTSS or a driver cap for this game. Tick **Base FPS cap**, enter **Base FPS** and press Enter. Valid rates run from 10 to 500, including fractional values like 59.94.

**80 base FPS at fixed 4×** allows up to 320 displayed FPS. Choose a base rate your PC can sustain. Leave the cap off with Dynamic Multi Frame Generation. [How the limiter works](docs/base-fps.md)

#### Latency counter

Pan continuously and toggle **F10**. **Turn latency** estimates the time from mouse reports to a matching display refresh. **Turn to GPU** ends earlier, at GPU completion, when display timestamps are unavailable. Compare readings with the same label. Dashes mean there are too few recent samples.

The big counter shows Frame Warp ON or OFF and the requested input delay. The reading already includes the delay applied to the picture. It excludes mouse hardware and monitor response. [Measurement details](docs/advanced.md#latency)

### Troubleshooting

| Symptom | Try this |
|---|---|
| Frame Warp is missing from ReShade | Check for the full add-on build and `FrameWarp.addon64` beside `Cyberpunk2077.exe`. |
| F10 makes no visible difference | Check both **in-game** graphics switches, close the ReShade menu and test while turning in gameplay. |
| Bright outlines or trails around objects | Compare with **Frame generation** off in ReShade, then try **Spaced** with it on. Keep the in-game switch on. |
| Smearing at the screen edges | Fast turns expose areas outside the rendered picture. Try a higher base FPS or adjust Draw ahead, Input delay or Edge blur. |
| Hands or held items jitter | Check **Advanced → Gun held still** and any `framewarp-gun.txt` override. The default first-person exclusion is 0.75 m. |
| HUD or minimap moves with the scene | Check for `dxcompiler.dll` and `dxil.dll` and look for HUD messages in `ReShade.log`. [HDR and RenoDX](#hdr-and-renodx) |
| Extra frames stay off | Disable ReShade's Frame generation option and close the menu. RTSS and OBS Game Capture can also block Extra frames. |

#### HDR and RenoDX

v0.6.0 improves HUD separation for HDR10 PQ, including FP16 scene and HUD textures seen with RenoDX. This works with either timing mode. Regular Cyberpunk RenoDX is optional. Setup leaves it alone.

**Crash on startup with RenoDX DLSS 5 v10.8.0?** Close the game and move `renodx-dlss5.addon64` outside the game folder to confirm the cause. Leave `renodx-cp2077.addon64` in place. Turning off the DLSS 5 effect alone may still allow the startup crash.

If that fixes startup and you want to keep DLSS 5, restore the file with the game closed and place [00-FrameWarp-NGX-Compat.addon64](https://github.com/chasmlol/reflex2-framewarp-reshade/releases/download/v0.6.0/00-FrameWarp-NGX-Compat.addon64) beside it in `bin\x64`. Keep the filename. This **optional, experimental** helper keeps three already-loaded NVIDIA libraries in memory until game exit. It allowed startup on one affected system. [Checks and removal](docs/advanced.md#dlss-5-startup-helper)

Skip the helper if the game already starts. Neither setup nor the manual ZIP installs it. FrameWarp doesn't include RenoDX or DLSS 5.

### Uninstall

Close the game. Run setup and choose **Uninstall** for a managed installation. For a manual install, remove `FrameWarp.addon64`. Remove the optional helper separately if you added it. Keep shared DLLs that other mods use. Settings remain available for reinstalling.

### Help and development

[Discord](https://discord.gg/zd5C6dv3y) · [Report an issue](https://github.com/chasmlol/reflex2-framewarp-reshade/issues) · [Advanced settings and building from source](docs/advanced.md) · [Installer development](installer/README.md)

For bug reports, include the game version, GPU, driver, base FPS, multiplier, timing mode, HDR setting and relevant `[Frame Warp]` lines from `bin\x64\ReShade.log`. Review logs for personal paths before sharing.

**Single-player Cyberpunk 2077 only.** FrameWarp hooks game functions and modifies HUD shaders in memory. Never load it into an anti-cheat or online game, including THE FINALS.

[MIT licence](LICENSE) for this project's code. The NVIDIA runtime is obtained separately. This project is independent of NVIDIA, Embark Studios, CD PROJEKT RED and ReShade.
