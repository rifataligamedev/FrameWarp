# FrameWarp session diagnostics: a record of what a play session was like

Date: 31 December 2026
Base: main at b3fab34 (add-on build 3028678; the v1.0-beta tag is 580b09f, v0.5 is 6a0753f; the build stays
beta).
Status: plan only - not implemented yet. No source file has been changed for it.

## In plain words

The goal is a simple acceptance test. The player finishes a session, comes back and asks "what was it like?",
and the answer can be given from the recorded data: how smooth the picture on screen was and when, how often
and how hard it stuttered (and whether it got worse toward the end), whether the screen's beat was missed or
torn, what state the card was in, and whether the add-on's extra pictures reached the screen or were held
back or dropped - with times and counts, not "no failures".

The log the add-on writes today cannot do that. It reports 5-second averages and one "at most" value per
window, about the add-on's machinery, and ReShade.log is overwritten on the next launch. The 31 Dec runs
(3028678 at 17:28-17:31, ISGR-backup at 18:06-18:10) both ended with stutter and tearing the player felt, yet
both logs said 0 failed pictures, 0 busy slots and 0 late gates. What the logs did show was buried between
the lines: the card time for the layer's warps rising from 2-5 ms to 152.6 ms and then 289.9 ms, the game's
frame up to 508/622 ms earlier and 122/307 ms late, held-back frames at 40 of 97 (15.3 ms each), shown rate
falling from about 50 to 39 fps. A reader cannot tell from that what the screen showed at any moment.

This plan adds an opt-in session recorder that writes, per run, a per-picture timeline, immediate stall
lines, card and cost samples, flip statistics and a "this felt bad" marker key - into files that survive
after the session.

## What "on screen" means in this record

The add-on has two swap chains over the game's window: the game's own and the extra-frames layer. The record
treats the screen's picture sequence as follows:

- while the layer is on top, the picture the screen shows is the layer's last picture (drawn on a new game
  frame, or for a newer aim between game frames); the game's presents during that time go beneath it;
- while the layer is not on top, the picture the screen shows is the game's own present.

Each row is stamped with the CPU time the Present call was made (the hand-over). The screen shows a handed-over
picture at the next refresh; DWM composition sits in between. So the timeline is a model of the displayed
sequence, exact about hand-over times and the pacing the add-on aimed at, and corroborated by the display's
own flip statistics (see "Tear and flip evidence"). It is not a capture of the monitor signal, and the plan
does not claim to be one.

## Turning it on, and the files it writes

Switch: an empty file `framewarp-session.on` beside the add-on. Without it nothing is created, no extra work
is done and the log is exactly today's. With it, the add-on creates a folder `framewarp-sessions` beside
itself and, per run, three files named with the local start time (for example `20261231-182600-frames.csv`,
`-events.log`, `-report.txt`):

| File | Contents | Written |
|---|---|---|
| `<stamp>-frames.csv` | one row per picture handed over (see the column table below) | buffered, flushed each 5 s window and at each marker |
| `<stamp>-events.log` | the run's own [Frame Warp] log lines: startup, window lines, stall lines, markers, new lines | appended as they are logged |
| `<stamp>-report.txt` | the whole-session report: totals, percentiles, worst windows, worst stalls, markers, card, cost | rewritten in full at each 5 s window |

The add-on is pinned (DllMain keeps the module loaded with GET_MODULE_HANDLE_EX_FLAG_PIN), so there is no
reliable unload step in which to finalise anything. The report is therefore kept current by rewriting it at
every window; a hard exit or a crash loses at most the current window. Old runs are kept: the newest 20 run
file sets are kept and older ones are pruned at session start. A 10-minute run is about 4 MB of timeline
(about 100 bytes per row at 60 pictures a second) and about 3 MB of event log.

## The timeline (`<stamp>-frames.csv`)

Header row begins with `#` lines: start time, resolution, refresh period, ExtraFps, BaseFpsLimit,
InputDelay, layer mode (test / waitable), build. Then one data row per hand-over, comma separated:

| Column | Meaning |
|---|---|
| `t_ms` | time since session start, milliseconds with 3 decimals |
| `src` | `G` game present, layer not on top; `L` layer picture on a new game frame; `A` layer picture for a newer aim between game frames; `g` game present while the layer is on top (goes beneath) |
| `over` | 1 if the layer is on top at this moment, else 0 |
| `gap_ms` | gap since the previous picture the screen got (for G, L, A); empty for `g` |
| `late_us` | hand-over lateness against the refresh boundary (layer pictures: slot offset; game presents: offset from the broken-out boundary) |
| `refresh_us` | refresh period in use, microseconds (empty if unknown) |
| `pace` | layer pace in refreshes per picture (1 or 2); 0 when the layer is not on top |
| `gpu_us` | layer pictures: time from hand-over until the card's fence showed the warp done; game presents: age of the game's newest whole frame at its present |
| `wait_us` | game presents: time this present spent held back (0 if not held); layer pictures: time the layer's thread waited for the card to finish the picture before |
| `age_us` | age of the newest whole game frame at this hand-over (the picture's freshness) |
| `mark` | number of the most recent player marker, 0 before the first |

Pictures that were drawn but not shown, and presents that were dropped, keep today's counters and window
lines; the timeline holds what the screen was given, plus the game presents that went beneath the layer so
hold-back and game cadence stay visible.

## New window lines (in the log and `-events.log`)

The existing 5-second summaries stay exactly as they are. Four lines are added next to them in `line()`, same
window boundary:

1. Cadence of the displayed sequence:

   `Frame Warp cadence: 58 pictures a second on screen (median gap 16.7 ms); gaps p50 16.7, p95 33.4, p99 51.2,
   worst 126.0 ms; over 1.5x the beat: 7 gaps, 0.61 s lost; over 2x: 3 gaps, 0.28 s lost; over 3x: 1 gap, 0.13 s
   lost; beat 16.7 ms (layer on top, pace 1)`

   The beat (expected interval) is the cadence the add-on is aiming at at that moment: while the layer is on
   top, the refresh period times its pace in refreshes (the value the existing slots line already prints);
   while the layer is not on top, the median gap of the game's own displayed pictures over the last 2 seconds,
   so a clean 30 fps cap is the beat and not a stall. Each gap is classified as 1.5x, 2x or 3x the beat, and
   "lost" time is the gap minus one beat. Percentiles are taken over the gaps of the displayed pictures only.

2. A stall line, written the moment a displayed gap reaches 2x the beat (at most 5 lines a second, so a burst
   cannot flood the log), with the state at that moment:

   `Frame Warp stall: 126.0 ms gap (beat 16.7 ms, 7.5x); previous pictures: A 16.7, L 16.7, A 16.7; layer
   thread waited 4.1 ms for the card; the last warp took 88.2 ms on the card; game frame 31.4 ms old; 15 of 150
   game presents held back; video memory 3.1 of 3.6 GB`

3. Card state and the add-on's own cost:

   `Frame Warp card: video memory 2.94 of 3.60 GB in use (budget 3.60; peak sample 3.12), shared 0.12 of 8.0 GB;
   the recorder cost 0.004 ms a picture (at most 0.031); the present hook took 0.21 ms a present on average (at
   most 4.3, the card's work excluded); the layer's thread spent 0.42 ms a picture (at most 2.9); the game was
   held back 3.1 ms a present on average (at most 21.0, 15 of 150 presents, the 50 ms cap hit 0 times)`

   Video memory comes from IDXGIAdapter3::QueryVideoMemoryInfo on the adapter of the device in use (local and
   non-local), sampled once a second on the layer's thread; "peak sample" is the largest of those samples in the
   window, labelled as a sample because DXGI offers no true peak. The cost figures are measured with QPC around
   the recorder's own calls; the recording of the cost itself is part of what is measured.

4. Tear and flip evidence (below), one line:

   `Frame Warp flip: layer presents 247, layer refreshes 247, layer syncs 247 (stats valid); game presents 150,
   game refreshes 150; layer pictures handed over after their boundary: 2 of 247 (at most 1.36 ms late); presents
   exceeded refreshes by 0`

## Tear and flip evidence

Tearing is not directly observable by software, and the plan does not pretend otherwise. What is recorded are
the conditions that make it possible or likely:

- the layer uses a no-wait tear-enabled present (`Present(0, DXGI_PRESENT_ALLOW_TEARING)`); the log already
  says so when the layer is made;
- how many layer pictures were handed over after the refresh boundary they were aimed at (the existing slot
  "late" count, now with the worst lateness in the same window);
- the two swap chains' `GetFrameStatistics`, read once per window: PresentCount, PresentRefreshCount and
  SyncRefreshCount deltas. Presents above refreshes means pictures did not each get a refresh of their own.
  The game chain is already read this way for the latency tracker and gated on PresentRefreshCount ==
  SyncRefreshCount; the layer chain gets the same read, and both are marked "stats valid" or "stats not
  available". Per the research note, flip statistics are unreliable in some multi-monitor and overlay setups,
  so a missing read is recorded as missing and never as zero.

## The marker key

F9 (F10, Page Up and Page Down are already used by the add-on). The key is polled where F10 is polled and
only acts when the foreground window belongs to the game's process. On a press it writes:

- a `Frame Warp mark: 3 at 03:58.2` line in the log and `-events.log`, with the same state as a stall line, and
  the count of gaps over 1.5x the beat in the 3 seconds before it;
- the marker number in the `mark` column of the timeline from that row on, so the felt moment lines up with
  the pictures around it;
- a section in the report listing each marker with its time and surrounding figures.

The key is a single constant; if F9 clashes in a game it can be changed. A file-based trigger is not planned.

## The session report (`<stamp>-report.txt`)

Rewritten at every window, so it is always complete up to the last window. Sections: run configuration (as in
the timeline header); whole-session totals and rate; whole-session gap percentiles p50/p95/p99/worst and stall
counts and lost time at 1.5x/2x/3x; total hold-back count, average and worst, cap hits; a table of every 5 s
window (time, pictures shown a second, median/p95/worst gap, stalls over 2x and 3x, held-back count and
average, card average and worst, video memory at the window end); the ten worst single gaps with the state
beside them; markers; flip totals and invalid-read count; recorder cost.

## Where the code goes

New module `src/session_record.h` and `src/session_record.cpp`: plain C++ (no ReShade or D3D types), taking
values from the caller and owning the files, the window statistics, the percentiles, the stall test, the
report text and pruning. It is added to the compile lists in `build.bat`, `build\make_addon.cmd` and the
test build, and gets its own offline test header with synthetic sequences (percentiles, stall counting against
a beat, the 30 fps cap not read as a stall, the 2x/3x buckets, CSV column count, report rewriting).

Hooks in `src/framewarp.cpp` are observation only and do not move, reorder or re-gate anything:

| Where | What is handed to the recorder |
|---|---|
| `on_present` entry and return (the game's present) | hand-over time, whether the layer was on top, hold-back time from the hold-back block at L10734-10743 (including whether the 50 ms cap was hit), whether the game's present was handed to DXGI |
| `over_draw`, right after the layer's `Present` at L7450 | picture shown (fresh or aim), hand-over time, slot lateness, pace, card time of the warp (`watcher_sent` / `watcher_completed_us`), layer wait |
| `line()` at L8070 (called from `warp_at_present`, L8434) | end of the 5 s window: the new window lines, the frame-statistics read, the VRAM sample, the report rewrite |
| F10 key polling at L8455 | the F9 marker check, same foreground-process gate |

Not touched: the shader text and descriptor ranges, `forget_picture` fence/step order, the release stage order
and pending contract, the order of `on_present_inner`, the marker experiments, `warp_at_present` control flow
and the protected files listed in AGENTS.md. With the switch file absent, every hook is a branch on one cached
flag and nothing else. `FRAMEWARP_TEST_HOOKS` stays on the camera-test compile lines only; the offline suite
must stay at 45 PASS plus the new recorder tests, with no new compiler warnings.

## Cost

Nothing is added on the GPU: no passes, copies, queries or readbacks; every number is a timestamp, a fence
value or a counter the add-on already has, plus one DXGI memory query a second and one frame-statistics read
per swap chain per 5 s window. On the CPU, the timeline row is a formatted fixed-buffer write of about 100
bytes, a few microseconds on the layer's thread per picture, with buffered writes flushed once per window.
The recorder measures its own cost and prints it in every card line, so the claim is checked in every session.

## Limits (what the record cannot tell)

- Present-call times are hand-over times, not scan-out times; DWM can hold a frame. The displayed cadence is
  reconstructed from hand-overs and cross-checked with flip statistics, not captured from the monitor.
- Tearing is inferred from conditions (no-wait tear-enabled present, late hand-overs, presents over refreshes),
  not observed.
- Flip statistics can be unavailable (multi-monitor, overlays, fullscreen optimisations); an unavailable read is
  flagged, never filled in.
- Video memory is sampled once a second, not continuously; the budget is DXGI's, not a promise.
- GPU clock, temperature and power are not recorded; if the card slows down late in a session, the record shows
  that it did and by how much, but not why.
- A gap is classified against the beat the add-on was aiming at; if the aim itself was wrong, the cadence line
  says what beat was used, and the timeline allows any other threshold to be applied afterwards.

## How the answer to "what was it like?" is produced

From the report (whole-session figures, the per-window table, the worst gaps with their state, the markers) and
the timeline rows around the markers and worst gaps, in plain terms: how long the session ran and at what
rate the screen was fed; where it was steady and where it was not; how many gaps over 2x and 3x the beat and
how much time they cost, and which of them the player marked; how the card's memory and the layer's card time
moved; how many game frames were held back and for how long; whether presents outran refreshes and whether the
flip statistics were valid. If the record cannot support a statement, the answer says so instead of guessing.

## Plan of work

1. Recorder module with the statistics, CSV writer, report writer and its offline tests; no hooks yet. Suite
   goes from 45 PASS to 45 plus the new tests; no new warnings.
2. The four observation hooks and the new window, stall, flip and marker lines; build, run the offline suite.
3. Player run with `framewarp-session.on` placed beside the add-on (only with the player's go-ahead; the game
   is never launched by the agent). Afterwards the player asks "what was it like?" and the answer is checked
   against what the player remembers - the markers are there to make that comparison concrete. Thresholds and
   line wording can be tuned from that run.
4. This document's status line is updated with the outcome, the same way the v1.x plans record theirs.
