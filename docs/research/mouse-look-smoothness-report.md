# Making mouse-look feel smooth at 30 fps — options report

*Bright Memory: Infinite on a GTX 1050 Ti (4 GB) · 1080p · 60 Hz display · Frame Warp add-on (build 7) · 27 Dec 2026*
*Nothing in this report has been applied. It is a survey of the options and what each would take.*

---

## 1. What we have, in plain numbers

| Fact | Number | Where it comes from |
|---|---|---|
| Display | 1920x1080, **60 Hz** | Windows reports it |
| Game's own frame rate while playing | **30 a second** (33 ms a frame) | Session 8 `ReShade.log`: "Frame Warp on: 30 frames a second" in every window |
| What Frame Warp fixes | the **lag**: each frame is bent to match the mouse position at the moment it is shown (mouse motion used was 0.4–1.8 ms newer than the frame's own) | Session 8 log |
| What Frame Warp does **not** change | the **cadence**: new pictures still arrive 30 times a second | Session 8 log |
| OptiScaler | FSR 2.2.1 upscaling; frame generation configured but **did not start** ("Can't init FG Feature or invalid FGOutput setting") | `OptiScaler.ini`, `OptiScaler.log` |
| Add-on's "Extra frames" layer | built and working (turned off: `ExtraFps=0`); in session 8 it showed 43–61 warped frames a second when asked for 64–164 | Session 8 log |

**The one-sentence diagnosis:** the game hands over a new camera 30 times a second, so the view can only *change* 30 times a second. The warp moves each picture to where the mouse is, but it is the same 30 pictures. That is the "not smooth, not 60" feeling — and it is also why fixing the *camera* only (not the whole game) is the right target.

---

## 2. How others solve "smooth view from a slow render" — three families

Source: Blur Busters' overview of frame generation terms; Meta's ATW write-up; Valve's SteamVR Motion Smoothing; Digital Foundry on Lossless Scaling and FSR 3.

| Family | How it makes an in-between picture | Lag cost | Examples |
|---|---|---|---|
| **Extrapolation / reprojection** ("timewarp") | Take the newest rendered frame and **warp it to where the camera is now** (mouse pose). No future frame needed. | None on the camera — the picture follows *today's* input | VR: Oculus Asynchronous Timewarp, SteamVR motion smoothing, PSVR reprojection; **our extra-frames layer** |
| **Interpolation** ("frame generation") | Hold the newest frame back, render the next one too, then **guess the frame between** from motion data | Adds about one frame or more of lag | DLSS 3 FG, FSR 3 FG, Lossless Scaling (LSFG), TV motion smoothing |
| **Render faster** | Simply let the game make more real frames: lower resolution, lower settings, faster GPU | None (it goes down) | lowering settings, FSR Performance mode |

Two facts from that research that matter for us:

- **Extrapolation is the only one that does not add mouse lag.** Meta: timewarp exists to "correct for head motion that occurred after the scene was rendered and thereby reduce the perceived latency". SteamVR's Motion Smoothing does the same for a headset at half rate (45 rendered → 90 shown).
- **Extrapolation cannot move animated objects correctly.** Meta: animated objects become "effectively frozen in time" in warped frames — they show doubled images. Interpolation (the second family) does handle them, at the cost of lag.
- Digital Foundry measured FSR 3 frame generation adding about **+10 ms** of input lag, and DLSS 3 FG +11–20 ms in TechSpot's tests. That is the wrong direction for mouse feel; extrapolation is the right direction.

**So the design we already have (extrapolate the camera at 60 Hz) is the textbook answer for "smooth mouse, 30 fps game".** The interesting work is in making it live up to that.

---

## 3. The options for us, from closest to farthest

### Option A — Turn on the add-on's own extra-frames layer and give it clean pacing  ★ the direct path

**What it is:** the add-on already builds a second window over the game, with its own swap chain. Between the game's 30 frames it re-shows the newest frame warped to the mouse, as fast as you ask (the "Extra frames (fps)" slider). Build 7 gives those frames the same HUD-less picture, HUD cover and gun mask as the game's own frames, so HUD and weapon stay pinned.

**What the session 8 log showed it can do on this card:** 61 frames a second shown when asked for 164; 64 a second (43 new pictures a second, the rest skipped because the mouse aim had not changed yet) when asked for 64; each extra frame took the card **4–5 ms** (worst 13 ms); the game's own presents stayed at 30 a second.

**Why it can still feel "not 60" — three suspects, from the code:**

1. **Pacing against the screen.** The layer presents with `Present(0, ALLOW_TEARING)` and spaces its frames with a plain timer (16.67 ms for 60 fps). Nothing lines those frames up with the display's 60 Hz scan-out. A timer and a monitor drift by a few tenths of a millisecond per frame; every time a frame slips across a refresh you get one shown twice and one skipped — visible as a tiny hitch in the mouse even when the average rate is 60. (This is the classic "60 fps on a 60 Hz screen without vsync" problem; Lossless Scaling's own guide says the same: the output must sit exactly on the refresh or it looks juddery.)
2. **Uneven spacing of new pictures.** The layer waits for the newest game frame to be finished by the card, then presents at its own timer rhythm. If game frames arrive irregularly (they do at 30 fps on a busy GPU) the warps arrive irregularly too.
3. **Cost.** 60 extra frames a second × 4–5 ms is 0.25–0.3 s of GPU work per second on a card that is already the reason the game runs at 30. More extra frames can steal time from the game's real frames (the log already shows a window where the layer was fed 21 of the game's 30 frames a second).

**What could be done, in order:** (1) the one pending launch with `ExtraFps≈60` to judge build 7's effect on the feel; (2) read the log for the layer's real numbers; (3) if the timing is the issue, pace the layer to the display — present in step with the 60 Hz refresh (wait for the scan-out / use a waitable swap chain or vsync on the layer) instead of a free-running timer; (4) if the GPU is the limit, cap the game's own frames slightly (`BaseFpsCap`, already in the add-on) or make the extra warp cheaper.

**Effort:** small for (1); medium for the pacing change; all inside the add-on. **Risk:** low (it is already the add-on's own layer; turning it off is one slider).

### Option B — Make the real frame rate higher so fewer extra frames are needed

FSR 2.2.1 Performance mode instead of Quality, a lower resolution, lower in-game settings. Every real step from 30 toward 50–60 reduces how much warping has to do (and at a true 60 Hz the problem disappears). **Effort:** none (your settings). **Cost:** image sharpness. **Risk:** low. It also makes Option A better: fewer extra frames per second = less GPU competition.

### Option C — Frame generation to smooth the whole game (OptiScaler's frame gen, or Lossless Scaling)

**What it is:** interpolation — render frame N+1 too and insert a generated frame between N and N+1. It smooths everything, moving objects included, but adds about a frame of lag and needs spare GPU time.

**State on this machine:** OptiScaler's `[FrameGen]` is enabled in the ini (`FGInput=Upscaler`, `FGOutput=DLSSG`, Nukem's `dlssg_to_fsr3_amd_is_better.dll` was loaded) but in session 8 it **never started** — the log says "CheckForFGStatus FGOutput doesn't have any FG active" and "Can't init FG Feature or invalid FGOutput setting!". Possibly another FG output would initialize (the AMD FSR frame-generation DLL loaded fine), but that is OptiScaler configuration and its own test cycle. Lossless Scaling (separate app) works on any game but adds the most lag and can distort HUD/weapon edges (Digital Foundry).

**Verdict:** the opposite trade from what you asked for (it adds mouse lag to get smoothness). Worth keeping in the back pocket for the *game's* smoothness, not for the mouse.

### Option D — Smarter extrapolation: motion-aware smoothing (what VR's "Motion Smoothing" does)

Reproject the camera **and** move animated things forward by estimating motion between the last two real frames (SteamVR feeds frames to the GPU's video encoder to get rough motion vectors). Our warp today knows the camera (from Streamline) but nothing about enemies, particles or effects, so those stay at 30. Doing this on a desktop GPU would mean motion estimation from colour alone (the game gives no motion vectors we can use) — a research-sized feature, heavy on a 1050 Ti. **Verdict:** interesting, not the next step; it addresses objects, not the mouse feel.

### Option E — Input-latency polish (supporting, not a fix)

The add-on already samples mouse input ~0.4–1.8 ms before each present. OptiScaler/Reflex-side latency settings and keeping the display out of any extra buffering help the "mouse feels connected" part; they do not add pictures. The add-on's "Input delay (ms)" slider trades lag for a smaller, less stretched warp (you tried 13–32 ms in session 8 and went back to 0). **Verdict:** useful only as a tune after the frame rate feel is fixed.

---

## 4. What I would do, in order

| Step | Action | Why | Cost / risk |
|---|---|---|---|
| 1 | The pending single launch: build 7 + **Extra frames (fps) ≈ 60** (slider in the add-on menu) | Build 7 pins HUD/weapon; this is the first time extra frames get the HUD-less picture. It answers "is the direction right" with real numbers | none beyond the launch; one slider |
| 2 | Read the log: frames shown a second, warps done, card time per frame, "aim as it was" skips, torn/uneven present | Tells us whether the feel is limited by pacing, GPU time, or just the 30 fps moving objects | none |
| 3 | If pacing is the limit: line the extra layer up with the 60 Hz scan-out | Removes the "60 fps but still hiccups" problem (the one that most often reads as "doesn't feel like 60") | medium code change inside the add-on, offline-testable |
| 4 | If GPU time is the limit: cap the game's own frames a little (`BaseFpsCap`) or make the extra-frame warp cheaper | Keeps the game at a steady 30 and the layer at a steady 60 | small setting/tuning |
| 5 | Optional: try getting the real frame rate up (FSR Performance mode / lower settings) | Fewer extra frames needed, everything smoother | your settings |

**What I would not do first:** OptiScaler/Lossless Scaling frame generation — it buys smoothness with mouse lag, which is the wrong trade for this goal.

---

## 5. Sources

- Blur Busters — *Frame Generation Essentials: Interpolation, Extrapolation, and Reprojection* (blurbusters.com/frame-generation-essentials-interpolation-extrapolation-and-reprojection)
- Meta — *Asynchronous Timewarp Examined* (2015) and *Asynchronous Timewarp on Oculus Rift* (2016) (developers.meta.com)
- Steam — *Introducing SteamVR Motion Smoothing* (2018) (store.steampowered.com/news/app/250820)
- Digital Foundry — *Frame generation for every game? Lossless Scaling vs FSR 3 and DLSS 3* (2024); *Hands-on with AMD FSR 3 frame generation* (2023)
- TechSpot — *Nvidia DLSS 3: Fake Frames or Big Gains?* (2022)
- Lossless Scaling — *LSFG 3* (2025)
- Project facts: `src/framewarp.cpp`; session 8 `ReShade.log`, the install record (`bmi-install-2026-12-26.md`), `OptiScaler.ini`/`OptiScaler.log` and `ReShade.ini` were local files and are not included.
