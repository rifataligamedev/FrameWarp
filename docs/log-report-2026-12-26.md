# Report: the session where the add-on "didn't work" (26 Dec 2026, 02:16–02:18)

Source: `<Steam>\steamapps\common\ULTRAKILL\ReShade.log` (190 lines, one run, process 11352).
Add-on under test: the batch-takeover build, SHA256 `ED85DBAA…EEB5` (deployed 02:15).

## Short version

The mouse hand-over itself worked: the add-on held the mouse's raw input, the game read its reports
through the add-on (single reads and batches), and the view turned. What failed was the frame-to-mouse
association. The add-on's guesses for which reports each frame was drawn from did not match the picture
(the view's actual turn), so calibration's six measurements scattered from 0.06 to 0.5 degrees per count.
Calibration therefore never became "trusted", the warp was correctly withheld, and after 30 withheld
frames in a row — about 1.6 s after the mouse first moved — the add-on's fail-safe gave up for the rest of
the run. From 02:17:36.551 to the exit at 02:18:35 nothing was warped; F10 does not reset that state.

The warp was alive for about **1.6 seconds** (02:17:34.966 → 02:17:36.551) and did nothing for the
remaining 58 seconds of the session.

## Timeline (wall clock from the log)

| Time | What happened |
|---|---|
| 02:16:46.099 | Game starts. |
| 02:16:46.242 | Add-on loads. `UnityPlayer.dll` is hooked as the game's input: batch reader (`GetRawInputBuffer`), single reads counted as part of it. |
| 02:16:47.268–47.898 | Six times: "the game registered for the mouse's raw input (flags 0x0); it arrives at the add-on first and is handed back in batches as the game reads it". Takeover is in effect. |
| 02:16:48.502 | First present (thread 9976). Camera guessed: 0.030 deg/count (the default), vertical FOV 105. |
| 02:16:48.502–48.686 | The only twelve `mouse base: present …` trace lines of the session: presents 1–12. All say 0 reports handed out, 0 arrived, base not known — the startup, before the mouse was touched. |
| 02:16:51 → 02:17:31 | Five-second summaries: 3108, then 5170, then 150–151 presents each; all "not known", 0.0 reads handed out between presents. No report had reached the add-on in 46 s (the mouse was not being moved, or not read). |
| 02:17:34.966 | First read by the game, single: thread 11352, up to report 1. Present is on thread 9976. |
| 02:17:35.424 | First batch read by the game: thread 11352, up to report 3. |
| 02:17:35.508–36.056 | Six turn measurements (table below). |
| 02:17:36.349 | Summary for the last 147 presents: base from the previous present's read 21 times, first read after it 5 times, not known 121 times; 0.3 reads per present; the frame's read was handed out 38.6 ms before the present. (Reads only existed for the last ~1.4 s of that 5 s window, so most of the 121 predate the mouse moving; about a third of the presents after it had no known base.) |
| **02:17:36.551** | **"30 evaluations failed in a row (ready); the game's frames are shown as they are for the rest of the run."** The add-on is done for the session. |
| 02:17:41.365 | Last summary: "for 5 presents" — the last presents that got through before the give-up: base from the previous present's read 5 of 5, 2.4 reads handed out between presents, the frame's read handed out 51.9 ms before the present. |
| 02:17:45.431–02:18:04.000 | F10 pressed: off, on, off, on, then off. Nothing changes; the give-up is permanent. |
| 02:18:35.294 | Exit. |

## What the measurements say

Each line is one accepted measurement of "how far the view turned per mouse count", together with the
counts the add-on attributed to that frame pair and the turn it measured from the picture.

| # | Time | Counts (x, y) | Picture turned (yaw, pitch) | deg/count reported | yaw per x-count (derived) |
|---|---|---|---|---|---|
| 1 | 35.508 | −1.0, −3.0 | −3.45°, +1.30° | 0.5000 (hits the ceiling) | 3.45 |
| 2 | 35.675 | −37.0, −4.0 | −2.37°, −0.03° | 0.0631 | 0.064 |
| 3 | 35.696 | −43.0, −4.0 | −6.80°, −1.03° | 0.1545 | 0.158 |
| 4 | 35.767 | −29.0, +3.0 | −7.07°, −8.01° | 0.2694 | 0.244 |
| 5 | 36.021 | +61.0, −58.0 | +0.32°, +10.36° | 0.0876 | 0.005 |
| 6 | 36.056 | −58.0, −24.0 | −8.49°, −3.22° | 0.1054 | 0.146 |

The fits were all good (0.08–0.47 against 0.31–0.72 with no turn, 80–96 % of the picture stayed in
view), so the picture measurements themselves are not noise.

Read a few rows against each other:

- **#2 vs #3:** −37 counts gave a −2.37° turn; −43 counts (16 % more) gave −6.80° (nearly three times as
  much). One of the two counted too many reports, or the other too few.
- **#3 vs #6:** −43 counts gave −6.80°; −58 counts gave −8.49°. That direction is roughly consistent.
- **#4 vs #6:** 29 horizontal counts gave −7.07° by itself; 58 horizontal counts gave −8.49°. Not consistent.
- **#5:** 61 horizontal counts produced almost no yaw (+0.32°), while 58 vertical counts produced +10.36° of
  pitch; #4 got −8.01° of pitch out of 3 vertical counts.
- **#1:** one horizontal count against a −3.45° turn — the counts are about 30× too small for the turn.

No single "degrees per count" explains these numbers: the counts credited to a frame are sometimes far
too many and sometimes far too few relative to the turn that frame's picture actually made, typically by
about one frame's worth of mouse movement. In other words, the base rule ("the frame was drawn from what
the game had been handed by the previous present") does not consistently land on the reports Unity
actually simulated that frame from. The six readings spread across the whole 0.06–0.5 range the
calibrator accepts.

Consequences, in the code's own terms:

1. `cal_turn_of` accepted 6 measurements; the ring needs 49 (`CAL_MANY`) with the middle half within 30 %
   of the middle before it moves the value. It never got there, so `cal_trusted()` stayed false.
2. `untrusted` true → the warp is withheld (`withheld`, counted as `g_stats.untold`) — the intended
   fail-safe, and the reason no bad warp was ever shown.
3. Each withheld frame that otherwise would have been warped increments `g_failures`; at 30 it sets
   `g_gave_up` permanently ("for the rest of the run"). `g_gave_up` is never cleared, not by F10 and not
   by the menu. That is the line at 02:17:36.551.
4. After that, `warp_at_present` returns at its `g_gave_up` check before the generic block, so the
   `mouse base` trace and the 5 s `mouse reads` summary stop being produced too. (The "5 presents" line
   at 02:17:41 is just the tail of the pre-give-up presents, not a frame-rate collapse.)

## What the log does not show

- **Whether the mouse itself (aiming) still worked after 02:17:36.551.** The hand-out path does not
  check `g_gave_up`, so by the code it should have kept serving input, but the log has no entries after
  the give-up that would prove or disprove it. The log does prove that during 02:17:34.966–36.5 the game
  received the reports and the camera moved: the picture turns in the measurement table only happen if
  the game applied the mouse.
- **Why** the base is off (which of the two fallbacks is wrong, or whether Unity simulates the frame
  from a read window other than "by the previous present"). Six samples over half a second cannot tell
  that; the per-present trace that could have is the part that printed only presents 1–12, all before
  the mouse moved.
- Anything about a later run: this is the only session in the log.

## Where this leaves the change

The takeover of raw input is not what broke: registration, keeping reports, serving singles and
batches, and handing out in order all happened, and the game read them. What is wrong is the base rule
on the present side — the assumption that the frame presented at P_k was simulated from the reports the
game had been handed by P_{k-1}. The calibration data rejects that assumption in both directions.

Not done (nothing in the code or the game folder was changed after this report):

- Revert to the previously deployed add-on, so the game has its earlier (imperfect but working) warp.
- To find the true base, the useful data is: for every read handed out, its report number and time;
  for every present, its time; and each frame pair's picture turn. With reads and presents both
  timestamped, the offset that makes deg/count constant across frames is the real one. That needs the
  trace to cover presents while the mouse is moving, not just the first twelve.
- Consider whether the 30-in-a-row give-up should be permanent when the cause is simply "still
  calibrating"; as it stands, any stretch where calibration is not yet trusted (which is the expected
  state for the first seconds of mouse use) permanently ends the add-on for the run.
