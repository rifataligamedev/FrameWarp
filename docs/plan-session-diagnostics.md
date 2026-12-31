# FrameWarp session diagnostics: a record of what a play session was like

Date: 31 December 2026
Base: main at a69b985 (add-on build 3028678; the v1.0-beta tag is 580b09f, v0.5 is 6a0753f; the build stays
beta).
Status: plan only - not implemented yet. No source file has been changed for it.

Revision 2 (31 December 2026): revised after a review of the first draft. The timeline is a hand-over timeline,
not a record of what the monitor showed; the layer's completion is read from the layer's own fence, not the
watcher's; pictures that were not handed over get reason codes; formatting and file work move to a writer
thread behind a bounded queue; incident snapshots and a second, internal-trace layer are added.

## In plain words

The goal is a simple acceptance test. The player finishes a session, comes back and asks "what was it like?",
and the answer can be given from the recorded data: how smooth the picture was and when, how often and how
hard it stuttered (and whether it got worse toward the end), whether the screen's beat was missed or torn,
what state the card was in, and whether the add-on's extra pictures reached the screen or were held back,
dropped or failed - with times and counts, not "no failures".

The log the add-on writes today cannot do that. It reports 5-second averages and one "at most" value per
window, about the add-on's machinery, and ReShade.log is overwritten on the next launch. The 31 Dec runs
(3028678 at 17:28-17:31, ISGR-backup at 18:06-18:10) both ended with stutter and tearing the player felt, yet
both logs said 0 failed pictures, 0 busy slots and 0 late gates. What the logs did show was buried between
the lines: the card time for the layer's warps rising from 2-5 ms to 152.6 ms and then 289.9 ms, the game's
frame up to 508/622 ms earlier and 122/307 ms late, held-back frames at 40 of 97 (15.3 ms each), shown rate
falling from about 50 to 39 fps. A reader cannot tell from that what the screen showed at any moment.

This plan adds an opt-in session recorder that writes, per run, a per-picture hand-over timeline, the reasons
pictures were not handed over, immediate stall and failure lines, card and cost samples, display-statistics
corroboration, incident snapshots and a "this felt bad" marker key - into files that survive the session.

This is the first of two layers. This document is the session experience recorder: it can say that the layer's
hand-over cadence deteriorated and what the add-on and the card were doing at the time. It does not decide
whether the cause was a bad camera aim, a wrong frame choice, a stale resource, a late gate or a failure in
the warp path; that internal trace is the second layer, sketched at the end.

## What "hand-over" means in this record, and what it does not

The add-on has two swap chains over the game's window: the game's own and the extra-frames layer. The record
is a timeline of hand-overs:

- a layer picture is stamped with the CPU time just before the layer's `Present` call (the layer thread's
  hand-over); the game's present is stamped when the game's `Present` call leaves the add-on's hook;
- while the layer is on top, the picture that reaches the screen is the layer's last picture (drawn on a new
  game frame, or for a newer aim between game frames); the game's presents during that time go beneath it;
- while the layer is not on top, the picture that reaches the screen is the game's own present.

A Present call can fail, the presentation system can queue or defer it, and DWM composes before scan-out, so a
hand-over time is not a scan-out time. The record therefore calls its cadence an estimate of handed-over
picture updates, and corroborates it with the display's own counters rather than claiming the monitor signal:

- `GetFrameStatistics` on both swap chains (present, present-refresh and sync counts);
- DWM's composition timing (`DwmGetCompositionTimingInfo`, already called by `refresh_slots`) - its refresh
  counter and refresh period, sampled once per window;
- the add-on's own refresh-slot bookkeeping, already in the layer thread.

These say how many refreshes the desktop and the chains saw and how many presents were handed over, not which
refresh each individual picture landed in. Where they disagree, both numbers are reported.

## Turning it on, and the files it writes

Switch: an empty file `framewarp-session.on` beside the add-on. Without it nothing is created, no extra work
is done and the log is exactly today's. With it, the add-on creates a folder `framewarp-sessions` beside
itself; each run is identified by its local start time and process id (for example
`20261231-182600-p5464`) and writes:

| File | Contents | Written by |
|---|---|---|
| `<run>-frames.csv` | one row per hand-over (column table below) | writer thread, flushed on every window and on a quiet timer |
| `<run>-events.log` | the run's [Frame Warp] lines: startup, the existing summaries, the new window, stall, failure and marker lines | the logging path and the writer thread |
| `<run>-report.txt` | the whole-session report: totals, percentiles, worst windows, worst stalls, reasons, markers, card, cost | writer thread, replaced atomically on every window |
| `<run>-incident-<n>.txt` | an incident snapshot: about 10 s before a trigger and 5 s after it | writer thread |

The report is replaced atomically: it is written to `<run>-report.tmp` and renamed over the old one
(`MoveFileExW` with `MOVEFILE_REPLACE_EXISTING`), so a crash during a rewrite cannot leave a half report. The
add-on is pinned (DllMain keeps the module loaded with `GET_MODULE_HANDLE_EX_FLAG_PIN`), so no unload step is
relied on: the files are kept current as the session runs, and a hard exit loses at most the current window.

If the folder or a file cannot be opened, one line says so once (`Frame Warp session: ... could not be
written; nothing is recorded`) and the recorder switches itself off; it does not retry every window. Old runs
are kept: the newest 20 run sets are kept and older ones are pruned at session start. A 10-minute run is about
4 MB of timeline (about 100 bytes per row) and about 3 MB of event log; incidents are capped at 20 per run.

## How the recorder runs: writer thread, queue, overflow

The present hook and the layer thread are hot and must not format strings, sort, rewrite reports or wait on a
disk. So they only hand over compact, fixed-size records (about 64 bytes: kind, sequence number, QPC
microseconds, thread id, and a handful of integer fields) to a bounded queue, and a single writer thread
created when the session starts does all formatting, statistics, file writes, report rewrites and incidents.

- Every record carries a QPC timestamp, a sequence number from one global counter and the producing thread's
  id.
- The queue has a fixed capacity (about 8,192 records) and never blocks a producer: when it is full the
  record is dropped and an atomic overflow counter is incremented. The sequence numbers make the gap visible,
  the overflow count is written in every window line and in the report, and the first overflow after a clean
  window writes an event line. Records are never silently lost.
- The writer thread drains the queue, appends to the CSV and the event log, keeps the last 10 s of records
  and lines in memory for incidents, and on each 5 s boundary computes the window statistics from the record
  stream and rewrites the report.
- The single producer-side operation is a short critical section around the ring push (a few dozen
  nanoseconds); nothing on the present or layer thread allocates, formats or touches a file.

## The timeline (`<run>-frames.csv`)

The file begins with `#` header lines: run id, build, start time, resolution, refresh period, ExtraFps,
BaseFpsLimit, InputDelay, layer mode (test / waitable). Then one data row per hand-over, comma separated:

| Column | Meaning |
|---|---|
| `t_ms` | time since session start, milliseconds with 3 decimals |
| `seq` | record sequence number |
| `src` | `G` game present, layer not on top; `L` layer picture on a new game frame; `A` layer picture for a newer aim between game frames; `g` game present while the layer is on top (goes beneath) |
| `over` | 1 if the layer is on top at this moment, else 0 |
| `gap_ms` | gap since the previous hand-over that went to the screen (for G, L, A); empty for `g` |
| `late_us` | hand-over lateness against the refresh boundary it was for (layer pictures: slot offset; game presents: offset from the broken-out boundary) |
| `refresh_us` | refresh period in use, microseconds (empty if unknown) |
| `pace` | layer pace in refreshes per picture (1 or 2); 0 when the layer is not on top |
| `fence_us` | layer pictures: submission-to-fence latency - time from the hand-over to the layer's own fence showing the picture's command list done; empty when it was not done within the layer's patience |
| `timed` | 1 when `fence_us` is a completed wait, 0 when the wait ran out (the picture was handed over but its card work was still unfinished when last looked at) |
| `wait_us` | game presents: time this present spent held back (0 if not held; cap hits are counted in the window line and the report); layer pictures: time the layer thread waited for the card to finish the picture before |
| `age_us` | age of the newest whole game frame at this hand-over (how fresh the picture's source was) |
| `mark` | number of the most recent player marker, 0 before the first |

**The fence column uses the right fence.** The extra-frames layer has its own queue and fence in
`layer_objects.cpp` (`g_over_queue` / `g_over_fence`, the `fence` and `sent` in `layer_get()`).
`layer_submit()`, called at the end of `over_draw`, executes the list and signals that fence with the next
sent value. The layer thread already waits on that fence right after each picture for a short patience
(`over_thread`, the `layer.fence->SetEventOnCompletion(sent, done)` wait with `patience = period / 1000`
ms, 100 ms while the layer is not yet visible) and, when the wait succeeds, records the time since the
hand-over as the "the card had each done X ms after it was handed over" figure. The timeline records that
same measurement, together with whether the wait succeeded. The watcher fence in `watcher_state.cpp` belongs
to the other queue (the game's frame warps) and is used in this plan only for the game-present hold-back wait
at L10734-10743, which really does wait on it.

That fence covers the warp and copy command list submitted before the layer's `Present` call, not the
`Present` call itself (the fence signal is issued before `Present`). The cost of the `Present` call is the
existing separate "handing one over and presenting it took at most X ms" figure. So `fence_us` is called
submission-to-fence latency throughout: it includes queueing and scheduling on the layer's queue, not just
the time the GPU spent executing the warp.

Pictures that were drawn but not handed over, and presents that were not handed over, are the reason-code
records below; the timeline holds what the screen was given plus the game presents that went beneath the
layer.

## Pictures that were not handed over: reason codes

`over_draw()` and the layer thread have several exits before a picture reaches `Present`; today some are
lumped into one `failed` counter and one (the epoch check at the top of `over_draw`) increments nothing.
Each exit gets a reason code and a class:

Routine (they happen by design; counted per window, no event line):

| Code | Where | Meaning |
|---|---|---|
| `same_aim` | `over_draw`, the `same && !fresh` return | the aim has not changed since the picture already shown |
| `no_take` | `over_draw`, `!fresh` with nothing taken | no picture to draw |
| `not_shown` | `over_draw`, the `!show` return | drawn for the test but not meant to be shown |
| `slot_passed` | `over_draw`, the waitable frame-latency wait returning not-ready | the screen had not taken the picture before; slot passed over |
| `card_busy` | `over_thread`, after the 4 ms wait on the layer's fence | the card was still on the previous picture |
| `taken_replaced` | `over_thread`, taken queue | an undrawn taken picture was replaced by a newer one, or the taken queue was trimmed past 8 |
| `taken_stale` | `over_thread` / `over_draw` epoch check | a taken picture was discarded because the epoch changed |

Failures (each writes an immediate event line with the reason and, where one exists, the HRESULT, and
triggers an incident):

| Code | Where | Meaning |
|---|---|---|
| `epoch_changed` | `over_draw` top (`taken.epoch != g_epoch`) | the picture is no longer for the current epoch (today uncounted) |
| `reset_list` | `over_draw`, `layer_reset_list` returned null | the allocator or command list reset failed |
| `warp_eval` | `over_draw`, `g_warp.evaluate` returned false | the warp could not be evaluated; the picture is still handed over as the game made it |
| `close_list` | `over_draw`, `layer_close_list` returned false | the command list could not be closed |
| `present_failed` | `over_draw`, the layer's `Present` returned a failed HRESULT | the hand-over itself failed |

For `reset_list` and `close_list` the HRESULT exists inside `layer_objects.cpp` but is dropped today
(`layer_reset_list` returns null, `layer_close_list` returns false); those two functions are extended to hand
the HRESULT back to the caller, without changing what they do. A per-window line gathers the counts:

`Frame Warp not shown: same aim 41, nothing taken 12, not meant to be shown 0, slot passed 2, card busy 1,
taken replaced 3, taken stale 0; failures: reset list 0, warp eval 0, close list 0, present 0, epoch 0`

## New window lines (in the log and `<run>-events.log`)

The existing 5-second summaries stay exactly as they are. The writer thread adds its own lines on its 5 s
window boundary (measured from the record stream, so the two are within a frame of each other; every line
carries the window's start and end time):

1. Hand-over cadence - an estimate from handed-over pictures, worded as such:

   `Frame Warp hand-over: 58 pictures a second handed over (median gap 16.7 ms); gaps p50 16.7, p95 33.4, p99
   51.2, worst 126.0 ms; over 1.5x the beat: 7 gaps, 0.61 s lost; over 2x: 3 gaps, 0.28 s lost; over 3x: 1
   gap, 0.13 s lost; beat 16.7 ms (layer on top, pace 1)`

   The beat (expected interval) is the cadence the add-on is aiming at at that moment: while the layer is on
   top, the refresh period times its pace in refreshes; while the layer is not on top, the median gap of the
   game's own hand-overs over the last 2 seconds, so a clean 30 fps cap is the beat and not a stall. Each gap
   is classified at 1.5x, 2x and 3x the beat; "lost" time is the gap minus one beat. Percentiles are over
   the gaps between consecutive hand-overs that went to the screen.

2. A stall line, written when a gap reaches 2x the beat (at most 5 lines a second), with the state at that
   moment:

   `Frame Warp stall: 126.0 ms gap between hand-overs (beat 16.7 ms, 7.5x); previous pictures: A 16.7, L
   16.7, A 16.7; layer thread waited 4.1 ms for the card; the last layer picture's fence done after 88.2 ms;
   game frame 31.4 ms old; 15 of 150 game presents held back; video memory 3.1 of 3.6 GB`

3. Card state and the add-on's own cost:

   `Frame Warp card: video memory 2.94 of 3.60 GB in use (budget 3.60; peak sample 3.12), shared 0.12 of 8.0
   GB; the recorder cost 0.004 ms a picture (at most 0.031) and 0 records were dropped; the present hook took
   0.21 ms a present on average (at most 4.3, the card's work excluded); the layer's thread spent 0.42 ms a
   picture (at most 2.9); the game was held back 3.1 ms a present on average (at most 21.0, 15 of 150
   presents, the 50 ms cap hit 0 times)`

   Video memory comes from `IDXGIAdapter3::QueryVideoMemoryInfo` on the adapter of the device in use (local and
   non-local), sampled once a second on the writer thread; "peak sample" is the largest of those samples in
   the window, labelled as a sample because DXGI offers no true peak. The cost figures are measured with QPC
   around the recorder's own producer-side calls; the recording of the cost itself is part of what is
   measured.

4. Display statistics (corroboration, not scan-out):

   `Frame Warp hand-over checks: layer presents 247, layer present-refresh 247, layer sync 247 (stats valid);
   game presents 150, game present-refresh 150 (stats valid); DWM refreshes 300 over the window; layer
   pictures handed over after their boundary: 2 of 247 (at most 1.36 ms late); hand-overs exceeded DWM
   refreshes by 0`

## Tear and flip evidence

Tearing is not directly observable by software, and the plan does not pretend otherwise. What is recorded are
the conditions that make it possible or likely, and the counters that corroborate the hand-over cadence:

- the layer uses a no-wait tear-enabled present (`Present(0, DXGI_PRESENT_ALLOW_TEARING)`); the log already
  says so when the layer is made;
- how many layer pictures were handed over after the refresh boundary they were aimed at (the existing slot
  "late" count, now with the worst lateness in the same window);
- `GetFrameStatistics` on both swap chains, read once per window on the thread that owns the chain: the
  game chain as today (already gated on `PresentRefreshCount == SyncRefreshCount` for the latency tracker),
  the layer chain the same way; each read is marked "stats valid" or "stats not available". Presents above
  refreshes means pictures did not each get a refresh of their own. Per the research note, flip statistics
  are unreliable in some multi-monitor and overlay setups, so a missing read is recorded as missing and never
  as zero;
- DWM's refresh counter delta over the same window, from `DwmGetCompositionTimingInfo` on the writer thread:
  the desktop's own count of how many refreshes happened while those hand-overs were made.

## Incidents

When a trigger fires, the writer thread opens `<run>-incident-<n>.txt` containing the trigger line, the
record and event lines of roughly the 10 seconds before it (from its in-memory ring) and the 5 seconds after
it, then closes the file. Triggers: any failure reason code, any player marker, a hand-over gap of 3x the beat
or more, and the first queue overflow after a clean window. While one incident is open, further triggers are
noted inside it rather than opening another. At most 20 incidents per run (the count of triggers beyond that
is recorded in the report). The ring costs about 150 KB of memory and no hot-path work: the writer thread
maintains it from records it has already drained.

## The marker key

F9 (F10, Page Up and Page Down are already used by the add-on). The key is polled where F10 is polled and
only acts when the foreground window belongs to the game's process; the poll does nothing but enqueue a
marker record. The writer thread then writes:

- a `Frame Warp mark: 3 at 03:58.2` line in the log and `<run>-events.log`, with the same state as a stall
  line and the count of gaps over 1.5x the beat in the 3 seconds before it;
- the marker number in the `mark` column of the timeline from that row on, so the felt moment lines up with
  the pictures around it;
- an incident snapshot for the marker;
- a section in the report listing each marker with its time and surrounding figures.

The key is a single constant; if F9 clashes in a game it can be changed. A file-based trigger is not planned.

## The session report (`<run>-report.txt`)

Replaced atomically at every window, so it is always complete up to the last window. Sections: run
configuration (as in the timeline header); whole-session totals and rate; whole-session gap percentiles
p50/p95/p99/worst and stall counts and lost time at 1.5x/2x/3x; the not-shown and failure reason counts;
total hold-back count, average and worst, cap hits; a table of every 5 s window (time, pictures handed over a
second, median/p95/worst gap, stalls over 2x and 3x, held-back count and average, layer fence average and
worst, video memory at the window end); the ten worst single gaps with the state beside them; markers with
their surrounding figures; display-statistics totals and how many reads were unavailable; recorder cost and
dropped-record count.

## Where the code goes

New module `src/session_record.h` and `src/session_record.cpp`: plain C++ (no ReShade types; DXGI only for the
memory and flip reads), owning the record format, the bounded queue, the writer thread, the files, the window
statistics, the percentiles, the stall test, the incident ring, the report text and pruning. It is added to
the compile lists in `build.bat`, `build\make_addon.cmd` and the test build, and gets its own offline test
header with synthetic record streams (percentiles, stall counting against a beat, the 30 fps cap not read as
a stall, the 2x/3x buckets, queue overflow accounting, CSV column count, atomic report replacement, incident
window contents).

Hooks in `src/framewarp.cpp` are observation only - each turns a value that already exists into an enqueued
record; none moves, reorders or re-gates anything:

| Where | What is enqueued |
|---|---|
| `on_present` entry and return (the game's present) | hand-over time, whether the layer was on top |
| hold-back block at L10734-10743 | the wait actually taken, whether the 50 ms cap was hit (still the watcher fence: this is the game holding its own present back while the layer's work finishes) |
| `over_thread` L7803-7806 | `card_busy` when the layer thread gives up on the card still being on the previous picture |
| `over_thread` L7824-7831 | `timed` and the submission-to-fence lag, from the layer's own fence wait |
| `over_draw` L7449-7458 and each return above | the hand-over (`L`/`A`) with `shown_at`, slot lateness, pace, and the reason code for every exit that is not a hand-over |
| `over_thread` L7724, L7738, L7741 | `taken_replaced` and `taken_stale` |
| `line()` at L8070 (called from `warp_at_present`, L8434) | the game chain's `GetFrameStatistics` read, once per 5 s window |
| F10 polling at L8455 | the F9 marker check, same foreground-process gate |

The layer thread reads the layer chain's `GetFrameStatistics` at its own 5 s boundary (the swap chain is only
touched on the thread that owns it). `layer_objects.h/.cpp` get the small extension that hands the reset and
close HRESULTs back. Not touched: the shader text and descriptor ranges, `forget_picture` fence/step order,
the release stage order and pending contract, the order of `on_present_inner`, the marker experiments,
`warp_at_present` control flow and the protected files listed in AGENTS.md. With the switch file absent,
every hook is a branch on one cached flag and nothing else. `FRAMEWARP_TEST_HOOKS` stays on the camera-test
compile lines only; the offline suite must stay at 45 PASS plus the new recorder tests, with no new compiler
warnings.

## Cost

Nothing is added on the GPU: no passes, copies, queries or readbacks; every number is a timestamp, a fence
value or a counter the add-on already has, plus two `GetFrameStatistics` reads and one DWM timing read per
5 s window and one DXGI memory query a second, all off the hot path. On the CPU, a producer's per-picture work
is building a fixed-size record and pushing it into the ring - well under a microsecond - while formatting,
statistics, report rewriting and file I/O are on the writer thread. The recorder measures its own producer-side
cost and the dropped-record count and prints both in every card line, so the claim is checked in every
session.

## Limits (what the record cannot tell)

- Hand-over times are not scan-out times; DWM can hold or defer a frame. The cadence is an estimate from
  hand-overs, corroborated with `GetFrameStatistics` and DWM's refresh counter, not captured from the monitor.
- The fence column is submission-to-fence latency on the layer's own queue; it includes queueing and
  scheduling, and it does not include the layer's `Present` call (reported separately) or the time the screen
  takes to show the picture.
- Tearing is inferred from conditions (no-wait tear-enabled present, late hand-overs, presents over
  refreshes), not observed.
- Flip statistics can be unavailable (multi-monitor, overlays, fullscreen optimisations); an unavailable read
  is flagged, never filled in.
- Video memory is sampled once a second, not continuously; the budget is DXGI's, not a promise.
- GPU clock, temperature and power are not recorded; if the card slows down late in a session, the record
  shows that it did and by how much, but not why.
- A gap is classified against the beat the add-on was aiming at; if the aim itself was wrong, the cadence
  line says what beat was used, and the timeline allows any other threshold to be applied afterwards.
- This layer does not say why the add-on made a particular choice (aim, frame selection, gate timing, stale
  resources, warp path). That is the second layer below.

## The second layer: an internal FrameWarp trace

The experience recorder answers "what was it like". A separate follow-up answers "why did the add-on do
that": the same writer thread, record vocabulary, incident mechanism and run ids, fed with correlated
decision state - the camera aim the warp used and how old it was, which game frame was chosen and why it was
accepted or rejected, gate open waits and their lateness, slot reuse and stale-resource detections, the warp
path taken (Reflex, software, plain) and its outcome. It does not dump every camera matrix every frame;
records are emitted only when a decision is unusual, a state changes or an incident is open, and an incident
snapshot adds the state that explains the event. Nothing in this document depends on it, and it is not
scheduled here.

## How the answer to "what was it like?" is produced

From the report (whole-session figures, the per-window table, the worst gaps with their state, the reason
counts, the markers) and the timeline and incident rows around the markers and worst gaps, in plain terms:
how long the session ran and at what rate pictures were handed over; where the cadence was steady and where
it was not; how many gaps over 2x and 3x the beat and how much time they cost, and which of them the player
marked; how the card's memory and the layer's submission-to-fence times moved; how many game frames were held
back and for how long; whether hand-overs outran refreshes and whether the display statistics were valid;
whether any picture failed and with what reason. It says "handed over" and "estimated cadence", not "shown
on the monitor", and if the record cannot support a statement, the answer says so instead of guessing.

## Plan of work

1. Recorder module: record format, bounded queue with overflow accounting, writer thread, CSV and report
   writers with atomic replacement, statistics, and the offline tests; no hooks yet. Suite goes from 45 PASS
   to 45 plus the new tests; no new warnings.
2. The observation hooks, the reason codes (including the `layer_objects` HRESULT hand-back), the new window
   lines, the marker key and the incident snapshots; build, run the offline suite.
3. Player run with `framewarp-session.on` placed beside the add-on (only with the player's go-ahead; the game
   is never launched by the agent). Afterwards the player asks "what was it like?" and the answer is checked
   against what the player remembers - the markers are there to make that comparison concrete. Thresholds and
   line wording can be tuned from that run.
4. This document's status line is updated with the outcome, the same way the v1.x plans record theirs. The
   internal trace (second layer) gets its own plan if wanted.
