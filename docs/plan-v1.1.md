# FrameWarp v1.1: work plan for one batch

Date: 30 December 2026
Base: main at 17f0c53 (the v1.0 batch is 580b09f, tag v1.0-beta; the build stays beta, not final 1.0).
Read for this plan: the 30 Dec session log (Bright Memory: Infinite, 13:58:27-14:02:30, 6100 lines,
ReShade.log next to the game's Binaries\Win64), docs/plan-v1.0.md (the check table and the rule for a missed
target), src/framewarp.cpp (Axis, steady_recent, measured, the fit ring).
Status: implemented in this commit (offline suite 42 PASS, local run). The play session was run on 30 Dec
(14:29:57-14:32:29): checks 1-8, 10 and 11 passed, 9 was missed (the rate window followed a fast-turn stretch;
fixed in v1.2, see docs/plan-v1.2.md), 12 late hand-overs 4 of 5586 and held up 4.

## In plain words

The 30 Dec session was real play on the v1.0 beta add-on (motion-aware was off, as it must be on the GTX 1050
Ti). The lifecycle work held: one exit sequence, no ERROR, no new add-on WARN, no card remakes. The calibration
targets were missed while the player flicked the mouse fast and toggled the scope between 90 and 57 degrees.

One thing the log shows plainly: during a fast flick the mouse's counts and the game's camera turn are not in
step. A flick's turn lands on frames that carry no counts, and every such frame cut trust by 6 ("cut by no
counts"): 83 cuts in four minutes, three in a row in a single flick (sideways 18 -> 12 -> 6 -> 0 at
14:02:00.36-01.46). v1.1 keeps a signed debt of what the counts foretold and the camera has not turned yet; a
turn with no counts that pays that debt off no longer cuts trust.

## What the 30 Dec session showed

Passed checks 2, 7, 8, 10, 11 and 13. Missed 1, 3, 4, 5, 6, 9 and 12:

- 1: game-made pictures about 586 of 6924 shown (8.5%), in 12 of 30 intervals (target 2% or less, at most 3
  intervals, startup only).
- 3: "the mouse not trusted to turn the camera" 589 against 3141 warped (15.8%, target 5% or less).
- 4: "on" reports where both axes are below trust 12: 8 after the first field-of-view-90 sample (target 0).
- 5: "on" reports with warped 0 and 25 fps or more: 13:59:44.2, 14:00:54.4, 14:02:06.9 (2 outside startup).
- 6: same-way MISSED samples of 6 counts or more: 53 (target 5 or fewer; 29 Dec baseline 43).
- 9: rate at a 90-degree view: sideways out of band 98 of 655 (settled 0.08712), up and down 300 of 524
  (settled -0.06098); up and down 36.5% off at the late field-of-view lines.
- 12: layer slots late 4, layer thread held up 21 of 8540 (target 0 and 0).
- trust lines: 83 cuts by no counts, 11 cuts by two misses in a row, 523 raises, 94 kept while settling.

Where the 53 same-way misses are (counted frames of 6 counts or more, turn the same way as the counts foretold):

| Time | Count | What the lines say |
|---|---|---|
| 14:00:44.66, .69 | 2 | fit 1.73 and 1.76 against a rate of 0.03485 deg a count; two in a row cut trust 19 -> 13; the window's median flipped to 0.06953 in the same call as the second |
| 14:00:51.9-52.9 | 27 | counts 10-292 a frame, camera turn a few thousandths of a degree to 0.17 (one jump of -24 deg at 52.73): the mouse moved, the camera did not. The pause/menu before the alt-tab; MISSED is the intended answer |
| 14:01:09.7-12.8 | 23 | first frames after the alt-tab (game at 6 then 23 fps): the window still held the pause's samples and the fit ring read 0.00 to 0.34, so follows was false until the ring refilled |
| 14:01:17.78 | 1 | fit 0.24 (pause samples still in the ring), rate 0.08749 against a turn of 0.1063 deg a count |

None of the 53 is a zero-count frame; P1 does not change them. What P1 changes is the drain between them.

## The v1.1 change: P1, credit a turn with no counts to what the counts foretold

Code: Axis (src/framewarp.cpp, struct Axis and constants OWED_KEEP / OWED_MOST next to FOV_SETTLE), measured().

Rule:
- Each counted frame of a settled view adds (what its counts foretold less what the camera turned) to a signed
  debt axis.owed, the old debt halved first (OWED_KEEP = 0.5), the debt kept within about 5 degrees
  (OWED_MOST). Positive debt: the camera has still to turn the way the counts pointed.
- A turn with no counts, outside settling, of the same sign as the debt and no larger than the debt plus 1.5 of
  the rate (the allowance one count gets), is kept: no trust cut, the debt drawn down by the turn, and the line
  says so: "Frame Warp trust: %s %d, kept, no counts, the turn is paid out of what the counts foretold (camera
  turned %.3f deg, %.3f deg of the debt left); sample %llu, fov %.1f, rate %.5f deg a count, window %d".
- Any other turn with no counts cuts trust by 6 as before and clears the debt. A cut by no counts clears it; a
  change of the field of view clears it; settling frames neither build nor pay it.
- The debt changes no counted-frame verdict, raise or cut, and no existing constant (TRUST_MOST, TRUST_ON,
  TRUST_CUT, FOV_SETTLE, SWAY, SHORT_MOST, LONG_MOST) changes its value.

Why the halving and the cap: the counts and the camera are out of step by a frame or two, so the debt is paid
within a few frames of a flick and should not linger. A pure running total could be built by one lag frame and
then forgive an unrelated turn much later; halving on every counted frame keeps its reach to about three
frames, and no debt is kept beyond 5 degrees.

## What v1.1 does not do (left for the next batch, with the reason)

- No change to the rate window, steady_recent (7 of the newest 8), the fit ring (said/did) or the verdict rules.
- The rate swing after the scope-out at 14:00:39.8 (57 -> 90 degrees) and the same shape at 14:32:07.937 in
  the v1.1 session (the window median voted a 0.70 stretch in): addressed in v1.2, see docs/plan-v1.2.md.
  The swing was: the view read 90.0 but the camera turned
  at the scoped rate (about 0.033 deg a count) for 3.4 s, then at 0.076-0.084. The window median followed at
  14:00:44.695 (9 of 15 agree). The two frames before it were MISSED because the fit ring, still holding the
  0.033 samples, read 1.73 and 1.76 (over LONG_MOST = 1.6) and steady_recent did not hold yet. Clearing the fit
  ring when the rate changes would not have stopped that cut: the first MISSED (sample 1184, fit 1.73) is judged
  before the median flips, and its own 182 counts are what lift the ring over 1.6.
- No rule for a counted frame whose turn is the other way from its counts (72 counted samples of 6 or more
  counts in the session, mostly the first frames of a new flick still carrying the last flick's turn). Forgiving
  them would also forgive a camera the mouse does not drive (a scripted scene, a vehicle), which is what the
  trust measure is for.
- The 27 misses at 14:00:51.9-52.9 are the pause: the camera was not following the mouse, and the calibration
  should not trust the mouse there.
- The 24 misses after the alt-tab are stale samples: the window ring and fit ring still held the pause's frames,
  and the view's rate before the pause (0.07786 and -0.05537) while the camera was turning at about 0.0875 both
  ways after it. A rule that drops the window and settles again after a stall (no frames for half a second or
  more) is a candidate for the next batch; it was left out here because the alt-tab intervals are set aside in
  the checks and it would add a time input to measured() and both its callers.
- Check 12 (4 late layer hand-overs, 21 held-up of 8540) is layer timing, outside the calibration; not examined
  in this batch.
- Motion-aware stays off by default; its play session is still blocked on the GTX 1050 Ti (no DLSS, and the
  vectors are only copied on a DLSS evaluate). No shader or warp change; no config, setting or saved data
  change.

## Offline test

New test_cal_fast_turn() in tests/cal_tests.h, called from tests/camera.cpp after test_cal_rate_change():
1. the 14:00:44.03-44.23 shape: three lag frames (+6, +2, +2 counts turning -2.20, -2.08, -1.23 deg) leave a
   debt; a turn with no counts the same way (+0.844 deg) is kept with trust still 24 and the new line;
2. a further 1.50 deg turn with no counts inside the debt plus the allowance is kept; the next (1.50 deg
   against under 1 deg left) cuts 6 and clears the debt;
3. a turn with no counts the other way from the debt still cuts and clears it;
4. the debt is capped at OWED_MOST: 100 counts against a still camera, 4.9 deg kept, 6.0 deg cuts;
5. a change of the field of view (90 -> 57) clears the debt and settling frames do not build a new one.

Existing tests unchanged and passing: in test_cal_state the zero-count turns are -0.5 rad (28.6 deg), far over
OWED_MOST plus the allowance, so they still cut; test_cal_rate_change keeps its made-up frames saying what they
did before. Local run: build\prepare_local.ps1 -> build\local_test.cmd -> BUILD_OK, RUN_EXIT=0, 42 PASS lines
in build\ct_run.log (41 at the base commit plus test_cal_fast_turn). tests/prepare.py and
build/prepare_local.ps1 are not changed in this batch (no log line moved); python tests/shaderwarp_math_check.py
is unchanged (no shader change).

## How the next session is checked

One play session on the new build, played as usual; the same v1.0 table. Lines to compare with the 30 Dec log:
- "cut by no counts" during flicks should now read "kept, no counts, the turn is paid out of what the counts
  foretold (camera turned X deg, Y deg of the debt left)"; the examples to match: 13 -> 7 -> 1 at
  14:00:44.76-.80 and 18 -> 12 -> 6 -> 0 at 14:02:00.36-01.46.
- A "cut by no counts" with no debt open still reads as before, and a turn the other way from the debt still
  cuts. Every cut and raise still has a listed cause.
- Checks 3, 4 and 5 should move where the 30 Dec drain came from these cuts; checks 6, 9 and 12 are not
  addressed by this batch and are expected to look like 30 Dec.
- A missed target in a burst with no field-of-view change is a new defect for the next batch, with the lines
  around it kept as written (plan-v1.0).

## Build, tests, rollback

1. build\prepare_local.ps1 -> build\local_test.cmd: BUILD_OK, RUN_EXIT=0, 42 PASS.
2. build\make_addon.cmd: ADDON_BUILD_OK and COPIED_TO_GAME, 0 warnings in build\addon_build.log. This replaces
   the add-on in the game folder.
3. Rollback: git revert this commit, then build\prepare_local.ps1, build\local_test.cmd (41 PASS),
   build\make_addon.cmd. Nothing else to undo; tag v1.0-beta stays at 580b09f.

## Risks

1. The debt is a heuristic: a turn with no counts in the direction of a pending debt (up to about 5 degrees plus
   the allowance) is kept without a cut once. It is bounded by OWED_MOST and the halving, and cleared by a cut
   by no counts and by a field-of-view change. A scripted camera move in the same direction within a frame or
   two of a flick would be kept once in the same way.
2. Trust can sit higher right after a flick than in v1.0, because the zero-count cuts that drained it are kept
   while the debt pays them. Counted-frame verdicts, raises and cuts are untouched.
3. Offline tests prove the rule's arithmetic, not that the targets pass in play. One session is one sample.
