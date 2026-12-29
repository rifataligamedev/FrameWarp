# FrameWarp v1.0: work plan for one batch

Date: 29 December 2026
Base: v0.5, branch main, commit 4c9c03c ("v0.5: refresh-paced extra layer, BGRA swap chains, steadier calibration"), clean tree.
Read for this plan: src/framewarp.cpp (v0.5, 13,824 lines), tests/, the build scripts, docs/ (including
docs/research/framewarp-improvement-research.md) and the 29 Dec play log (ReShade.log in the game's Binaries\Win64 folder:
3,157 lines, 23:59:53-00:09:17, one session, one D3D12 device from 00:04:32 to exit).
Status: plan only. No code, test or other file has been changed.

How to read the evidence: times are log timestamps (hh:mm:ss); "sN" is the calibration sample number printed on the
"Frame Warp calibration:" line; code references are file:line and function. "(inference)" marks statements worked out
from the code and the log, not printed by v0.5.
"Gameplay" below is 00:04:30-00:09:17. It includes the startup learning (00:05:02-00:05:08), the pause
(00:06:47-00:07:12) and the F10 warp-off interval (00:08:37 "Frame Warp switched off (F10)" to 00:08:56). The four
"Frame Warp off:" reports (00:08:38-00:08:53) and the "turn latency ... (warp off)" lines (38.79 ms at 00:08:38,
46.37 ms at 00:08:43) belong to the F10 interval, not to a defect.

## In plain words

FrameWarp already works: while the mouse is moving, v0.5 warps almost every picture. From 00:04:30 to 00:09:17 the
add-on's extra layer showed about 9,440 pictures: about 8,780 aimed at the mouse as it was, and about 660 (7.0%)
left exactly as the game made them because the add-on had stopped trusting the mouse-to-camera calibration at that
moment. (These come from the per-second rates on the "Frame Warp extra:" lines times the time each line covers: see
the note under the baseline table.) Of the game's own frames, 609 of the 4,604 reported were left unwarped for the
same reason (the mouse was never "still" in this session).

Those ~660 + 609 come in short bursts. Each burst starts with a change of view (weapon sights or a scope going in or
out), which changes how far the camera turns per mouse count. The add-on throws away what it knew and re-learns, and
while it re-learns it makes three mistakes:

1. While the new view is settling, frames with no mouse counts still cut its trust, and silently. One scope-out at
   00:05:59 cost 18 of 24 trust points in two seconds, so the window then held the wrong rate with high trust.
2. When the game starts turning the camera at a steady new rate, far from the one the add-on learned, frames keep
   being judged by the old rate. At 00:06:06 trust went 22 to 0 in nine frames; the next five seconds had 106
   unwarped game frames and no warped game frames at all.
3. The "is the camera following the mouse at all?" check (the follow fit) is fed by frames too small to measure and
   by frames from the unsettled view. At 00:06:23 one settling frame and three 2-3 count frames held that check just
   under its 0.3 limit for eleven frames; trust went 23 to 0 in about ten frames (00:06:29: 88 unwarped frames,
   17 of 33 pictures made by the game).

v1.0 fixes these three things in the calibration, and nothing else in the warp path. Targets to check in one
session (targets, not promises: see "How the single test session will be checked"): most of these bursts disappear;
the game-made share falls from 7.0% toward about 1-2% (startup only), unwarped-for-trust game frames from 13.2% to
under 5%, and no report interval shows both axes unusable. A fourth change makes device destruction release
everything the add-on made on the device (today most of it is left behind; not exercised in this log, one device ran
the whole session). A fifth, log-only change names the cause of every trust change and rate change, so that one test
session can be checked without guessing.

What v1.0 will not do: no new thresholds, no tuning of the existing ones, no change to the warp, the layer, the
pacing, the HUD or the extra-frame path, and nothing from the "not recommended" list in
docs/research/framewarp-improvement-research.md section 6 (see "What v1.0 will NOT do").

## Where v0.5 stands (baseline, 29 Dec session)

| What | v0.5 on 29 Dec (gameplay 00:04:30-00:09:17) | Source in the log |
|---|---|---|
| Extra layer | 53 report intervals; about 9,440 pictures shown = about 8,780 warped to the mouse + about 660 as the game made them | "Frame Warp extra:" (src/framewarp.cpp:9732) |
| Windows with a game-made picture | 15 of 53 intervals (28%); 15 of 50 (30%) outside the three empty F10-off intervals | "Frame Warp extra:" |
| Windows with nothing shown | 6: 07:02, 07:07, 07:12 (pause) and 08:43, 08:48, 08:53 (inside the F10-off interval: layer hidden, 0 shown, 0 game-made) | "Frame Warp extra:" |
| F10-off interval (08:37.266 "switched off (F10)" to 08:56.496 "switched on (F10)") | no picture shown on the extra layer: the three intervals wholly inside it read 0 shown and 0 game-made. The 08:38 report (covering 08:33.3-08:38.3) holds 75 game-made pictures (15 a second) and 75 game frames the mouse was not trusted for, all from 08:33.3-08:37.3 before F10 (trust 0 at 08:35; "75 the mouse not trusted" on the 08:38 off report). The 08:58 report's 95 pictures are all after 08:56.5 | "Frame Warp extra:", "Frame Warp off:", calibration line 00:08:35 |
| Game-made pictures by cause (pictures; the numbers in brackets are the rates as printed, a second) | startup 65 (04:38: 5, 05:04: 7, 05:09: 1); defect A 197 (06:04: 15, 06:09: 21, 06:14: 3); defect B and recovery 231 (06:19: 8, 06:24: 2, 06:29: 17, 06:34: 11, 06:57: 8); late-session dips 170 (08:13: 8, 08:18: 7, 08:28: 4, 08:38: 15, the last before F10, not in it) | "Frame Warp extra:" |
| Game frames | 49 "on" reports: warped 3,995; mouse not trusted 609 (startup 86; 3 at 05:09; 428 in 06:04-06:57; 92 in 08:13-08:28); mouse still 0; no camera, no depth, too far, failed: 0. The four F10-off "off" reports are not counted here (the 08:38 one holds 8 warped and 75 not trusted from before F10) | "Frame Warp on:" (src/framewarp.cpp:9539) |
| Reports with both axes below trust 12 | 06:09 (0/0), 06:24 (2/0), 06:29 (0/1), 06:34 (0/0); plus startup and pause reports | "Frame Warp on:" |
| Calibration MISSED samples | 178 logged: 74 tiny (under 6 counts), 28 camera still (mostly pause), 33 opposite sign (genuine), 43 same-way with 6 counts or more (25 share over 1.6, 14 share 0.3-1.6, 4 share under 0.3) | "Frame Warp calibration:" (src/framewarp.cpp:1422) |
| Clean stretches | 05:09-06:00, 07:17-08:13, 08:58-09:13: trust 24/24, 0 not trusted, 0 game-made; 08:58-09:13 shown 59, warped 59, made 0 | "Frame Warp on:", "Frame Warp extra:" |
| Layer pacing | paced 1 refresh per picture, hand-over 0.3 ms after the boundary on average (least 0.162, most 0.764), 0 late of 257, layer thread held up 0 times; game presents 9.677 ms after the boundary | "Frame Warp slots:" |
| Exit | "Unloading add-on" 00:09:16.730; WARN "Reference count for ID3D12Device7 object ... is inconsistent (155)" 00:09:16.734 | ReShade.log tail |
| Warnings | 3 WARN, 0 ERROR: the exit one above, and at 00:04:32 "Skipping swap chain because it was created without a proxy Direct3D device." and "Reference count for IDXGIFactory5 ... inconsistent (4)." | ReShade.log |

How the baseline was counted: the "Frame Warp extra:" line prints rates (pictures a second) over the time since the
previous report (seconds = now minus the last report line, src/framewarp.cpp:9476), rounded to whole pictures a
second. A count is rate x that time, summed over the 53 intervals from 04:33 to 09:13: good to roughly +/- 20
pictures, at most about 130 if every rate rounded the same way. The intervals are about 5 s while the layer is
shown and longer when it is hidden for a while (04:43-04:59: 15.9 s; 06:34-06:48: 13.7 s), so they are called
"report intervals", not five-second windows. Excluding the F10-off interval by timestamp changes no picture total:
nothing was shown on the extra layer while the warp was off (the layer is hidden; the three wholly-inside reports
read 0 shown), so the intervals touching the F10-off ends keep the pictures shown on the warp-on side. The
exclusion only takes the three empty intervals out of the window denominator: 15 of 50 instead of 15 of 53, or
15 of 47 (32%) if the three pause intervals are set aside as well. The "on" report totals already leave the four
F10-off reports out.

## What limits the benefit today

### F1. Silent trust cuts from frames with no mouse counts, including while a view settles (defect C)

Code: measured() src/framewarp.cpp:1215-1427. The settling flag is set at :1262 (`settling = axis.settle > 0`), and the
zero-count branch at :1263-1270 cuts trust by TRUST_CUT (6, :1163) whenever the camera turned more than 0.01 rad,
then returns at :1270, before the settling verdict (:1315-1320) and before the log line (:1416-1426). Every other
trust change either raises trust on a foretold frame (:1370) or follows a MISSED verdict (:1375-1379), and every
MISSED verdict is printed (:1417). So the zero-count cut is the only silent trust change, and zero-count frames never
appear in the calibration log at all (they return before the sample counter at :1416).

Evidence (29 Dec log):
- 05:59:59, "field of view went from 57.0 to 90.0 degrees ... trust 22 of 24, 8 samples to settle" (sideways). At
  06:02, s880 is the 6th in-window sample after the change: "open (settling), window 6, trust 4 of 24, 2 to settle".
  No foretold sample in between (all open), no MISSED line: 22 -> 4 is three silent cuts in six samples (inference).
- 05:06: SW s56 is MISSED with trust 24 (first miss, no cut, bad = 1); SW s57 is foretold and prints trust 13. The
  same on up/down: UD s59 MISSED, trust 24; UD s60 foretold, trust 13. 24 - 12 + 1 = 13: two zero-count frames with a
  camera turn on each axis between the two samples (inference: the turn of the -1,824 count flick at s56 lands on
  frames the mouse reported no counts for). This one is outside any settling, so P0-1 does not fix it (see "What v1.0
  will NOT do").
- The same fingerprint (trust falling by multiples of 6, no MISSED line in the gap, the next "Frame Warp on:" report
  showing the lower trust) appears after field-of-view changes at least eight times: around 05:42-05:45, 05:54-05:56,
  05:59-06:02, 07:41-07:43, 08:00-08:02, 08:13-08:14, 08:32-08:35 and 08:40-08:41. The clearest late one: FOV up/down
  90 -> 60 at 08:32 with trust 24; s2480 at 60.0 deg is "open (settling)" with trust 12; the FOV line at 08:35
  (60 -> 90) prints trust 0.

### F2. A steady new rate is only learned after the 15-sample vote flips, and the frames before that are missed (defect A)

Code: the rate window (Axis.window[15], src/framewarp.cpp:1143-1145) takes every in-window sample (6 to 4,000 counts,
:1271) at :1393-1397 and adopts the median only when at least 8 samples exist and 60% of them agree within 15% of
the median (:1398-1413). The verdict for a frame is computed before that update (:1280-1364) and against the old
rate. A same-way frame whose share (camera turn / foretold turn) is within SHORT_MOST..LONG_MOST (0.3..1.6, :1187,
:1313) is left open as short or long (:1353-1359); outside that band it is MISSED and two in a row cut 6 trust
(:1360-1364, :1373-1379). When the window holds a rate that is 2-3x too slow, every frame at the true rate is MISSED
until the vote flips.

Evidence (29 Dec log):
- 05:59:59 FOV 57 -> 90 (trust 22 on sideways). During the settle the window takes the 0.4-share frames of
  06:00-06:03 (short turns the game makes on fast turns; constant comment :1177-1186) and adopts 0.03465 deg a
  count by 06:03 (s895). Trust is already down to 8 (F1) and 0 on up/down.
- 06:03: SW s895, s896, s897, s901 and UD s838, s845, s846, s853, s856 are MISSED at share 2.0-2.6x (up/down 0.3-0.6
  on the way there). SW s920 is "open (long)".
- 06:06: SW s921-s929 (counts -78 to -144) are MISSED at share 2.09-2.62x of 0.03465; trust is 0 at s921 already and
  the cut rule keeps it there. s929 prints the new rate 0.08073 (the vote flipped after 9 new samples in under a
  second). At 06:09 the "on" report reads warped 0, not trusted 106 of 150 presents; at 06:04 not trusted 74. The
  extra layer in those windows: 06:04 shown 33 = 18 warped + 15 game-made; 06:09 shown 30 = 9 warped + 21 game-made.
- 06:14 trust is back at 24/24 (s960).

### F3. The follow fit is fed by frames it cannot learn from (defect B)

Code: the fit ring `said[32] / did[32]` (src/framewarp.cpp:1150-1151) is filled at :1283-1287 for every frame with
non-zero counts once the axis is known, before the verdict. The fit is a least-squares line through the origin over
the ring (:1290-1309); it decides `follows` (fit inside 0.3..1.6, :1313), and a same-way frame outside the sway band
is left open only when `same_way && follows` (:1353). The fit also has to be more than max(0.15, 3.5 x unsure) away
from 1 before a frame inside the sway band is held against the mouse (:1337). The ring therefore takes three kinds
of frame that say nothing about the mouse's rate: counts under 6 (which the window itself refuses, :1271), counts
over 4,000, and samples during the 8 settling samples after a field-of-view change (verdict "open (settling)",
:1315-1320, yet still appended).

Evidence (29 Dec log, 06:20-06:34):
- 06:20 FOV 90 -> 57 (SW trust 23), 06:21 FOV 57 -> 90 (SW trust 21; the ring is cleared at :1251-1253).
- s1120 at 06:23: counts -32, camera +0.8130 deg (the other way), "open (settling)", window 8. It is appended.
- s1121, s1122, s1123: counts -2, -3, -2, camera +0.5145, +1.2655, +0.3728 deg (the other way), MISSED (tiny, no
  cut). They are appended.
- s1126-s1136 (counts +10 to +84): camera turns the same way as the counts at share 0.35-0.41 (s1126 0.40, s1127
  0.38, s1130 0.35, s1131 0.35, s1132 0.35, s1134 0.41, s1135 0.39, s1136 0.37). All eleven are MISSED at rate
  0.08314. Trust: 21 -> 23 (s1126) -> 17 -> 11 -> 5 -> 0 (s1135). Window: 06:29 warped 30, not trusted 88; 06:34
  warped 0, not trusted 53. Extra layer: 06:29 shown 33 = 15 + 17 game-made; 06:34 shown 30 = 20 + 11.
- Reconstructing the fit from the logged counts and turns only (the fit is not logged; a few samples between s1123
  and s1136 are not in the log; inference): with s1120 and the three tiny frames in the ring it starts at about 0.00
  at s1126 and creeps up to about 0.30 by s1134, sitting on the SHORT_MOST = 0.3 line while the shares themselves
  are 0.35-0.41. s1120 alone carries (32 x 0.08314)^2 = 7.1 deg^2 of weight with an opposite-sign contribution; the
  tiny frames carry almost none. Without s1120 and the tiny frames the ring holds only same-way 0.35-0.41 frames
  from s1126 on: fit 0.40 at s1127 and `follows` is true from the second fast frame.
- 06:47 (pause) s1225 and s1226: counts 641 in one frame, MISSED; the same kind of ring entry.
- After the pause: 06:56-06:57 UD s1160 trust 7, rate -0.09138, s1280 SW trust 24, and the 06:57 report still shows
  not trusted 38 and 8 game-made pictures (pause-exit ramp).

### F4. The up/down rate drifts at a settled 90-degree view

The window follows any lasting stretch of another share by design (:1177-1186, :1398-1413). In this session the
up/down rate at a settled 90-degree view fell from -0.09094 (05:09) to -0.08316 (06:04-06:09), -0.06469
(06:19-06:34), -0.08434 (08:08), -0.05915 (08:18, s2280), -0.05406 (08:28, s2423), while sideways stayed between
0.08592 and 0.09192 at 90 degrees over the same minutes. Each drop follows a low-share stretch the window voted in.
This is by design, not a bug on its own; what makes it expensive is F2/F3 (the way back to the true rate, and the
frames judged at 0.35-0.41 share of the drifted rate). P0-2 makes the way back a takeover instead of MISSED, and P1
prints every rate change with its cause ("window median" or "steady recent samples").

### F5. A single huge-count frame poisons the follow fit

Code: the fit weights a sample by the square of its foretold turn (:1297-1301), so one frame with a very large count
outweighs the rest of the 32-entry ring.

Evidence (29 Dec log, inference on the fit value): 05:06 SW s56 has counts -1,824 and a camera turn of -17.98 deg
(share 0.11; the game caps the turn). s62, s68, s74, s80 and s86 at 05:07 turn the same way as their counts at share
0.81-0.83 (inside 0.3..1.6, so they should be "open (short)") but are MISSED: s56 alone carries (1,824 x 0.0899)^2 =
26,900 deg^2 against about 220 deg^2 for the five others, holding the fit near 0.11. Trust recovers (17 -> 24) and
the window warps 137 frames at 05:14, so the cost is five MISSED samples and a short distrust after every such
flick. P0-2's grace rule (see below) leaves these frames open without touching the fit's arithmetic.

### F6. Device destruction releases only part of what was made on the device

Code: on_destroy_device (src/framewarp.cpp:13180-13210, registered :13649) calls forget_picture() (:9322-9369: waits
for the fences, releases the picture resources, the warp feature, the HUD-hold pictures, the gate and smear
pictures), releases the warp's device and the big-device textures and clears the depth copy. Nothing else is
released and no once-only flag is cleared. Left behind, all created on the device:
- own objects (:9385-9446): g_list, g_own[i].views / buffer / allocator (the views heaps are made in pass_objects,
  :5457-5470), g_fence, g_gate, g_done, g_sent_event and the card-watcher thread (:7851) that reads them; g_sent,
  g_sent_known; g_list_device (:4991) and g_game_device (:1445), which are only ever set when null (:3938-3939,
  :4220-4221, :10112-10119, :11851-11852, :9388, :11741);
- the 12 passes (:5355-5360, :5365-5366, made by one_pass from pass_objects :5439-5474) and g_passes_tried /
  g_passes (:5380) - pass_objects returns early while g_passes_tried is true;
- the BGRA back bridge (:5665-5673: read/write signatures, pipelines, views[4], targets; tried/ready), never remade
  by its own comment (:5662-5664);
- the edge smear (:5347-5351, made in smear_objects :6743+): signature, pipeline, g_smeared, g_smear_tried;
- the HUD-holding fallback (:9872-9882, made in hold_objects :9903+): g_hold_tried, g_hold_ok, signature, pipeline
  (hold_hud_forget, :9894-9901, is called by forget_picture but releases only the pictures and state);
- the plain capture fence (:8142-8143, :8164), the over queue and fence (:8241-8243, :8269-8270);
- the bare-HUD experiment (:11542-11550: list, allocators[8], views[8], fence, event, textures, g_bare_failed) and
  the HUD debug experiment (:11719-11729 plus the g_hud_pipelines map, :12338);
- the software calibration's own objects (g_cal: cal_objects :6119, cal_slot_objects :6173): cal_forget_all()
  (:6089-6116) exists for this and is called only from tests (tests/cal_tests.h:210, 301, 378, 421).

remake_own_objects() (:9451-9469) resets g_list and g_own (views, buffer, allocator) and calls own_objects(), but
leaves g_passes_tried true, so the views heaps that pass_objects made are gone and are not made again.

Evidence: none in this log - one device ran from 00:04:32 to exit, so the leftover state never met a second device.
The exit WARN "Reference count for ID3D12Device7 ... is inconsistent (155)" at 00:09:16.734 is the only visible
trace and may include references that are not the add-on's. This is a latent defect, listed as a todo, and is
verified offline only.

### F7. Trust changes cannot be verified from one session

Today the log shows trust as a snapshot on the "on" line (:9539-9562) and on the calibration line (:1422), and shows
every MISSED sample, but not why trust changed, not whether the cut came from zero counts, and not what the fit was.
F1 and F3 were found by subtracting printed snapshots; a single new session with a different fight would not be
readable the same way. P1 closes this with log-only lines.
## The v1.0 change

One batch: four P0 work packages (P0-1 to P0-4) and one P1 (P1-1). The four pending todos map to P0-3 (fit fed only
by frames of 6 counts or more), P0-2 (the window takes over a steady new rate instead of MISSED), P0-1 (settle guard
before the zero-count cut) and P0-4 (per-device lifecycle, remake_own_objects, offline check).
Order of work: P0-1, P0-3, P0-2, P1-1, then P0-4 (independent of the calibration changes).
Global stop-line for the batch: any P0 item whose offline test cannot pass without adding a new constant or changing
a trust constant's value is dropped from v1.0 and deferred to 1.1, and the rest is built without it. Anything
uncertain goes to 1.1; nothing half-done goes into the one batch.

### P0-1. Zero-count trust cut waits for the view to settle (defect C). Size S

Goal: a field-of-view change no longer drains trust while the new view settles.

Code: measured(), src/framewarp.cpp:1262-1270.

How: the settling flag already exists at :1262, one line above the zero-count branch. Cut only when not settling:

    if (counts == 0)
    {
        // Turned by something else (a scene, a pad, a vehicle): not the mouse's to foretell.
        axis.bad = 0;
        if (!settling && std::fabs(angle) > 0.01)
            axis.trust = std::max(0, axis.trust - TRUST_CUT);
        return;
    }

Zero-count frames still do not use up the settle count (only in-window samples do, :1391-1392): leave that as it is.
No other change in this branch.

Evidence: F1. Example: 05:59:59 FOV 57 -> 90, trust 22; s880 at 06:02 "open (settling), window 6, trust 4". The same
drop pattern follows most scope toggles in the record.

Risk and safety: during the 8 in-window samples after a field-of-view change (about 0.13 s of mouse motion at 60
fps; longer if the mouse is still), a turn made with no mouse counts no longer cuts trust, so trust can be up to 3
cuts higher than v0.5 at the moment settling ends. After settling the cut is exactly as before. No threshold changes.

Offline test: in test_cal_state() (tests/cal_tests.h:1239-1398), a new sub-test before sub-test 8: learn the rate at
90, take the axis to TRUST_MOST, change 90 -> 57, call measured(0, 0, -0.5, 57.0) four times and assert trust is
still TRUST_MOST and settle is still FOV_SETTLE (zero-count samples did not consume it); feed FOV_SETTLE in-window
samples at the scope rate (all open (settling), trust still TRUST_MOST, settle 0, rate = scope rate); then
measured(0, 0, -0.5, 57.0) cuts exactly TRUST_CUT and clears bad; a foretold frame (trust +1), then
measured(0, 0, 0.005, 57.0) (turn under 0.01 rad) cuts nothing. Existing sub-test 8 (settled zero-count cut,
tests/cal_tests.h:1330-1333) must pass unchanged.

Log lines to check: "the view's field of view went from ... trust N of 24, 8 samples to settle"
(src/framewarp.cpp:1256), the next "Frame Warp on:" trust values, and P1-1's trust lines: no cut caused by zero
counts while "to settle" is above 0; such frames read "kept ... settling".

### P0-2. A steady new rate takes over the window (defects A and B). Size M

Goal: when the camera turns at a steady new rate that is far from the rate in use (faster than LONG_MOST x, or
slower than SHORT_MOST x), the axis switches to it once 7 of the newest 8 samples agree (by the 8th agreeing sample
at the latest) instead of waiting for the 15-sample median to flip, and the frames of the change are left open
instead of MISSED, with no trust cut.

Code: Axis (src/framewarp.cpp:1138-1161; window ring :1143-1145, no new fields needed), measured() verdict
:1310-1364 and window update :1393-1413, constants SHORT_MOST / LONG_MOST (:1187), the 15% and 2e-5 values already
used by the vote (:1406, :1408), the FOV reset (:1245-1257).

How:
1. New helper next to measured(), steady_recent(const Axis &axis, double ratio, double &middle): takes the newest 7
   ratios stored in the window ring (when axis.count >= 7; read backwards from axis.next) plus this frame's
   ratio = angle / counts, sorts the 8 and takes middle = sorted[4] (the same middle convention as :1403 for 8
   values). agree = how many of the 8 are within 15% of |middle|. It is true when agree >= 7, |middle| > 2e-5 and
   middle has the same sign as axis.per_count. Computed once per sample, before the ring is written, and reused.
2. Verdict, the same-way branch only (:1353): "else if (same_way && (follows || steady))" -> verdict 0, left =
   share, same words as now ("open (short)" / "open (long)"). Opposite sign, camera still and the sway-band branch
   (:1333-1352, which still uses the fit) are untouched, so test 11 (tests/cal_tests.h:1371-1388) keeps its meaning.
3. Window update (:1393-1413): after the ring insert, and in addition to the existing median vote, if axis.known &&
   steady && (|middle| > LONG_MOST * |per_count| || |middle| < SHORT_MOST * |per_count|), set axis.per_count =
   middle. The median vote stays as it is and can still flip the rate the old way, so a wrong takeover is undone by
   the same vote that exists today.
4. FOV change (:1245-1257) already empties the ring.

Why this shape: the takeover fires only when the old rate would call the new frames MISSED (outside 0.3..1.6), so
the 0.8-share stretch of test 9 (tests/cal_tests.h:1344-1358) still goes through the existing vote, and that test's
short_of = 9 and per_count after 15 samples are unchanged. The same `steady` test is the grace for frames during
the change, so a steady same-way stretch whose fit is dragged under SHORT_MOST (defect B, F3) is left open instead of
missed.

Evidence: F2 (defect A timeline, s895-s960), F3 (defect B timeline, s1120-s1136), F5 (05:07 slices after the
s56 flick). 25 + 14 = 39 of the 43 calibration-caused MISSED samples are the same-way share ranges this change
targets.

Risk and safety: a steady same-way stretch that is not the mouse (a scripted camera move while the mouse counts stay
steady) could pull the rate to the scripted share. Limits: 8 in-window samples of 6 counts or more (about 0.13 s at
60 fps) that agree within 15%; same sign only; only when the new share is outside 0.3..1.6 of the current rate;
trust is never raised by it; and the 15-sample vote returns the rate to the mouse-driven value once mouse frames
come back. During a change that follows a field-of-view change (the defect A shape): the fit ring was emptied by
the view change and refills only from settled in-window frames (P0-3), so the first post-settle frames are open
because the fit is not ready yet (not fitted), the frames from the 7th agreeing sample on are open because `steady`
holds, and the window takes over on that 7th sample: expected 0 MISSED and no trust cut (test (a) asserts it).
A change with no view change (the return in test (c)) can still be MISSED in the middle before `steady` holds and
cost one cut of 6; that case is not in the 29 Dec log and is outside the v1.0 guarantee.

Offline tests: new test_cal_rate_change() in tests/cal_tests.h, called from tests/camera.cpp after test_cal_state()
(:302).
(a) Defect A shape, the old-rate/new-rate transition (run after P0-3, as (b)): learn base at 90, trust to
    TRUST_MOST; FOV 57 -> 90 with the settle samples at 0.4 x base (so the window votes in 0.4 x base, as at
    06:00-06:03); assert trust is still TRUST_MOST (P0-1). Then 12 frames at the true rate (angle = true rate x
    counts) with counts like -78..-144. Assert over all 12 frames: checks.missed for this axis does not rise and
    checks.told rises by 12 (not one MISSED); trust stays TRUST_MOST and axis.bad stays 0 (no cut, no two misses in
    a row); every verdict is "open (short/long)" or "foretold"; short_of + long_of rises on the frames before the
    takeover, and said_count rises with them (the fit is being fed, not the verdict); per_count equals the true
    rate no later than the 8th frame (expected on the 7th: 7 of the newest 8 agree) and is not taken back by the
    frames after; samples 9-12 are "foretold" (the new rate is the one now used to judge frames) and trust is
    still TRUST_MOST. Log lines: the P1-1 "Frame Warp rate:" line carries cause "steady recent samples" at the
    takeover.
(b) Defect B shape: toggle 90 -> 57 -> 90; then frames with counts 2..5 turning the other way, one settling frame
    with counts -32 turning the other way, then 12 frames at 0.38 x base with counts 10..84: assert missed == 0,
    trust stays TRUST_MOST, short_of + long_of rise (with P0-3 in place; this test is run after P0-3).
(c) Takeover and return: after (a), 10 frames at the old slow rate: the window takes over back to the slow rate
    within 8 frames (per_count), without trust loss beyond one cut. An opposite-sign frame inside a steady same-way
    stretch is still MISSED, and two in a row still cut 6.
(d) Test 9 and test 11 of test_cal_state() pass unchanged (in particular the 0.8-share stretch is not a takeover).
Stop-line: if (d) fails, or (a)/(b) need a new constant to pass, the rule is wrong; do not add constants, defer to 1.1.

Log lines to check: "Frame Warp calibration: ... MISSED ... rate ..." lines around scope toggles and fast turns;
P1-1's "Frame Warp rate:" lines (cause "steady recent samples", with the agreement count and the fit); "Frame Warp
on:" trust values and "mouse not trusted".

### P0-3. Only measurable, settled frames feed the follow fit (defect B). Size S

Goal: the follow fit is decided by frames the window can measure and by frames from a settled view.

Code: measured(), src/framewarp.cpp:1278-1309; the append at :1283-1287; the fit at :1290-1309; in_window already
exists at :1271 (|counts| >= 6 and <= 4000); the settling verdict is at :1315-1320. Tests referencing said_count:
tests/cal_tests.h:1274, 1326, 1331.

How: move the `settling` and `in_window` values above the known-block and append to said/did only when
axis.known && in_window && !settling. Everything else in the fit stays as it is (32-entry ring, the least-squares
fit through the origin, the 0.3/1.6 band at :1313, the max(0.15, 3.5 x unsure) test at :1337).
Note: because settling samples are no longer appended, tests/cal_tests.h:1274 (:1272-1275), :1326 and :1331 must
change their said_count assertion from 1 to 0 (sub-test 8 at :1330-1333 keeps its zero-count cut check).

Evidence: F3. s1120 (settling, counts -32, camera turned +0.8130 deg the other way) is the heavy negative entry;
s1121-s1123 (counts -2, -3, -2) are wild entries; the eleven 0.35-0.41 frames that follow are all MISSED with the
fit sitting on the 0.3 line. Three kinds of frame are excluded: counts under 6 and over 4,000 (which the window
already refuses, :1271) and settling samples (:1315-1320).

Risk and safety: fewer samples in the ring: after every field-of-view change the ring starts empty and needs 8
post-settle in-window frames before fits are consulted again. Before that, `fitted` is false so `follows` is true
(:1313): same-way frames are left open (short or long), never foretold, and opposite-sign frames are still MISSED.
The sway-band guard (:1337) is also inactive for those first samples, so a frame inside the sway band can be left
open there; trust is then neither raised nor cut. This is the same state as the first 8 frames after start-up today.

Offline tests: in test_cal_state() (or in test_cal_rate_change()), a sub-test: after the FOV toggle, feed the
settling frame (counts -32, camera +0.8 deg the other way) and the three tiny opposite frames (counts -2, -3, -2) and
assert said_count == 0; then the fast same-way frames (0.38 x base, counts 10..84): assert fit is never consulted on
excluded frames, missed == 0 and trust stays TRUST_MOST; assert that after 8 post-settle in-window samples
said_count == 8. Keep an opposite-sign check: two big opposite-sign frames after settling are MISSED and cut 6.
Update the said_count assertions at tests/cal_tests.h:1274, 1326, 1331 to 0.

Log lines to check: calibration lines after any scope toggle: any MISSED sample inside a same-way stretch, with P1's
fit value on the line; the line "this game's look code is not known" (23:59:55) stays, so the fit path is the one in
use in this game.

### P1-1. Trust and rate changes say why (log only). Size S

Goal: one session's log shows every trust change, every rate change and the fit that judged each logged sample.

Code: measured(), src/framewarp.cpp:1263-1270, :1368-1380 and the window update :1393-1413, plus the calibration
line :1422-1425; a small enum for the cause. Build/test hook: build/prepare_local.ps1 and tests/prepare.py (one
line each), tests/camera.cpp.

How (all log only, no behaviour change):
- Every change of axis.trust prints one line, e.g.
  "Frame Warp trust: sideways 22 -> 16, cut by no counts (camera turned 1.200 deg with no counts, settled, 0 to
  settle); sample 926, fov 90.0, rate 0.08576 deg a count, window 6, fit 0.42 +/- 0.05 of 1".
  Cause words: "raised by a foretold frame" (+1), "cut by two misses in a row" (-6, with sample, share and fit),
  "cut by no counts" (-6), "kept, no counts while settling" (no change: only when the turn was over 0.01 rad during
  settling, which is the case P0-1 saves). No line for a zero-count frame with a turn of 0.01 rad or less.
- Every change of axis.per_count that is not the field-of-view guess prints one line, e.g.
  "Frame Warp rate: sideways 0.03465 -> 0.08073 deg a count, steady recent samples (7 of 8 agree); fit 1.02 +/-
  0.11 of 1, window 15, fov 90.0, sample 928" or "... window median (9 of 15 agree) ...".
- The calibration line (:1422) gains "fit %+.2f +/- %.2f of 1" (the fit and unsure the verdict used, or "not fitted"
  when the ring has under 8 samples). The fit is computed once per sample and reused.
- Test hook: the test build compiles say() out (prepare scripts replace the reshade::log::message call with
  "(void)text;"). Change that replacement to "test_say(text);" in tests/prepare.py and in build/prepare_local.ps1,
  and add to tests/camera.cpp: a std::string holding the last line and "static void test_say(const char *text)".

Evidence: F7 (today F1/F3 could only be found by subtracting snapshots); the four cause words are exactly the paths
that change trust or rate in measured().

Risk and safety: log volume only: one line per trust change (at most 24 raises after a collapse, a few cuts) and per
rate change; no per-frame line. The test hook touches two prepare scripts that must be edited together (same line in
both), and the add-on build is untouched.

Offline tests: with test_say, assert the last line contains: "raised by a foretold frame" after a foretold frame;
"cut by two misses in a row" after the second miss; "cut by no counts" for a settled zero-count frame with a turn;
"kept, no counts while settling" for the same frame during settling; "steady recent samples" for a takeover; and
"window median" when the vote flips the rate the old way. The calibration-line text includes "fit".

Log lines to check: all "Frame Warp trust:" and "Frame Warp rate:" lines; every cut and takeover must carry one of
the listed causes. This is the main instrument for the single session.

### P0-4. Per-device lifecycle, and remake_own_objects rebuilding the pass heaps. Size M

Goal: when the game (or ReShade) destroys a device, everything the add-on made on it is released and every
once-only flag is cleared, so the next device - or the same device after a reset - starts clean.

Code: on_destroy_device (src/framewarp.cpp:13180-13210); the objects listed in F6; remake_own_objects
(:9451-9469); pass_objects (:5439-5474); own_objects (:9385-9446); watch_the_card (:7851); cal_forget_all (:6089).

How:
1. New release_device_objects(ID3D12Device *native), called first in on_destroy_device when `native` is
   g_list_device, g_game_device or g_device (otherwise log one line naming the device and leave it alone). The
   existing body of on_destroy_device (warp device, big textures, depth state, last camera time) stays after it.
2. Order inside the routine:
   a. Stop the card watcher: new g_watch_stop flag and g_watch_thread handle (own_objects :9442 keeps the handle it
      gets from CreateThread instead of closing it; the watcher loops while not g_watch_stop, :7856). Set the flag,
      SetEvent(g_sent_event), WaitForSingleObject(g_watch_thread, 3000), CloseHandle, clear the handle. 3000 ms
      covers the watcher's 1 s fence wait (:7870). This must come before forget_picture: the watcher reads
      g_fence and g_own, and forget_picture already opens every gate itself (:9337).
   b. forget_picture() (:9322-9369). It already ends with hold_hud_forget() (:9356).
   c. Own objects: g_list, g_own[i].views / buffer / allocator / map / sent, g_list_inside; g_fence, g_gate, g_done,
      CloseHandle(g_sent_event); reset g_sent, g_sent_known, g_gates, the g_sent_* ring arrays, g_watch_stop.
   d. Passes: the 12 signatures and pipelines of pass_objects (:5355-5360, :5365-5366), g_passes_tried = g_passes =
      false (:5380).
   e. Back bridge (:5665-5673): all four views, targets, signatures, pipelines null; tried = ready = false.
   f. Smear (:5347-5351, :6743): signature, pipeline, g_smeared, g_smeared_like, g_smear_tried = false.
   g. HUD-holding fallback (:9872-9882): hold_hud_forget() then g_hold_tried = g_hold_ok = false, signature and
      pipeline null.
   h. Plain fence (:8142-8143), over queue and fence (:8241-8243): release; g_plain_sent and g_plain_sent_of[4],
      g_over_sent = 0.
   i. Bare-HUD experiment (:11542-11550): list, allocators[8], views[8], fence, textures, CloseHandle(g_bare_done),
      g_bare_sent / g_bare_sent_of[8] = 0, g_bare_failed = false, g_bare_like cleared.
   j. HUD debug experiment (:11719-11729): list, allocators[4], views[4], fence, textures, CloseHandle(g_hud_done),
      g_hud_failed = false, g_hud_like cleared, signature and pipeline null, g_hud_pipelines.clear() (:12338).
   k. cal_forget_all() (:6089-6116).
   l. g_list_device.Reset(); g_game_device.Reset() when they are this device; g_device = nullptr when it is this
      device (:1439, :10109, :11849).
   m. One line: "Frame Warp device: let go of the objects made on this device (own objects, passes, bridge, smear,
      hold, plain fence, over queue, bare HUD, HUD debug, calibration)".
3. remake_own_objects() (:9451-9469): factor the heap loop of pass_objects (:5457-5470) into `static bool
   pass_heaps()`; pass_objects calls pass_heaps() after one_pass (:5455), and remake_own_objects() calls pass_heaps()
   after own_objects() returns true. The pipelines (g_passes_tried) are untouched by a remake.

Evidence: F6 (the list of leftovers, with line numbers). No log evidence: one device in the 29 Dec session.

Risk and safety: new thread stop/join; the join allows the watcher to finish its current fence wait. Device
destruction is not a latency path, and forget_picture already waits on fences for up to 2 s each (:9331-9336) today.
Releasing COM pointers the GPU might still read is guarded by forget_picture, which waits for g_sent, g_plain_fence
and g_over_fence first. Nothing here changes behaviour while a device lives, except that a real device recreation
now works instead of using objects of the dead device.

Offline check: new tests/device_lifecycle_tests.h with test_device_lifecycle(), called from tests/camera.cpp next
to test_bgra_back_buffer() (:306). On the WARP adapter (pattern: tests/cal_tests.h:18-32). The test includes
test_addon.cpp, so it can read these globals and call the static functions directly; no new hook or constant is
needed.
1. Create device 1, set g_device, g_list_device and g_game_device to it, call own_objects() and pass_objects():
   both true, g_own[i].views non-null, the watcher thread handle non-null, the 12 pass signatures/pipelines
   non-null, g_passes_tried and g_passes true.
2. Call remake_own_objects(): true, g_list non-null, g_own[i].views non-null again (this fails before the fix),
   g_passes_tried still true.
3. Make a half-made state on device 1, as after a failure partway through start-up: keep 2 of the 12 pass
   signatures/pipelines and reset the rest, set g_passes = false with g_passes_tried still true; put one real
   object made on device 1 into the back bridge (one signature, g_back_bridge.tried = true, ready = false) and one
   into the smear (g_smear_signature, g_smear_tried = true). This checks that the lifecycle routine releases all
   of it, not only a complete set.
4. Call the lifecycle routine with device 1: assert g_list, g_list_device, g_game_device, g_device, g_fence,
   g_gate, g_done, g_sent_event, g_plain_fence, g_over_queue, g_over_fence, g_bare_list, g_bare_fence, g_bare_done,
   g_hud_list, g_hud_fence, g_hud_done, every pass signature/pipeline, the back-bridge signatures/pipelines/views/
   targets, the smear signature/pipeline, the hold signature/pipeline and the watcher handle are null; and
   g_passes_tried, g_passes, g_back_bridge.tried, g_back_bridge.ready, g_smear_tried, g_smeared, g_hold_tried,
   g_hold_ok, g_bare_failed, g_hud_failed, g_cal.tried, g_cal.ready are false, g_hud_pipelines.empty().
5. Create device 2 on the same adapter (D3D12CreateDevice succeeds only if device 1 was fully released; see the
   note in tests/camera.cpp:41-44), set g_device, g_list_device and g_game_device to it, call own_objects() and
   pass_objects(): both true. Then prove nothing is left over from device 1: GetDevice on g_list, each
   g_own[i].views/buffer/allocator, g_fence, g_gate, g_done and each of the 12 pass signatures/pipelines returns
   device 2, and g_game_device.Get() and g_device are device 2. Release again with the lifecycle routine and repeat
   the null and false checks of step 4.
6. Call the lifecycle routine with a device that is not ours and assert nothing is released, g_device,
   g_list_device and g_game_device unchanged (if the routine takes a reshade::api::device this step can be a plain
   unit check of the match predicate instead).

Log lines to check: "the add-on remade its card objects 0 times" in every "Frame Warp on:" line (:9550); one
"Frame Warp device: let go of ..." line at exit; the exit WARN "Reference count for ID3D12Device7 ... inconsistent"
(00:09:16 in v0.5) gone or smaller.
## What v1.0 will NOT do

From the binding "not recommended" list (docs/research/framewarp-improvement-research.md section 6):
- No DirectComposition or Magnification swap chain; the add-on keeps presenting on the game's own swap chain.
- No GLOBAL_REALTIME timer resolution and no WaitForVBlank pacing; the layer stays paced by the refresh slot code
  already in v0.5 ("Frame Warp slots:" shows 0 late of 257).
- No Frame Warp combined with DLSS Frame Generation.
- No blind tuning of trust constants: TRUST_MOST = 24, TRUST_ON = 12, TRUST_CUT = 6, FOV_SETTLE = 8, SWAY = 0.0087,
  SHORT_MOST = 0.3 and LONG_MOST = 1.6 (src/framewarp.cpp:1163-1187) keep their values, and P0-2/P0-3 add none.
- No Streamline 2.x prediction; the look-code hook is not attempted (the log at 23:59:55 says the game's look code
  is not known).
- No one-copy presentation path.
- No pass-level GPU timing.
- 55-60 pictures a second on the layer is not treated as a bug.

Also out of scope for v1.0:
- Zero-count trust cuts outside settling (the 05:06 spill-over turn, F1). P0-1 only guards the settle window. P1-1
  makes this cut visible ("cut by no counts"); a rule for it is a 1.1 question.
- The fit's arithmetic against a single huge-count frame (F5). P0-2 leaves such frames open through `steady`; the
  fit itself is only fed differently (P0-3), not made robust.
- The up/down rate drift itself (F4): the window still follows a lasting stretch of another share by design.
- The warp shader, HUD holding, HUD debug/bare-HUD experiments, swap-chain and BGRA bridge code (touched only to
  release their objects in P0-4).
- No new or renamed settings, menu items, config keys or saved data.
- No non-sampled logging: the calibration log keeps its sampling (:1212: first 60 per axis, then every 40th, and
  every miss), plus P1-1's lines.

## How the single test session will be checked

One play session with the v1.0 add-on, played as usual (scope/sights use, pause, exit; an F10 toggle is fine). The
log is the same ReShade.log. "Gameplay" is from the first "Frame Warp calibration:" line at field of view 90 after
loading to the exit; startup is the first 45 s after loading; pause and F10-off intervals are set aside (in v0.5:
07:02-07:12 pause; 08:37.266-08:56.496 F10 off, the 08:43-08:53 report intervals that showed nothing).

The right-hand column holds targets, not guarantees. One play session is one sample: it can show whether the v1.0
changes helped in that session, and the P1-1 lines show why where they did not; it cannot establish that these
percentages hold generally, in another fight or another session. A missed target is a question to diagnose, not
proof that a change is wrong (and the counts are small: ten pictures move check 1 by about a tenth of a percent).

| # | Check (log source) | v0.5 baseline 29 Dec | v1.0 target to check |
|---|---|---|---|
| 1 | Game-made pictures on the layer ("as the game made them") | ~660 of ~9,440 shown (7.0%); 15 of 53 report intervals (15 of 50 outside the 3 empty F10-off intervals) | target: 2% of shown or less (about 1-2% at best); at most 3 report intervals with a game-made picture, all in startup |
| 2 | Gameplay windows with nothing shown outside pause/F10-off | 0 | 0 |
| 3 | "the mouse not trusted to turn the camera" ("on" lines) | 609 against 3,995 warped (13.2%) | target: 5% of (warped + not trusted) or less; 0 in windows with no field-of-view change in the previous 10 s |
| 4 | "on" reports where both axes are below trust 12 | 4 (06:09, 06:24, 06:29, 06:34) | 0 outside startup, pause and F10-off |
| 5 | "on" reports with warped 0 and 25 fps or more while the mouse moves | 2 (06:09, 06:34) | 0 |
| 6 | Same-way MISSED samples of 6 counts or more ("calibration" lines) | 43 | target: 5 or fewer |
| 7 | "trust" lines: cuts by no counts while "to settle" is above 0 | not logged; 8 silent-drop episodes | 0 cuts; such frames read "kept, no counts while settling" |
| 8 | "trust" lines: every cut and raise has a listed cause | not logged | every line; causes only "two misses in a row", "no counts" (settled), "raised by a foretold frame", "kept ... settling" |
| 9 | "rate" line / field-of-view line: rate at a 90-degree view against its settled value for that axis | up/down fell from -0.09094 (05:09) to -0.05406 (08:28) at 90 degrees | each axis within 10% of its own settled 90-degree value at every field-of-view line after 60 s of play |
| 10 | "the add-on remade its card objects" ("on" lines) | 0 | 0 |
| 11 | "Frame Warp device: let go of ..." at exit; the exit WARN "Reference count for ID3D12Device7" | no such line; WARN 155 | line once; report whether the WARN is gone, lower or unchanged (risk 5) |
| 12 | "Frame Warp slots:": late hand-overs, layer thread held up | 0 of 257; 0 | 0 late; 0 held up |
| 13 | WARN / ERROR lines in the log | 3 WARN (00:04:32 x2, 00:09:16), 0 ERROR | no new WARN or ERROR beyond the known 00:04:32 pair and the exit device count |

Reading the result: a missed target is diagnosed from the P1-1 lines around it (cause words, fit, agreement
counts), not by guesswork. If checks 1-5 miss in a burst with no field-of-view change, that is a new defect: keep
the calibration lines around it and defer to 1.1 rather than patching in the same session.
What the session cannot show: that the percentages hold in other sessions or fights (one session is one sample),
a real device recreation (the 29 Dec game made one device; P0-4 is covered offline only), on-screen picture
quality, or GPU cost (no pass-level timing by design).

## Build, tests and rollback

Build and test sequence (from the repository root, using the local scripts in build/):
1. build\prepare_local.ps1 - regenerates build\test_addon.cpp from the whole src\framewarp.cpp, replacing
   reshade::get_config_value, reshade::set_config_value, the log call and beside() with test stand-ins (P1-1
   changes the log replacement line in this script and in tests/prepare.py identically).
2. build\local_test.cmd - compiles build\camera_test.exe (tests\camera.cpp, src\latewarp.cpp, src\shaderwarp.cpp,
   tests\sl1_stubs.cpp) and runs it into build\ct_run.log. Expect BUILD_OK, RUN_EXIT=0, and 39 PASS: the 37 v0.5
   lines (one of them test_cal_state's, whose text may change) plus test_cal_rate_change and test_device_lifecycle.
   The C4244 warnings in tests\camera.cpp lines 82-107 are pre-existing; no new warnings.
3. build\make_addon.cmd - builds build\FrameWarp.addon64 and copies it into the game folder. Expect ADDON_BUILD_OK
   and COPIED_TO_GAME, and 0 warnings in build\addon_build.log. Run it only when ready to test, because it replaces
   the add-on in the game folder.
CI parity: tests/prepare.py and build/prepare_local.ps1 must carry the same edits (P1-1 is the only one);
tests/run.bat is unchanged.

Docs: no user-facing settings or menu items change, so README.md, docs/advanced.md and the other user docs are not
edited. docs/research/framewarp-improvement-research.md is a dated note and stays as written; this plan is the
record. If P1-1's log wording is later documented, docs/log-report-2026-12-26.md is the place for a new dated note,
not for a rewrite.

Rollback: v0.5 is commit 4c9c03c with a clean tree. Before the batch, tag it (or note the commit). To roll back:
restore src\framewarp.cpp, tests\cal_tests.h, tests\camera.cpp, tests\device_lifecycle_tests.h (remove),
tests\prepare.py and build\prepare_local.ps1 from 4c9c03c; run build\prepare_local.ps1 and build\local_test.cmd
(expect 37 PASS again); run build\make_addon.cmd to put the v0.5 add-on back into the game folder. There is no
config, settings or saved-data change in v1.0, so nothing else needs undoing.

## Open questions and risks

1. F3's fit arithmetic is an inference (the fit is not logged in v0.5). P1-1 prints fit and unsure on every
   calibration line, which confirms or refutes it in the first session.
2. P0-2's takeover could learn a scripted or vehicle-driven steady rate for a few frames. It is bounded (7 of the
   newest 8 samples agree, same sign, outside 0.3..1.6, trust untouched, undone by the 15-sample vote). Watch the
   "rate" lines: takeovers that are reversed within a second are the sign of it; a rule against them is 1.1 work.
3. The 05:06 spill-over (a flick's camera turn arriving on frames with no mouse counts) still costs 6 trust per
   frame outside settling. P0-1 does not cover it and P1-1 only makes it visible.
4. P0-4 adds a thread stop/join on device destruction (up to 3 s wait in the worst case). It is exercised offline
   only; a real device reset in the game is untested by the 29 Dec log.
5. The exit WARN "Reference count for ID3D12Device7 ... inconsistent (155)" may include references held by ReShade
   or the game, not only the add-on's leftovers. Compare the count and the exit lines before and after P0-4; if it
   persists unchanged, report it as outside the add-on rather than chasing it in v1.0.
6. tests/prepare.py and build/prepare_local.ps1 must be edited together for P1-1's test hook; if they drift, the
   local build either fails to link test_say or silently compiles the log out.
7. The 29 Dec session may not match the test session. If the test play uses no scope or sights, the paths of F1-F3
   barely occur and the session says little about them; a second short session with a few scope toggles is the
   fallback. The targets above are ratios of the printed counters, which makes them less tied to one fight, but a
   single session is still one sample, not a guarantee.
8. "warped" on the "on" line is not exactly presented minus the other counters (00:09:13: 30 fps, 135 warped, 0 not
   trusted, 0 still), so the checks use the printed fields as they are and no warped/presented percentage.