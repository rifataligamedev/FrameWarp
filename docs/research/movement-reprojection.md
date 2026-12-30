# Movement reprojection (camera translation in the warp): feasibility note

*2026-12-30 - Bright Memory: Infinite (Streamline 1.x), GTX 1050 Ti 4 GB, 1920x1080 SDR, 60 Hz display, game about 30 fps; FrameWarp at 2b54e78. Planning note only: no source was changed and the game was not run for this note. References are to the reference project (chasmlol/reflex2-framewarp-reshade, main read 30 Dec 2026), this repository, and the two local session logs (27 Dec "session 10" in docs/research/streamline-framewarp-research.md; 30 Dec 20:34:18-20:36:49 ReShade.log).*

**Bottom line.**

- The reference project does not reproject pixels itself. Its **Movement** option warps a frame to the camera the game has **already made for its next frame**: the newest camera the game handed over through Streamline, with its position read from the game's own camera memory (a Cyberpunk 2077 hook). NVIDIA's Frame Warp runtime does the depth reprojection with that camera as the target. Nothing is predicted ("as it is, with nothing guessed ahead").
- This fork already contains that same Movement code (inherited from the reference), and its software-warp shader already does depth reprojection with a moved camera (offline-tested). Both only do anything when a newer camera exists before the present.
- In Bright Memory: Infinite there is no newer camera at the present. The 30 Dec log: the game's next camera was the target at **0 presents**, the gate waited 88 presents in one window for one, and "no next camera was handed over at 151" in the last two windows. Every warp took the one-step pure-turn path ("mapped in one step, with no depth read, for 150 frames"). The frame's own camera is handed over only 0.6-1.2 ms before the present.
- So the reference's exact technique cannot be ported to this game as it is: there is no newer camera position to warp to. What is technically possible is warping to a **predicted** position (extrapolated from the last few camera_pos values). That is new, speculative code: it first needs camera_pos proved real and moving for this game, and the depth path measured at about 6-10 ms per frame on this card against 0.7-1.5 ms for today's pure turn.

## 1. How movement reprojection works

Reprojection with a camera that translates is the same backward mapping the warp already runs for a camera that only turns, with the translation added to the camera matrix:

- For each output pixel, take its view ray in the target camera (position moved, orientation turned), and find which pixel of the rendered picture shows the same world point, using the rendered camera's matrices and the depth buffer to know how far along the ray that point is. Sample the colour there (bicubic in the shader).
- A pure rotation does not need depth: every point on a ray stays on the rotated ray. A translation does: the pixel shift depends on the distance (parallax), so depth is required, and the one-step 'pure turn' shortcut is off.
- Pixels the target camera sees that the rendered picture never drew are **holes** (disocclusion: things behind a nearer object, or the strip at the screen edge). A single old frame holds no information there. This is an information limit, not a shader optimisation.

In this repository the shader's `reach()` (`src/shaderwarp_shader.inl:95-141`) does exactly this: one depth read at its own pixel, then three refinement steps through M / inverseM (M maps target clip to rendered clip, built in `Latewarp::buildMatrixBuffer`), a depth-agreement test that rejects a mismatch as a hole, and the pure-turn branch `flags.z` that needs no depth. Holes, and a dithered set of pixels near them, keep the picture's own pixel at its own place (`src/shaderwarp_shader.inl:152-196`).

## 2. What the reference project does (source facts)

- A menu checkbox **Movement** and config key `[FrameWarp] Movement`, default off; README: "Include first-person position changes on real frames" (README.md:49; `src/framewarp.cpp:1082-1087`, menu at 8326-8329).
- The newest camera the game hands over is kept in `g_next` (serial, time, position): "Movement in the warp. NVIDIA's plugin's way: a frame is warped to the camera the game has made for its next frame, as it is, with nothing guessed ahead" (`src/framewarp.cpp:1853-1863`).
- The position is read from the game's own camera object, hooked once per frame: `frame + 0x330`, three 32-bit fixed-point numbers at 1/131072 metre (`src/framewarp.cpp:2407-2420`). That hook is a Cyberpunk 2077 function found by its first bytes.
- At the present, a first-person, non-generated frame with `g_set_frame_camera != null`, `frame.handed != 0` and a position-agreement score `g_place_score >= PLACE_ON` takes `moved = next.pos - frame.handed_pos` (through `stepped()`, which ignores steps under 0.1 mm or over 1 m) and is warped while the camera has moved in the last 150 ms (`src/framewarp.cpp:6561-6577`).
- The warp itself is NVIDIA's runtime: `world_to_view_at(target, moved, aimed)` builds the target camera at the moved position and `Latewarp::buildMatrixBuffer` hands the two cameras to `nvngx_latewarp.dll`. At the card's gate the position is re-aimed to the newest handed camera the same way (`src/framewarp.cpp:4791-4812`).
- The reference repository has no software warp of its own (no shaderwarp files): all of its warping, Movement included, is the RTX-only runtime, which cannot run on a GTX 1050 Ti.

## 3. How the reference obtains the newer camera position

From the game's own next camera, through two hooks that exist for Cyberpunk 2077 (Streamline 2.x):

1. `slSetConstants` (upstream's `on_set_constants`) is called once per frame by the game, ahead of presenting; each call records the handed camera in `g_handed[]` with its position, and updates `g_next`.
2. The game's camera hand-over function (`on_set_frame_camera`, found by a byte pattern, log text "the game's hand-over of its camera to the frame it draws (Cyberpunk 2077's...)") gives the camera object the position is read from.

A confidence score (`g_place_score`, 0..60, on at 30) is fed by comparing the game's own `clip_to_prev_clip` matrix with the matrix built from the hand-over positions: the hand-over position must agree with what Streamline is told within 2 px plus 0.3 of the translation's own effect. Movement is first-person only and real frames only (generated frames excluded); third-person cameras are handled separately by camera profiles, not by Movement (upstream docs/advanced.md:17).

Interpretation: "newer" here means a real camera the game had already produced before the present (Cyberpunk is a frame or two ahead in handing its camera to Streamline). It is not a prediction and does not extrapolate.

## 4. What this repository already has

- The same Movement code, inherited from upstream: config read (`src/framewarp.cpp:1604-1609`), `g_next` (2846-2856), the present block (11104-11123), the gate re-aim (7826-7856), the menu checkbox (14171-14175). On this game it never runs: the log at 20:34:20 says "this game's hand-over of its camera is not known (0 places like Cyberpunk 2077's): no drawing ahead", so `g_set_frame_camera` is null; and `frame.handed` / `handed_pos` are set only in the Streamline 2.x `on_set_constants` (3822 onwards), never in the 1.x `sl1_set_constants` (4143 onwards).
- The Streamline 1.x path stores everything else a translation warp needs: `frame.pos` from `c.camera_pos` (the 1.x Constants field at 0x158), `has_pos`, axes, `view_to_clip`, FOV, `depth_inverted`, depth (through the depth tag), the gun mask (`gun_mask_wanted`, 7211), the HUD mark. The 1.x Constants also carry `clip_to_prev_clip`, which the add-on currently does not store; the place-agreement check (`g_placed`, 3879-3886) exists only in the 2.x path and is not computed for 1.x.
- The 1.x path can already warp translation when the game hands over the next camera early: `newest_camera_after` (1120), `next_here` (11176), `moved = next.pos - frame.pos` through `stepped()` (11180-11185), and `pure_turn()` (1030-1046) already returns false when `moved` is non-zero, so the depth path runs. This is machinery only; in Bright Memory it never fired (next camera handed over at 0 presents).
- Software warp shader: depth-based reprojection with translation, offline-tested on the WARP device (`tests/cal_tests.h:795`, `test_shader_warp_translation`: a moved camera followed through the depth loop against a plane's geometry, holes keep their own pixel, a pure turn runs with no depth texture). The offline test proves the maths, not in-game behaviour.

## 5. What Bright Memory: Infinite gives us (log facts, 30 Dec 20:34:18-20:36:49)

- Streamline 1.x: "its camera, depth and frames come through the add-on's hooks on sl.interposer.dll (the guessed camera stays off)".
- "Frame Warp next camera (Streamline 1.x): ... the gate aimed at the next camera at 0 presents ... no next camera was handed over at 151" and "88 presents waited at the gate for one" (20:36:39, 20:36:44). The game does not produce the next frame's camera before presenting the current one.
- The frame's own camera is handed over 0.6-1.2 ms before the present ("with mouse motion 0.6-1.2 ms newer than the frame's own", i.e. the mean of now - frame.simulated_us; frame.simulated_us is the sl1_set_constants call).
- Every warped frame was a pure turn: "the camera's place was in the warp for 0 frames ... each pixel's ray was mapped in one step, with no depth read, for 150 frames" (20:36:44).
- `camera_pos` from the game has never been seen to move: the camera went 0.0 cm a frame in all logged windows. The place check that would prove it does not run on the 1.x path, so there is **no evidence yet** that Bright Memory's `camera_pos` is real, or tracks walking; the player may simply have been standing still (sessions were mouse-look only).

## 6. The gap and the three options

| Option | Source of a newer position | Status on Bright Memory |
|---|---|---|
| A. Warp to the game's own next camera (the reference's exact method) | Next camera handed over before the present | Blocked: the game hands over none before present (0 of ~150 presents, all logged windows) |
| B. Predict the next position | Extrapolate `frame.pos` from the last frames (constant velocity or a few-sample fit), at warp time and again at the gate | Technically fits the existing shader and warp path; new prediction code; risk of error on stops, turns, collisions, slopes; needs camera_pos verified |
| C. Read the game's newer position from memory | Per-game hook (Cyberpunk's way) | Not general, fragile; not recommended |

For B, what exists already: `world_to_view_at(target, moved, aimed)` and the depth shader handle a moved eye; `stepped()` limits a step to under 1 m; `pure_turn()` disables the one-step path; the gate re-aim at the card reads `own.pos` / `next.pos` (7826-7856). What is missing: the predicted position, its velocity history (from `frame.pos`), gating (first person only, moving only, not frozen, not generated), and evidence that the game's position is usable at all.

## 7. What we would need from the game

| Input | Have it on Bright Memory? | Note |
|---|---|---|
| Depth buffer | Yes | Through the Streamline depth tag (session 10: 1920x1080 or 960x540, internal resolution; the shader's `scaled()` maps picture pixels to it; 0 depth copies) |
| Rendered camera view / projection | Yes | `view_to_clip` and axes from the 1.x Constants (no TAA jitter in them, per the SDK note) |
| Rendered camera position | Handed over (camera_pos, 0x158) | Validity unverified; never seen to change in logs |
| Newer camera position (the next frame's) | No | The game does not hand it over before present |
| Camera velocity (for B) | Derivable only from past positions | Not handed over by the game |
| First-person / gun exclusion | Partly | Gun mask path exists (`gun_mask_wanted`, mode First); profile detection is Cyberpunk-oriented, so first-person gating for 1.x needs thought |
| HUD | Yes | Existing HUD mark / hold path |

## 8. Major limitations

- **Disocclusion.** Translation reveals regions the old frame never drew: the width of the hole behind a nearer surface is the parallax shift between it and the background. With the existing hole rule those pixels keep the old frame's pixel at the same place (the near object appears stretched by the shift; a dithered seam hides the line). Nothing is invented, and the hole is one frame old. For 30 fps, a 10 cm sideways step at 2 m distance moves a point by about atan(0.1/2) = 2.9 deg, some 48 px at 90 deg FOV (16.76 px/deg), while a 20 m background moves about 5 px: the hole behind a near object is on the order of 40 px (estimate from geometry, not measured).
- **Moving objects** (enemies, particles, projectiles) are reprojected as if static, exactly as with rotation warps and with NVIDIA's runtime: they smear or ghost. Motion vectors would be needed to separate them, which is a different feature.
- **Held weapon / hands.** Fixed to the camera, so they must stay excluded by the existing gun mask; first-person profile detection for 1.x is unverified.
- **Prediction error (option B).** An extrapolated position overshoots on stops, jumps, stair steps and wall slides; predicted-through-wall positions have no collision check (the same class of error the docs already note for Draw ahead in third person).
- **Screen edges.** Pixels the old picture cannot reach keep the edge colour or are smeared if Edge blur is set.
- **HUD.** Handled by the existing HUD hold/mark path; transparent or animated HUD parts are as limited as today.
- **Third person.** The reference's Movement is first-person only; third-person pivot/arm handling is a separate mechanism.

## 9. Cost on a GTX 1050 Ti

- The depth path is already measured on this card and game: before the pure-turn path, warps at 1080p took **5.8-10.2 ms** "finished after it was aimed" (session 10, 27 Dec; docs/research/streamline-framewarp-research.md:22,51), with depth at 960x540. That is the cost of one depth-based warp per frame (2.07 M pixels x about 10 depth loads and 16 colour loads per pixel at 1080p: the frame ring of 3 depth reads per `reach` plus two dithered probes each calling `reach`, plus the 16-tap bicubic).
- Today's pure-turn warp on the same card: **0.7-1.5 ms** "finished after it was aimed" (at most 0.8-2.2), warped 150 frames in the 20:36:44 window (30 Dec log).
- So a translation warp (predicted or not) would turn every walking frame back into the depth path: roughly **+5 to +9 ms of GPU work per frame** at 1080p on this card (measured difference for the same shader path, not a new measurement). At 30 fps (33 ms budget) that is the dominant cost of the feature; whether it costs frame rate depends on how GPU-bound the game is at the time. The research note's depth-path savings ideas (a hole mask written in a first pass so the probes read a flag instead of re-running `reach`; cheaper filtering) would lower this; none is implemented.
- The prediction itself (a few `frame.pos` samples, 3 doubles) is negligible.

## 10. Suggested order of work (for a future plan; no code yet)

1. **Diagnostic dev build** (not shipped): log Bright Memory's 1.x `camera_pos` steps per frame (how often it moves, cm per frame while walking/running, noise while standing), store `clip_to_prev_clip` and run the 2.x place-agreement check on 1.x frames too. A 30 s walking log answers whether option B is possible at all and gives the real step sizes and how good a one-frame extrapolation would be.
2. **Offline check**: replay those camera_pos samples through a small velocity predictor and compare predicted vs actual (pixel error at 2 m and 20 m); the shader already has `test_shader_warp_translation`; add an offline case with a two-frame predicted position if the numbers look usable.
3. **Prototype behind a setting**, off by default: in the 1.x present block, while first person and the position has moved in the last ~150 ms, set `moved` from the predicted next position (gated: not frozen, not generated, not looking, step under 1 m, and only if the place check agrees), which switches the frame to the depth path; mark the feature in the log so the session can be judged ("camera's place was in the warp for N frames", "finished X ms after it was aimed", frame rate).
4. Decide from a real session log: visual artefacts (holes at edges while strafing, weapon ghosting) against the measured frame-rate cost.

## 11. Addendum, evening of 30 Dec: what the diagnostic build measured

(Later the same day; the sections above are left as they were. This section replaces the "no evidence yet" statement in section 5.)

Diagnostic build (source only, not shipped): `sl1_set_constants` stores `clip_to_prev_clip`, compares each frame's `camera_pos` with the frame before, runs the place check on 1.x frames (`g_placed_sl1`, `g_place_score_sl1`), counts the frames whose `clip_to_prev_clip` is filled, and logs key down and up changes read with `GetAsyncKeyState` (read only, only while the game has the screen: W A S D, Shift, Ctrl, Space, E R F Q Tab Esc, mouse buttons). The warp reads none of it.

Unit: in this game's 1.x Constants `camera_pos` is in centimetres (Unreal units), not metres. The first diagnostic build printed steps 100x too large (it assumed metres); the figures below are raw distances in cm, and the code was fixed before this addendum: the "1 m or more" threshold is 100, still noise in mm is raw * 10, the place check covers 0.01-300 cm with its points at 2 m and 20 m (200 and 2000).

- **The game fills `clip_to_prev_clip` every frame**: filled on every compared frame (for example 304 of 304 and 433 of 433 in the first windows; 150-151 per 5 s at 30 fps).
- **`camera_pos` is real and matches the game's camera**: the place check (camera built from `camera_pos` and the axes against the game's own `clip_to_prev_clip`) agreed to 0.9-3.7 px on steady steps and 11 px once at a stop/start transition, against 14-6,213 px without the position (steps 14 mm - 2.5 cm; the check then used points at 2 cm and 20 cm); agreement score 60 of 60 from the first moving window on.
- **Standing still** (menus, pauses): 0.000 mm a frame on average, at most 0.088 mm (the old print showed 0.880 "mm").
- **Run (W held; 30 fps)**: 16.65 cm a frame steady (5.0 m/s). From rest: 4.55, 9.10, 13.64, 16.64, 16.65 cm (four frames to speed). On release: 8.92, 4.77, 2.50, 1.32, 0.76, 0.47, 0.10, 0.08 cm ... (about eight frames to rest).
- **Strafe (A/D) and back-pedal (S)**: the same 16.65 cm a frame along the held key.
- **Shift dash (with a movement key held)**: 130.2 cm in the first frame, then 98.1, 80.5, 65.6, 53.5, 43.8, 36.2, 29.1, 24.1 ... back to the 16.7 cm run within about ten frames: about 6 m in about 0.5 s. Repeated taps give the same profile; the direction is the held key (A left, D right).
- **Around a dash the position and the game's matrix wobble apart**: two 5 s windows with repeated dashes (22:04:21, 22:04:31) show checked frames 14.4 and 126.2 px apart on average (at most 120.4 and 1,119.1), against 1.4-2.0 px in the windows without dashes. A prediction gate should be closed on dashes and their transitions.
- **The 21:41-21:46 session, re-read with the right unit**: the 21:45:13 and 21:45:39 ramps (4.55, 9.10, 13.61, 16.05, 16.73 cm a frame) and the steady 16.65 cm after are W pressed from rest and run; the 45.5 m step at 21:45:07 is the level load (6 frames compared in that window; the first warped frame at 21:45:12); the 21:42-21:44 windows (58-66 fps, menu) drifted 0.036-0.084 mm a frame (old print 0.36-0.84 "cm").

**What this leaves for option B (corrected the same evening).** The horizon a prediction can use is the time from the frame's own camera to the moment the warp finishes on the GPU: the GPU gate's aim plus the warp. All the times in this paragraph end at GPU warp completion as the add-on's fence records it, not at the moment the picture appears on the screen; presentation and display scanout come after and were not measured. The first version of this paragraph took the 16 ms input delay for that horizon and concluded it was about zero; that was wrong. The delay only chooses the mouse's aim time: at the gate, `aim_again` calls `report_to_aim_by(now = done, delay)`, which looks back 16 ms from the gate aim (about the frame's own camera). The gate aim itself is not delayed. The 22:02 session's five-second reports (30 fps) put the gate aim 14.0-15.0 ms after the present-time aim (the frame's hand-over), and the warp 0.7 ms after the gate aim; the frame's camera was handed over 0.6-1.3 ms before the present. From the frame's camera to the warp done is therefore about 15.3-17 ms, so the horizon is 15-17 ms. At run speed 5 m/s that is 7.7-8.5 cm: about 37-41 px at 2 m and 3.7-4.1 px at 20 m (focal 960 px). A predicted position would target the gate time (`done`) or a little later: a warp that moves the eye takes the depth path, measured at 5.8-10.2 ms on the card (section 9), so the warp would finish on the GPU roughly 21-27 ms after the frame's camera and the horizon grows with that cost. When that picture is presented or scanned out (the 60 Hz display) is later still and was not measured. The position target is chosen by the add-on and does not pass through the mouse delay; a predictor targets the gate or completion time because that is when the warp samples the position.

**Two gaps in the inherited Movement path for 1.x (found reading the code on 30 Dec; no run).** `stepped()` keeps a step only between 0.1 mm and 1.0 raw units, and the 1.x paths pass `camera_pos` raw (cm), so a 16.65 cm run step is rejected at the 1.0 limit (in `next_here` and in `aim_next_camera`). The raw cm must stay for the matrix (`world_to_view_at`), since the place check agreed with the game's matrix using it unconverted; the limit has to be per game (0.01-100 for 1.x, 1e-4-1.0 for 2.x in metres). Second, for 1.x frames `frame.handed` stays 0 and `handed_pos` / `g_next` are filled only by the 2.x hand-over, so the present-time Movement block never runs for Streamline 1.x; a 1.x predictor has to take its history from `frame.pos`.

**Plan change (user's decision, 30 Dec):** no further test runs. The offline check (section 10, step 2) replays sequences built from the measured profiles above instead of a traced session; the prototype (step 3) stays behind a setting, off by default, and is judged offline only. A real session to judge artefacts and frame-rate cost (step 4) is left to the user.

**Offline predictor check (step 2), done the same evening, arithmetic only, no game run.** Candidate predictor in `src/movement_predict.h` (`movepredict::Predictor`): keeps the last 4 positions with their times; the gate opens only when the last two steps both lie between 150 and 1200 cm/s (a run is 499.5 cm/s, the dash's first frame 3,906 cm/s), their speeds differ by at most 10% of the faster one, and their directions agree to a cosine of 0.995 (about 5.7 degrees); the guess is the newest position plus the newest speed times the horizon. `tests/movement_predict_tests.h` replays simulated profiles built from the measured step sizes at 30 fps (positions along one unit direction; the modelled place at the horizon is the next measured step extended over the horizon, assuming the step in progress continues unchanged). That modelled place is an extrapolation, not a measurement of where the camera will be 15-27 ms later. The replay is part of the offline test run (42 PASS, 0 FAIL). Pixels for a 1920 px wide picture at 90 degrees FOV (focal 960 px, 4.8 px per cm at 2 m, 0.48 at 20 m). The replay now runs at the gate horizons of the corrected paragraph above: 15 ms (the gate aim 14.0-15.0 ms after the present plus the 0.7 ms turn warp), 20 and 27 ms (with the depth path's 5.8-10.2 ms for moving the eye added). "Stale" is the error of leaving the picture at the frame's own position (no warp): the step the game is about to make times the horizon. The test prints all three horizons for each profile and also counts frames where the guess would be further off than the stale picture (0 everywhere below).

| Profile (frames; gate open) | 15 ms ahead: guess worst / stale worst | 20 ms ahead: guess worst | 27 ms ahead: guess worst | Mean error over all frames: with / without prediction |
|---|---|---|---|---|
| Run: stand, ramp, 20 steps of 16.65 cm, coast to rest (44; 20) | 3.478 / 7.493 cm = 16.70 / 35.96 px at 2 m (1.67 / 3.60 at 20 m) | 4.638 cm = 22.26 px at 2 m (2.23 at 20 m) | 6.261 cm = 30.05 px at 2 m (3.01 at 20 m) | 15 ms: 0.802 / 4.049 cm; 27 ms: 1.443 / 7.288 cm |
| Dash out of a run: 10 run steps, 130.2 cm first dash step, decay, back to run (29; 16) | 51.097 / 58.590 cm = 245.27 / 281.23 px at 2 m (24.53 / 28.12 at 20 m) | 68.130 cm = 327.02 px at 2 m (32.70 at 20 m) | 91.975 cm = 441.48 px at 2 m (44.15 at 20 m) | 15 ms: 9.839 / 13.972 cm; 27 ms: 17.711 / 25.150 cm |
| Standing still (30; 0) | 0 / 0 | 0 / 0 | 0 / 0 | 0 / 0 |
| Diagonal run, steady (15; 13) | 0 / 7.493 cm = 0 / 35.96 px at 2 m | 0 / 9.990 cm | 0 / 13.487 cm | 15 ms: 0.999 / 7.492 cm; 27 ms: 1.798 / 13.486 cm |
| Run turning 10 degrees twice (20; 16) | 1.306 / 7.493 cm = 6.27 / 35.96 px at 2 m (0.63 / 3.60 at 20 m) | 1.741 cm = 8.36 px at 2 m (0.84 at 20 m) | 2.351 cm = 11.28 px at 2 m (1.13 at 20 m) | 15 ms: 1.629 / 7.492 cm; 27 ms: 2.932 / 13.486 cm |

On the steady frames the guess is exact (the step before equals the step to come) and removes the stale error (36 px at 2 m at 15 ms, 65 px at 27 ms). Every non-zero guess error sits on the one frame before a sudden change that past positions cannot foresee: the first stop step (16.70 px at 2 m at 15 ms), the first step after a 10 degree turn (6.27 px), and the dash's first frame (245 px, the gate still open from the run before it). After the stop, on the turn frames and through the dash decay the gate is closed and the picture stays stale. On these simulated profiles, built from measured step sizes, the guess is never further off than the stale picture on any frame at any of the three horizons tested (15, 20 and 27 ms), and the mean error drops on every profile: run 0.802 against 4.049 cm at 15 ms (a fifth) and 1.443 against 7.288 at 27 ms; dash 9.839 against 13.972 at 15 ms; turn 1.629 against 7.492. That result holds only under the constant-step assumption and for these simulated profiles and horizons; it is not a statement about measured camera positions 15-27 ms later. Dashes dominate the dash profile's mean either way, and a 20 or 27 ms horizon scales every error by 4/3 or 9/5. This is arithmetic on profiles built from one session's measurements: it does not show what a real warp looks like, and nothing calls the predictor yet. Next is step 3: a prototype behind a setting, off by default, taking its history from `frame.pos`, targeting the gate time, gated as tested, with the per-game `stepped()` limit; still offline-tested only.