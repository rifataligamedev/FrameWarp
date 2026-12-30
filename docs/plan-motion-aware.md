# FrameWarp motion-aware reprojection: work plan for one batch

Date: 30 December 2026
Base: main at a06666a (lifecycle work finished; offline suite 39 PASS, CI run 17 green).
Read for this plan: docs/research/single-frame-motion-aware-reprojection.md (the RG-MC note, 29 Dec 2026),
src/framewarp.cpp (sl1::Constants, sl1_set_constants, sl1_set_tag, Taken, over_draw, warp_at_present),
src/shaderwarp.cpp, src/shaderwarp_shader.inl, src/latewarp.h, tests/, docs/plan-v1.0.md.
Status: implemented in cf070a2 (offline suite 41 PASS, CI run 19 green; the shader maths mirror ran only in CI).
The play session has not been run: the test PC's GPU (GTX 1050 Ti) cannot run DLSS, and the motion vectors are
only copied on a DLSS/DLSS-RR evaluate, so the three gates are blocked on that hardware for now. The experiment
stays off by default.
Follow-up (30 Dec, after 8f2950e): the candidate and fixed-point signs were wrong and are fixed, with an
end-to-end moving-object case added to the mirror (see "Addendum: the vector direction" at the end). The copy
path on the GTX 1050 Ti is still open.

## In plain words

The software warp corrects the camera. A mover (an enemy, a vehicle) still steps at the game's own frame rate
in the extra-layer pictures, because the warp treats it as part of the static scene. The research note proposes
one experiment: residual-gated backward motion compensation (RG-MC) for extra-layer pictures only, default off.
Use the game's motion vectors to estimate how each object moved, subtract the camera part, move the object's
own pixels by at most half a game frame, and only in tiles where the leftover motion is coherent. The background
the object uncovers was never drawn, so the best result is "the object moves, with a trailing smear for one
refresh" instead of "the object lags". Whether that is better is a viewing question, not an arithmetic one.

This plan is one batch, one build, one play session, one decision. The offline checks run once, at the end of
the batch. Nothing is tuned during the session. If the data gate says the vectors are unusable, the session
ends the experiment: no tuning build, no second session.

## What the research note already settles

- The method: one backward pass, one new input (the motion-vector texture), a small coarse tile gate and one new
  constant block. No second colour target; the only added pass is the small tile-statistics dispatch, and only
  for extra pictures while the setting is on.
- The limit: background uncovered behind a mover cannot be recovered from one frame. Trailing gap = stretched
  adjacent background; edges can smear. Trade: a trailing smear for one refresh against a whole object lagging.
- Rejected already: forward splatting, local inverse search, history buffers, any motion compensation on real
  game frames, and camera-translation support in the first prototype.
- The three gates: data (vectors usable and residual coherent), performance (added median <= 0.30 ms, p95 <= 0.50
  ms, no lost 60 Hz slots), visual (blind A/B: preferred or equal >= 60%, worse <= 15%, >= 70% on the
  straight-moving enemy/vehicle subset, at least 20 valid pairs). Full wording and reasoning: the note.

## The one batch

All of the following is written and committed before the offline suite is run and before the session.

### 1. Capture the motion-vector data (tag 1, "MVec")

- sl1_set_tag: accept tag 1. Keep the resource pointer, native state, id and extent; log the resource format and
  the state at first sight and on change (the tag log prints pointer, state and extent already; add the format).
- sl1_set_constants: store in the frame ring the fields the note names: clip_to_prev_clip, prev_clip_to_clip,
  jitter_offset, mvec_scale, motion_vectors_invalid_value, camera_near/far, camera position (already stored), and
  the flag bytes camera_motion_included, motion_vectors_3d, reset, motion_vectors_dilated,
  motion_vectors_jittered, not_rendering_game_frames, orthographic_projection. Nothing else in the present path
  changes.
- Lifetime and frame binding: the extra picture is shown up to one game frame after the frame it belongs to, and
  the game may recycle the tag resource that fast. In the 1.x hook the tag callback (sl1_set_tag) carries no
  frame index; sl1_evaluate(cmdBuffer, feature, frameIndex, id) carries both the frame index and the game's
  command list for the frame. So the motion vectors are copied the way the depth buffer is already copied
  (copy_depth, called from sl1_evaluate): sl1_set_tag (tag 1) stores a pending MVec tag (resource, state, id,
  extent, format); on the next SL1 evaluate of DLSS or DLSS-RR, sl1_evaluate copies the tagged region into an
  add-on-owned texture of the same extent and format on that frame's command list, before the game can reuse the
  resource for the next frame, and stores it against frame_for(frameIndex). The vectors are never paired with
  whichever tag happened to be stored last at present.
  - The copy texture is add-on-owned like the other per-device resources: cleared when the frame is let go of
    and in release_device_objects/over_forget_objects/remake paths, with the lifecycle test's check_released
    updated for it; never touched when the setting is off.
  - If a frame has a tagged MVec but no DLSS/DLSS-RR evaluate (for example a stretch with DLSS switched off),
    nothing is copied for it: count those frames and log the reason once, so the DLSS-off data-gate answer is
    "no evaluation, no copy" rather than a guess.
  - When the extra picture is drawn, it reads only this copy, through the fields from item 3.
- Log (only when the experiment is on, sampled: first 60 frames, then every 40th, plus every change of flags or
  format): the flags above, mvec_scale, invalid value, extent/format, and a readback summary of one frame: raw
  value percentiles in the buffer's own units, invalid fraction, decoded direction and magnitude on a coarse
  grid, before and after the camera subtraction. The decode case chosen from those numbers (see item 2) is
  printed with the first summary. The readback is tied to the frame's fence and never runs on frames used for
  the performance numbers.
- If the tag is absent, its extent is not the picture size, its format is not a known two-channel format, or the
  format cannot be read: log once why the experiment is off and fall back to today's picture.

### 2. Decode the vectors and form the residual (maths, in one place)

- Raw vector -> pixel displacement in the rendered resolution. mvec_scale is Streamline's normalising factor:
  normalized = raw * mvec_scale puts the buffer in the [-1, 1] range; it is not a pixel factor. The pixel decode
  depends on the buffer's convention and is written as explicit cases, picked from the logged values and format:
  - pixel-space buffer (mvec_scale ~= (1/renderWidth, 1/renderHeight); header example for pixel-space vectors):
    pixels = raw;
  - normalized buffer (mvec_scale == (1, 1), raw values within [-1, 1]): pixels = raw * (extent / 2) for a
    signed NDC-screen delta, confirmed by the camera-turn sample below;
  - if the logged values do not match exactly one case, the path stays off and the data gate says so.
  The tag format must be a two-channel float format (RG16F or RG32F); anything else is logged once and the path
  stays off. Treat the sentinel motion_vectors_invalid_value as invalid (non-finite vectors too).
- Jitter: when motion_vectors_jittered is set, undo the jitter with the difference between this frame's and the
  previous frame's jitter_offset (both in pixels; store both in the frame ring), not with the current offset
  alone; when the flag is clear, make no jitter correction at all. The sign of the correction is fixed by the
  synthetic check (item 5).
- Camera part: subtract only when camera_motion_included is set (otherwise the game's vectors are already the
  object-only part), and only once. It is a per-pixel screen-space rotation field, not one constant 2D shift:
  for each output pixel p, q_cam(p) = project(R_prev^T * R_cur * ray(p)) from the stored current and previous
  camera axes (already in the frame ring, using the same camera projection the shader already uses), and the
  camera part is p - q_cam(p). (At 90 deg hFOV a 1 deg yaw moves the centre ~17 px and the screen edge ~33 px,
  so a constant shift would be wrong by half the motion at the edge.) The path is disabled (picture stays
  camera-only) when: camera position moved beyond a small epsilon since the previous game frame, FOV changed,
  reset is set, orthographic_projection or motion_vectors_3d is set, or camera_motion_included is set with
  translation (cannot subtract it correctly yet). The depth-dependent clip_to_prev_clip version is stored for
  the log but not used for compensation in this batch.
- Sign, Y direction, units and the jitter sign are not assumed from field names: the same formulas are checked
  against a synthetic case with a known answer (item 5) before the session; the game's own convention is pinned
  by the logged raw summary and by a frame where the camera turns (decoded field compared with the stored axes).
- Residual r = object-own displacement per game frame, in target-view pixels. alpha = dt / T_game, clamped to
  [0, 0.5], where T_game is the game frame interval from the add-on's existing present timestamps and dt is the
  target time minus the frame's time. The path is off for a picture more than 0.6 game frames after its frame:
  alpha is already saturated at 0.5 between 0.5 and 0.6, and the 0.1-frame (~3.3 ms at 30 fps) band above the
  saturation point is a guard against a wobbling dt/T_game estimate toggling RG-MC off and on frame to frame;
  beyond 0.6 the extra picture is nearly a full game frame stale, extrapolation error grows, and camera-only is
  the safer fallback. The 0.6 value is a chosen margin, not a measured one.
- Tile gate: 16x16 px tiles (120x68 at 1080p). A tile is active when its median residual is at least 1.5 px per
  game frame and its vectors agree within tolerance. The median is computed by a separate small tile-statistics
  dispatch (item 3), not in the colour pass: one 8x8 group per tile, each thread reading one vector on a 2-px
  stride (64 samples per tile), median and agreement reduced in groupshared memory, one residual plus an active
  byte per tile written to a 120x68 buffer (about 8,160 groups, 522k vector reads). The tile buffer is
  add-on-owned device state like the other per-device resources.
- Candidate acceptance has two cases, both required, using the research note's names:
  - source agrees: the residual sampled at q_c matches r_tile (object interior and advancing edge);
  - output agrees: the residual r(p) at the pixel itself matches r_tile (the vacated trailing strip: p was on
    the object in frame N, q_c lands on background, accept it as the background-fill sample).
  A pixel in an active tile, or in an inactive tile within one tile of an active one (the halo, an active
  neighbour within a one-tile radius), uses the candidate q_c = p - alpha * r_tile from that active tile; accept
  it only when source agrees or output agrees. Otherwise try two damped fixed-point steps
  q <- lerp(q, p - alpha * r(q), 0.7) and accept only under the same test. Everything else runs today's reach()
  and hole fallback unchanged. Reject direction changes above the chosen angle. (The signs of q_c and of the
  step were wrong as first written; the addendum at the end gives the corrected formulas, q_c = p + alpha * r_tile
  and q <- lerp(q, p + alpha * r(q), 0.7), since DLSS vectors are current to previous.)
- Cap units: the cap is on the applied shift in the target picture, |alpha * r| <= 32 px at 1080p (scaled by
  output width / 1920), for q_c and for each fixed-point step. At alpha = 0.5 that admits residual up to
  64 px/frame: the note's 8 m enemy (20 px/frame -> 10 px applied) and vehicle (24 -> 12) fit whole, the close
  pass (80 -> 40) is clipped to 32 px, and the 0.5 m hand (128 -> 64) is outside (it is normally gun-masked).
  The 1.5 px/frame tile threshold stays in residual-per-frame units, a different unit from the cap.
- All of these constants (tile size, 1.5 px, agreement tolerance, halo, 0.5, 0.6, 32 px applied, angle,
  translation epsilon) are fixed now, in the plan, and are not changed during the session.

### 3. The shader path, behind one setting, extra layer only

- New setting under the FrameWarp section, default off (ExtraMotionAware=0, a config key readable like the others;
  exact name fixed at implementation, documented in docs/advanced.md as experimental, default off).
- Only the add-on's own compute warp (src/shaderwarp.cpp / shaderwarp_shader.inl) gains the optional motion-vector
  input, the MV constants, the tile-statistics dispatch and the RG-MC branch. NVIDIA's runtime (latewarp) path
  is untouched and cannot use the feature. When the setting is off, or the input/flags are missing, the shader
  takes exactly today's path (one dispatch, today's output unchanged). The real-frame warp at the present
  (warp_at_present) is untouched.
- With the setting on, an extra picture with usable vectors runs two dispatches on the existing compute queue:
  (a) the tile-statistics dispatch from item 2 ([numthreads(8,8,1)], one group per 16x16 tile, Dispatch(120,68)
  at 1080p, writing the 120x68 tile buffer), then (b) the existing colour dispatch (8x8 groups), which reads
  the tile buffer and the motion-vector copy. No 16x16 groupshared reduction is attempted across the colour
  pass's groups, and the colour pass never computes a tile median itself.
- The extra layer passes the copy from item 1 and the constants of the frame the Taken belongs to. Taken and
  WarpInputs get the new optional fields (motionVectors, extent, constants, alpha, tileBuffer).
- The RG-MC result is written to the same extra-picture UAV. Mask/noWarpMask, HUD handling and the pure-turn
  depthless path keep their present behaviour; the RG-MC branch is skipped for masked pixels.

### 4. Measurement and capture (same build)

- Performance: on every extra picture with the setting on, log the fence-measured completion of the colour pass
  the same way extra pictures are timed today (g_over.timed/lag_sum_us), plus the added-pass time on capture
  frames. Capture frames run the base pass and the RG-MC pass from the same Taken and time each separately with
  the fence before any readback. Also log tile-active fraction and the reason the path fell back (flags, no tag,
  no evaluate/copy, no decode case, alpha off, no active tile) once per report interval, plus missed refresh
  slots and held-up thread (existing counters).
- Capture: a temporary test control (a config flag or key) makes every Nth extra picture (default every 60th, at
  least 20 pairs over the session) draw base and RG-MC from the same Taken, read both back to a folder outside
  the repository as pairs (frame number, timestamp, alpha, active tile fraction in the name or a sidecar), and
  log their times. The presented picture is the RG-MC one when the setting is on. The capture flag is off by
  default and does nothing when the setting is off.
- Data gate numbers come from the sampled log of item 1 plus the capture sidecars.

### 5. Offline checks (written with the batch, run once at the end)

- Synthetic maths check (extend tests/shaderwarp_math_check.py, which CI already runs first): known object motion
  plus known camera rotation and jitter -> decoded residual recovers the object-own displacement for both
  Y directions and signs; both decode cases (pixel-space buffer, normalized buffer) and the jitter difference
  (current minus previous, none when the flag is clear); per-pixel camera rotation field (a constant shift would
  fail the edge check) subtracted once and only once (camera_motion_included true and false cases); alpha clamp
  and the 0.6-frame off; invalid sentinel rejected; applied-shift cap |alpha * r| <= 32 px; tile gate activates
  coherent regions, rejects noise, handles the one-tile halo from a neighbouring active tile, accepts the source
  and output cases and rejects a candidate where neither agrees.
- C++ offline test: the new frame fields, the copy binding (a pending tag stored by sl1_set_tag is copied on the
  next DLSS evaluate against that call's frameIndex, not against the latest frame), the copy lifetime (cleared
  with the frame) and check_released for the new add-on-owned texture and tile buffer; a tagged MVec frame with
  no evaluate copies nothing and is counted; setting off leaves every existing check's behaviour unchanged.
- Local runs, once: build\prepare_local.ps1, build\local_test.cmd (expect BUILD_OK, RUN_EXIT=0, the 39 existing
  PASS plus the new ones, no new warnings), then build\make_addon.cmd (ADDON_BUILD_OK, COPIED_TO_GAME, 0 add-on
  warnings, 26 known C4244 in tests\camera.cpp). tests/prepare.py and build/prepare_local.ps1 stay in step (edit
  both or neither). No new CI step is needed unless the Python check is replaced; if the workflow's maths step
  changes, it changes once, with the batch.

## What this batch will NOT do

- No forward splatting, no inverse-motion search, no history buffer, no second colour target beyond the capture
  pictures, no second pass on real frames; the tile-statistics dispatch runs only on extra pictures with the
  setting on.
- No motion compensation on real game frames; the present path's warp and HUD handling are untouched.
- No camera-translation or FOV/zoom compensation: the path switches off when the camera moves, turns a zoom or
  the game resets the vectors.
- No depth-dependent camera subtraction (clip_to_prev_clip is stored and logged only).
- No change to the NVIDIA latewarp path, no new menu item, no new saved data.
- No tuning during the session: thresholds are fixed above; a session that fails a gate ends the experiment or
  is followed by one planned changes-then-session round, not a loop of small edits.
- Not enabled by default; not part of v1.0; no user docs claiming moving objects are corrected until the gates
  pass.

## The single play session and the decision

One play session of Bright Memory: Infinite (the Streamline 1.x game, 1080p, GTX 1050 Ti) with the setting on and
capture on, played normally: some slow-aim stretches (moving enemy or vehicle in view) and some turns, DLSS on
for the main part; if the session allows, a short stretch with DLSS off to see whether the vectors are still
real without it. The log gives the data gate and the performance gate; the saved pairs give the visual gate
(blind, random order, base vs RG-MC of the same frame, each shown for one refresh, at least 20 valid pairs).

| Gate | Continue only if | Stop if |
|---|---|---|
| Data | usable regions are the gate: every sampled extra-layer frame has a present tag, a known decodable format/extent, a decode case matched and a copy taken; inside the regions RG-MC actually uses (active tiles + one-tile halo + candidate source pixels) >= 95% of samples are valid and agree with the tile residual; after camera subtraction, >= half of sampled play frames have a coherent residual region of >= 500 px with shift >= 1.5 px/frame. Whole-frame valid/invalid coverage and active-tile fraction are logged as diagnostics only, not gates (sky, particles and effects may legitimately lack vectors) | vectors zero, camera-only, wrong convention, no decode case matched, or mostly invalid in the usable regions (including when DLSS is off and there was no evaluate to copy on); typical residual < 1 px |
| Performance | added median <= 0.30 ms, added p95 <= 0.50 ms on the same captured frames; extra pictures per second at least the base run's; no new missed refresh slots over 10 minutes | added p95 > 0.50 ms; the layer loses slots |
| Visual | preferred or equal in >= 60% of at least 20 valid pairs; worse in <= 15%; preferred in >= 70% of the straight-moving enemy/vehicle subset | trailing smear or edge tear judged worse than the 30 Hz lag; marginal (50-60%) -> keep off, publish the negative result, no threshold tuning |

Reading the result: the data gate decides first; if it fails, the batch's other parts stay off by default and
the session log is the record. If data and performance pass and visual fails, the feature stays off and the
finding is written into the research note's successor (a new dated note, not a rewrite). If all three pass, the
next step is a separate decision about enabling it for extra-layer pictures only, never for real frames.

## Build, tests and rollback

- Working rule for this milestone: the whole batch is written first, then the offline suite is run once, then the
  build is copied to the game folder and the session is played. Small edits inside the batch are not each
  followed by a build or a test run.
- Local sequence, once at the end: build\prepare_local.ps1; build\local_test.cmd (BUILD_OK, RUN_EXIT=0, all
  PASS, 0 FAIL, no new warnings); build\make_addon.cmd (ADDON_BUILD_OK, COPIED_TO_GAME, 0 add-on warnings).
- Rollback: base is a06666a. The batch is one or two commits; reverting them restores today's add-on exactly.
  With the setting off there is no config change to undo; remove the capture folder (outside the repository).
  If the experiment is rejected, the setting stays off and the research note records the result; code removal is
  a separate decision.

## Open questions and risks

1. MVec format and convention: format, channel order, Y direction, units, mvec_scale value, whether
   camera_motion_included is set, with DLSS on and off, at 1080p and after a resize. Item 1's log answers these;
   the synthetic check fixes the formulas, but the game's own convention can only be confirmed from the log.
2. The tag's lifetime and binding: whether the game's MVec tag is set before the frame's DLSS evaluate (the copy
   there depends on it) and whether the copy on the evaluation command list is ordered before any reuse. If a
   session stretch has no evaluate (DLSS off), no vectors are captured for it and the log counts those frames.
   The raw-unit summary: whether the game's buffer is pixel-space or normalised, and the sign/Y/jitter convention,
   are pinned from the logged values and a camera-turn sample, not assumed.
3. Camera translation in Bright Memory: the note measured 0.0 cm in its windows. Any translation in the session
   switches RG-MC off (by design); the log counts those frames so a mostly-translating session is visible in the
   result.
4. Tile gate missing thin or distant movers, and false pulls from mismatched vectors at overlaps: the gate's
   numbers are from the note's estimates; the visual gate is the judge, and a fail is not rescued by tuning in
   the same session.
5. Capture readback can stall the present if done on the wrong frame: readback runs only on capture frames, after
   both passes' timing is recorded, and is excluded from the performance numbers.
6. The copy texture and new constants are add-on-owned state: they must follow the same per-device lifecycle as
   the other per-frame textures (made on the device, cleared with the frame, let go in release), or the P0-4
   work is undone. check_released covers them offline.
7. One session is one sample: the gates say "continue", not "proven". If the visual result is marginal, the
   honest outcome is a negative note.
8. Offline checks prove logic and formulas, not GPU behaviour: shader compilation, register pressure and the cost
   on the 1050 Ti are only known from the session's fence timings.

## Addendum: the vector direction (30 Dec, after review)

DLSS motion vectors are current to previous: adding the vector to a pixel's place gives where that pixel was in
the previous frame. The shader's decode and camera field already followed that convention, so the residual r is
current to previous too, but the candidate q_c = p - alpha * r_tile and the fixed-point step
q <- lerp(q, p - alpha * r(q), 0.7) above were written for previous-to-current vectors, as
docs/research/single-frame-motion-aware-reprojection.md line 75 assumed ("Streamline vectors normally run
previous-to-current"). With the real convention an object moving right was sampled to its right and shown alpha
game frames further left. The synthetic checks did not catch it because they fixed tile_r = (10, 0) and expected
q = pf - 5 rather than deriving the vector from an object's places in two frames.

Fixed: q_c = p + alpha * r_tile and q <- lerp(q, p + alpha * r(q), 0.7) in src/shaderwarp_shader.inl and in the
mirror in tests/shaderwarp_math_check.py; the cap is on the length and is unchanged. The mirror now also derives
the vectors from a known moving object (frame N-1 holds it 12 px left of its place in frame N, so the vectors on
it in frame N are (-12, 0) and the background is (0, 0)): the tile gate finds (-12, 0); an output pixel on the
object takes its source 6 px behind it at alpha 0.5 (814.5 for 820.5); the trailing strip takes the background
behind the object, the leading strip the object's front edge; far background is left alone; and the same holds
with the camera turned 2 degrees and camera_motion_included set. With the old signs the object check gives 826.5
and the leading strip is rejected, so the new checks fail on the old code. The Python check runs in CI only (no
Python on the local machine); its numbers were checked in a line-by-line mirror of the same functions.

Still open, before any play session:
- ~~How MVec gets copied on the GTX 1050 Ti.~~ Addressed by the copy at the present and the readback proof (see
  `docs/advanced.md` and the addendum at the end of this file); the session that took the proof is described
  there. In the 30 Dec earlier session log the game tagged MVec (tag 1) every frame at 1920x1080, state 0xC0,
  but every slEvaluateFeature call was a Reflex marker: no DLSS/DLSS-RR evaluate, so copy_mv never ran.
- The 2.x path (on_set_tag, on_evaluate_feature) neither stores the MVec tag nor copies it; motion-aware is 1.x
  only. Bright Memory is 1.x, so this does not block that game, but it must be wired or documented.

## Addendum: the proof in a session, and the present copy's cost (30 Dec, evening)

First session with the present copy and the readback proof on (Bright Memory: Infinite, GTX 1050 Ti, about four
minutes, 3762 analysed frames): the copied vectors were valid and fresh. Verdicts: fresh 2402, still 1313,
stale 4, bad 0. Every analysed frame's tag was that frame's own tag (no tag 0, tag of an earlier frame 0, tag of
a later frame 0), no present found its slot busy, no tag was replaced before a copy. MVec was R16G16_FLOAT
(format 34) at the game's internal resolution, which changed during the run (1920x1080, 1280x720, 960x540,
1440x810, 1728x972). The user reported heavy stutter in that run.

The proof ran on every frame (a full readback and a log line each), and the slot check could wait up to 2 s for
the card, though the log shows that wait never timed out. Changed after that session:
- `ExtraMotionCapture=1` samples the proof: the first 16 copied frames, then every 8th; `2` or more proves every
  copied frame.
- The slot check does not wait any more: a slot whose last copy the card has not finished gives that frame no
  copy, drops its tag and is counted as slot busy; the wait event is gone.
- The present copy is timed; the report gives the calls and the average and longest time on the presenting
  thread.

Still open: whether the stutter came from the every-frame readback and logging or from the game itself (in the
session log the long present gaps cluster around 80-100 s and 140-160 s, where the field of view changed and
the internal resolution changed). A new session with this build, first with `ExtraMotionCapture=0` and then with
`1` or `2`, and the new present-copy times, decides it. Also unchanged: RG-MC extra pictures are refused
"extent is not the picture size" because the picture is 1920x1080 while MVec is at the game's internal
resolution; that is the RG-MC wiring's own issue, not part of this copy.

