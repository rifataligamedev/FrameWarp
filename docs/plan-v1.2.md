# FrameWarp v1.2: hold the rate window while the camera is in a short or long stretch

Date: 30 December 2026
Base: main at 93f0aa9 (the v1.1 batch; the v1.0 batch is 580b09f, tag v1.0-beta; the build stays beta, not
final 1.0).
Read for this plan: the 30 Dec session log, second session on the v1.1 build (Bright Memory: Infinite,
14:29:57-14:32:29, ReShade.log next to the game's Binaries\Win64), docs/plan-v1.0.md (check 9 and the rule for
a missed target), docs/plan-v1.1.md, src/framewarp.cpp (measured, the fit ring said/did, steady_recent).
Status: implemented in this commit (offline suite 43 PASS, local run). The play session to confirm it has not
been run yet.

## In plain words

The v1.1 session passed checks 1 to 8, 10 and 11, and missed check 9 (the rate at a 90-degree view). At
14:32:07.937 the rate window voted both axes to a new rate in the same frame, from a short stretch of fast
turns (the camera turned about 0.7 of what the counts foretold at the rate in use): up/down -0.07847 ->
-0.05392 (fit +0.70 +/- 0.10, 9 of 15 agree) and sideways 0.08831 -> 0.07289 (fit +0.64 +/- 0.05, 9 of 15).
Sideways climbed back to its old value in about a second; up/down did not (it settled at -0.06071, 32% below
its own settled 90-degree value of about -0.0893), and every field-of-view line after 60 s read that rate.

v1.2 stops the window from taking a rate from a stretch: its median vote is taken only while the fit over the
last measured frames says the camera turned what the counts foretold at the rate in use (within 15% of one)
and every sample in that fit ring lies within 15% of the middle being voted on. A rate far from the one in use
(over 1.6 times or under 0.3 times it) still takes over through steady_recent, and a new view (a field of view
change, which empties the ring) still learns its rate while it settles.

## What the 30 Dec session showed

The v1.1 session (14:29:57-14:32:29, about 2.5 minutes, motion-aware off as it must be on the GTX 1050 Ti):
- checks 1-8, 10 and 11 passed; check 12 late hand-overs 4 of 5586, layer thread held up 4;
- trust lines: 31 cuts by no counts (2 of them large), 7 "kept, no counts, the turn is paid out of what the
  counts foretold", 48 "kept, no counts while settling", 0 cuts by two misses in a row;
- no Frame Warp WARN or ERROR.

Check 9 (rate at a 90-degree view against the axis's own settled 90-degree value, every field-of-view line
after 60 s; the settled values from the session report: sideways about 0.0895, up/down about -0.0893):

| Time | Line | Sideways | Up/down |
|---|---|---|---|
| 14:32:09.504 / 09.505 | 90 -> 57 | 0.08156 (-8.9%, inside) | -0.06071 (-32%, outside) |
| 14:32:10.505 | 57 -> 90 | 0.09034 (+0.9%) | -0.06071 (-32%) |
| 14:32:12.746 | 90 -> 57 | 0.09034 (+0.9%) | -0.06071 (-32%) |
| 14:32:13.371 | 57 -> 90 | 0.09034 (+0.9%) | -0.06070 (-32%) |
| 14:32:13.807 | 90 -> 61.8 | 0.09034 (+0.9%) | -0.06070 (-32%) |
| 14:32:14.306 | 61.8 -> 90 | 0.09034 (+0.9%) | -0.06070 (-32%) |

What happened before those lines: at 14:32:07.937 the window voted both axes in the same frame, each with 9 of
15 agreeing and a fit well away from one (up/down fit +0.70 +/- 0.10, sideways fit +0.64 +/- 0.05; the rate
lines carry the fit). The old code took the rate from the window's middle whenever 60% of the window agreed,
however far the fit was from one. Sideways then came back by small votes (08.703 0.07392, 08.771 0.07868,
08.871 0.08012, 08.971 0.08156, and 0.09034 by 10.505); up/down came part of the way back (08.871 -0.05868,
08.904 -0.05952, 08.938 -0.06071) and stayed there. plan-v1.1.md lists the same shape at 14:00:44.695 in the
first 30 Dec session (the window median followed 57 -> 90 scope-out at 0.033 x base).

## What changed

- New constant RATE_CLOSE = 0.15 (no existing constant changes value).
- In measured(), the window median vote is taken only when the fit ring holds fewer than 8 samples yet (an
  axis still learning, or a new view whose ring a field of view change has just emptied), or all of:
  1. the fit over the ring is within RATE_CLOSE of one: the camera turned what the counts foretold at the
     rate in use;
  2. every sample in the ring (up to 32 samples) lies within 15% of the middle being voted on.
  The ring is written before the fit is worked out (so the fit includes this frame), as before; settling
  frames and frames of the new view do not feed it; a field of view change empties it, as before.
- steady_recent (7 of the newest 8 agreeing on a rate of their own) is not gated; a rate over LONG_MOST (1.6)
  or under SHORT_MOST (0.3) of the one in use still takes over at once, as before.
- No new setting, config key, saved data or log field; the format of every log line is unchanged.

Why condition 2: the fit alone is not enough once the ring holds history. Simulated on the code's own rules
(ring 32, window 15, same counts): after 32 frames at the rate in use, 10 frames at 0.70 of it left the fit
at 0.97 (within RATE_CLOSE of one) because 22 of the 32 ring samples were still at the rate in use; the plain
fit gate voted the 0.70 rate at the ninth frame (9 of 15 agree). Once the rate was 0.70, the camera's return
to the rate in use did not bring it back: the fit was 1.25, away from one, so the window could not vote it
back, and steady takeover needs a share over 1.6 or under 0.3. Condition 2 (the ring holds 22 samples at the
rate in use, farther than 15% from the short middle) holds that vote back, and also holds back the leftover
short middle while the window turns back to the rate in use.

What still changes: a lasting change within about 15% of the rate in use, where the ring's older samples lie
within 15% of the new middle (for example 0.88 or 1.12 of it), is voted in at the eighth frame and voted back
in eight frames when the camera returns (test part 3 below).

## Limits

- A lasting change more than about 15% from the rate in use (for example 0.8 of it) is not followed by the
  window vote once the ring holds samples at the old rate; only a settling window (new field of view) or
  steady takeover (over 1.6 or under 0.3 of the rate in use) can take it over. For a 0.70 share neither
  applies.
- A rate once in use that is more than 15% from what the camera actually turns cannot be voted back by the
  window (the fit is away from one); only settling or steady takeover fixes it.
- Check 9 with this change: the 14:32:07.937 votes would not be taken. The up/down rate at the late
  field-of-view lines would then be the scope-out guess in use before the vote, -0.07847 (the scope-out guess
  at 14:31:44.787 was -0.07888), which is about 12% below the early settled -0.0893, so it is still outside
  the 10% band; check 9 is not expected to pass from this change alone.
- After a stretch the window's middle takes until the newest 8 of its 15 samples are clean (and the ring well
  past the stretch), so the vote comes back a few frames after the camera does.

## Offline test

tests/cal_tests.h, tests/camera.cpp; local run build\prepare_local.ps1 -> build\local_test.cmd: BUILD_OK,
RUN_EXIT=0, 43 PASS lines in build\ct_run.log (42 at the base commit plus test_cal_rate_hold).
- test_cal_state step 9: 15 fast frames at 0.8 x base. The middle turns short at the ninth frame, the fit is
  0.94 (and 0.91 at the fifteenth), inside RATE_CLOSE, but the ring holds 23 (then 17) samples at the base
  rate, so no vote: all 15 are short, the rate stays, no trust lost; 9 base frames are foretold, no vote.
- test_cal_state step 12: ring emptied by a scope toggle, then 12 fast frames at 0.38 x base: the middle turns
  at the ninth frame but the fit is 0.38, away from one, so the rate stays; two open (sway) and ten short.
- test_cal_rate_change (a): a new view's 8 settling frames still vote its rate in (ring empty, not fitted);
  (c): ten frames at the old 0.4 x base rate no longer vote it back (fit 0.78 to 0.76 at the two frames that
  qualify), all short, the rate stays.
- test_cal_rate_hold (new, held = 0.07847 deg a count):
  1. ten frames at 0.70 x held: all short, the rate stays, no rate or trust line (fit 0.97, ring holds 22 at
     held);
  2. ten frames back at held: all foretold, the rate stays; the stale short middle is not voted at frames 1
     to 6 (ring holds 10 short samples; fit 0.97 to 0.96);
  3. a lasting 0.88 x held change (counts +/-500): first 8 short, the eighth votes 0.07847 -> 0.06905 with
     15 of 15 agreeing and fit +0.92, the next 4 foretold; back at held: 8 long, the eighth votes
     0.06905 -> 0.07847 with fit +1.06, the ninth foretold.
tests/prepare.py and build/prepare_local.ps1 are not changed in this batch (no log line moved); the shader
maths check is unchanged (no shader change; runs in CI only).

## How the next session is checked

One play session with the new build, played as usual; the same v1.0 table, check 9 in particular:
- "Frame Warp rate: ... window median" lines at fov 90: the fit printed on each should be within 15% of one;
  none should follow a short stretch inside 0.3 to 1.6 of the rate in use.
- the rate read on the "field of view went from 90.0 to ..." lines, against the axis's own settled 90-degree
  value.
- no new Frame Warp WARN or ERROR; no change to any other check.

## Rollback

Revert this commit: the code is as at 93f0aa9 (42 PASS) and the rate window follows stretches as before.
