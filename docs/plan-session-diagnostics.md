# FrameWarp session diagnostics: a record of what a play session was like

Date: 31 December 2026
Base: main at ff87b83 (add-on build 3028678; the v1.0-beta tag is 580b09f, v0.5 is 6a0753f; the build stays
beta).
Status: implemented in commit bdab835 (31 December 2026, tag v1.0-in-progress): `src/session_record.h/.cpp`,
the observation hooks in `src/framewarp.cpp`, the result codes in `src/layer_objects.*`, and offline tests in
`tests/session_record_tests.h`. One real session on that built add-on is still to be run to confirm the
clean shutdown and the hand-over check lines in the field.

Revision 2 (31 December 2026): the timeline is a hand-over timeline, not a record of what the monitor showed;
the layer's completion is read from the layer's own fence, not the watcher's; pictures that were not handed
over get reason codes; formatting and file work move to a writer thread behind a bounded queue; incident
snapshots and a second, internal-trace layer are added.

Revision 3 (31 December 2026): revised after a second review of revision 2.
- Both a submission-to-fence and a hand-over-to-fence time are recorded - the add-on's existing lag starts
  before `layer_submit()`, not at the hand-over - and fence completion has three states (done, patience ran
  out, wait could not be set up).
- Reason codes are organised by outcome, not by counter. Epoch changes are lifecycle events; stale-picture
  discards are routine and name the epoch; the discard paths that today have no counter at all are added
  (layer not eligible, no recent picture, objects or screen not made); queue replacement and queue trimming
  are separate; a failed warp evaluation is a degraded hand-over, not a picture that was not shown.
- The queue contract is a bounded lock-free multi-producer ring with the sequence number assigned at the
  claimed slot, and the writer thread is the only writer of every session file; the overhead is measured,
  not assumed.
- The expected beat (with its source and confidence) is kept apart from the rolling observed cadence, and a
  sustained drift raises a cadence-shift event.
- The marker key is polled by its own thread, independent of the game presenting.
- Every record carries correlation ids (game frame, taken picture, layer picture, layer fence value, epoch,
  device/swap-chain generation, parent).
- The game's present is recorded as a request (the ReShade callback runs before the real present and its
  return proves nothing about it) and confirmed separately by `finish_present`, which carries no HRESULT.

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

This plan adds an opt-in session recorder that writes, per run, a per-picture hand-over timeline, the
outcomes of every picture the layer tried to draw (with reason codes and correlation ids), immediate stall
and failure lines, card and cost samples, display-statistics corroboration, incident snapshots and a "this
felt bad" marker key - into files that survive the session.

This is the first of two layers. This document is the session experience recorder: it can say that the layer's
hand-over cadence deteriorated and what the add-on and the card were doing at the time. It does not decide
whether the cause was a bad camera aim, a wrong frame choice, a stale resource, a late gate or a failure in
the warp path; that internal trace is the second layer, sketched at the end.

## Hand-over, not scan-out

The add-on has two swap chains over the game's window: the game's own and the extra-frames layer. The record
is a timeline of hand-overs:

- a layer picture is stamped with the CPU time just before the layer's `Present` call (the layer thread's
  hand-over); the game's present is stamped when the game's `Present` callback returns (the request to
  present, not proof that it happened - see "Present requests and finish_present");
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

## Present requests and finish_present

ReShade's `present` callback runs before ReShade performs the underlying present, so the add-on can time the
request (entry, hold-back wait, return) but its return does not confirm that the game's `Present` call
succeeded, and ReShade does not expose that call's HRESULT. What the add-on does get is
`finish_present`, raised after ReShade's present call has returned; the add-on already registers it for
`look_finished`. Its signature is void - it carries no HRESULT - so the record keeps three separate facts per
window: present requests seen, finish_present returns seen, and requests without a matching return by the end
of the window (unconfirmed). A missing return is a finding in itself, not a failed present; a failed present
of the layer's own chain is known directly, because the add-on makes that call and sees its HRESULT.

## Turning it on, and the files it writes

Switch: an empty file `framewarp-session.on` beside the add-on. Without it nothing is created, no extra work
is done and the log is exactly today's. With it, the add-on creates a folder `framewarp-sessions` beside
itself; each run is identified by its local start time and process id (for example
`20261231-182600-p5464`) and writes:

| File | Contents | Written by |
|---|---|---|
| `<run>-frames.csv` | one row per hand-over (column table below) | writer thread only |
| `<run>-events.log` | the run's [Frame Warp] lines (existing summaries and the new window, stall, failure and marker lines) and the lifecycle/state-change lines | writer thread only |
| `<run>-report.txt` | the whole-session report: totals, percentiles, worst windows, worst stalls, outcomes, markers, card, cost | writer thread only |
| `<run>-incident-<n>.txt` | an incident snapshot: about 10 s before a trigger and 5 s after it | writer thread only |

The writer thread is the only code that opens or writes a session file. Lines the add-on logs with `say()`
still go to ReShade.log as today; when a session is active the logging path copies the finished line (fixed
512-byte text record, long lines truncated and counted) into the queue, and the writer appends it to the
events file. No other thread touches a session file.

The report is replaced atomically: it is written to `<run>-report.tmp` and renamed over the old one
(`MoveFileExW` with `MOVEFILE_REPLACE_EXISTING`), so a crash during a rewrite cannot leave a half report. The
add-on is pinned (DllMain keeps the module loaded with `GET_MODULE_HANDLE_EX_FLAG_PIN`), so no unload step is
relied on: the files are flushed at each 5 s window boundary, and a hard exit loses at most the current
window. `AddonUninit` also calls `session_record::stop()` when ReShade unloads the add-on, so a clean exit
writes the final partial window and closes the files.

If the folder or a file cannot be opened, one line says so once (`Frame Warp session: ... could not be
written; nothing is recorded`) and the recorder switches itself off; it does not retry every window. Old runs
are kept: the newest 20 run sets are kept and older ones are pruned at session start. A 10-minute run is about
4 MB of timeline (about 120 bytes per row) and about 3 MB of event log; incidents are capped at 20 per run.

## How the recorder runs: writer thread, queue, overflow

The present hook and the layer thread are hot and must not format strings, sort, rewrite reports or wait on a
disk. So they only hand over compact, fixed-size records (kind, sequence number, QPC microseconds, thread id,
correlation ids and a handful of integer fields) to a bounded queue, and a single writer thread created when
the session starts does all formatting, statistics, file writes, report rewrites and incidents.

**Queue contract.** The queue is a bounded lock-free multi-producer, single-consumer ring (capacity 8,192
records; the classic per-cell sequence scheme, where a producer claims a position with an atomic
compare-and-exchange and writes its record into that cell).

- The sequence number is the claimed queue position, assigned at the serialization point inside the queue, so
  sequence order is exactly the writer's order. Two producers can therefore never be written in an order that
  disagrees with their sequence numbers. The QPC timestamp is still taken on the producing thread just before
  the claim, so timestamps and sequence order can differ by well under a microsecond; the reader sorts by
  sequence.
- The queue never blocks a producer. If the queue is full the producer's claim fails at once and the record
  is dropped; drops are counted globally and per producer (present hook, layer thread, logging, poller,
  marker). The writer's stream has a gap in the sequence numbers, the drop counts are written in every
  window line and in the report, and the first drop after a clean window writes an event line and triggers
  an incident. Records are never silently lost.
- No allocation, formatting or file access is done by any producer. The producer-side work is: read a few
  integers that already exist, fill a fixed-size record, timestamp it once, claim a cell and copy the record
  in.
- The producer-side cost is not assumed: the recorder times its own enqueue calls with QPC (sum, count, worst
  per producer kind) and prints the result in every card line and in the report, next to the drop counts.
- The writer thread drains the queue, appends to the CSV and the event log, keeps the last 10 s of records
  and lines in memory for incidents, and on each 5 s boundary computes the window statistics from the record
  stream and rewrites the report. It wakes on a condition variable with a short timeout and also on its 5 s
  timer.

## The timeline (`<run>-frames.csv`)

The file begins with `#` header lines: run id, build, start time, resolution, refresh period, ExtraFps,
BaseFpsLimit, BaseFpsCap, InputDelay, layer mode (test / waitable). Then one data row per hand-over, comma
separated:

| Column | Meaning |
|---|---|
| `t_ms` | time since session start, milliseconds with 3 decimals |
| `seq` | record sequence number (queue position) |
| `src` | `G` game present request, layer not on top; `L` layer picture on a new game frame; `A` layer picture for a newer aim between game frames; `g` game present request while the layer is on top (goes beneath) |
| `over` | 1 if the layer is on top at this moment, else 0 |
| `gap_ms` | gap since the previous hand-over that went to the screen (for G, L, A); empty for `g` |
| `late_us` | hand-over lateness against the refresh boundary it was for (layer pictures: slot offset; game presents: offset from the broken-out boundary) |
| `refresh_us` | refresh period in use, microseconds (empty if unknown) |
| `pace` | layer pace in refreshes per picture (1 or 2); 0 when the layer is not on top |
| `submit_fence_us` | layer pictures: submission-to-fence latency - from just before `layer_submit()` (the existing `sent_us`) until the layer's own fence showed the picture's command list done; empty unless `fence_state` is `done` |
| `hand_fence_us` | layer pictures: hand-over-to-fence latency - from `shown_at` (just before the layer's `Present` call) until the same completion; empty unless `fence_state` is `done` |
| `fence_state` | layer pictures: `done`, `timeout` (patience ran out) or `setup` (the wait could not be set up); empty for game rows |
| `fence` | layer pictures: the layer fence value that marks this picture done (`layer_submit()`'s sent value) |
| `pic` | layer picture id (one counter for the run); empty for game rows |
| `frame` | game frame id the row is about: for game rows the present's game frame; for layer pictures the game frame the picture was drawn from |
| `take` | taken-picture id (assigned when a taken picture is queued and drawn from); empty for game rows |
| `epoch` | the `g_epoch` value at this moment |
| `gen` | device/swap-chain generation (incremented when the card's device or the layer's screen is made anew) |
| `wait_us` | game presents: time this present spent held back (0 if not held; cap hits are counted in the window line and the report); layer pictures: time the layer thread waited for the card to finish the picture before |
| `age_us` | age of the newest whole game frame at this hand-over |
| `mark` | number of the most recent player marker, 0 before the first |

**Which times the fence columns use.** `over_draw` takes `sent_us = now_us()`, then calls `layer_submit()`
(`ExecuteCommandLists` and a fence `Signal`), and only later takes `shown_at = now_us()` before the layer's
`Present`. The lag the layer thread measures today (`now_us() - sent_us` at its patience wait) therefore
begins at submission, not at the hand-over. The timeline records both: `submit_fence_us` is the same
measurement as today's "the card had each done X ms after it was handed over" line, and `hand_fence_us` is the
same completion time measured from `shown_at`. Their difference is the cost of `layer_submit()` itself.
Completion is observed at the layer thread's wait, so it can be later than the moment the fence truly
completed by the wait's wake-up granularity; that is a property of every fence wait in the add-on.

**The fence is the layer's own.** The extra-frames layer has its own queue and fence in `layer_objects.cpp`
(`g_over_queue` / `g_over_fence`, the `fence` and `sent` in `layer_get()`), signalled by `layer_submit()`.
The wait that observes completion is the layer thread's `SetEventOnCompletion` wait with `patience = period /
1000` ms (100 ms while the layer is not yet visible); today a failed `SetEventOnCompletion` and a wait that
returned without the fence done are indistinguishable (both simply do not count the picture as timed). The
timeline separates them as `setup` and `timeout`. The watcher fence in `watcher_state.cpp` belongs to the
other queue (the game's frame warps) and is used in this plan only for the game-present hold-back wait at
L10734-10743, which really does wait on it.

The fence covers the warp and copy command list submitted before the layer's `Present` call, not the `Present`
call itself (the fence signal is issued before `Present`). The cost of the `Present` call is the existing
separate "handing one over and presenting it took at most X ms" figure. So `submit_fence_us` and
`hand_fence_us` are submission-to-fence and hand-over-to-fence latencies throughout: both include queueing
and scheduling on the layer's queue, not just the time the GPU spent executing the warp.

## Outcomes and reason codes

Every attempt the layer makes ends in exactly one of five outcomes. Today's counters smear some of them
together (one `failed` counter covers reset, close and warp evaluation; the epoch check counts nothing) and
one outcome (degraded) has no category at all. The recorder classifies each attempt once, by outcome:

1. **Handed over, warped** - a layer picture drawn with the warp (fresh or newer aim). Goes to the timeline
   as `L` or `A`.
2. **Handed over, degraded** - the warp evaluation returned false and the picture was still handed over as
   the game made it. Counted per window as `warp_eval_failed`; a window with any degraded picture after a
   window with none writes an event line.
3. **Not handed over, by design (routine)** - counted per window, no event line.
4. **Failed** - an error stopped the attempt; an immediate event line with the reason and HRESULT where one
   exists, and an incident.
5. **Lifecycle** - not an attempt at all: the picture set was let go of (`forget_picture()` increments
   `g_epoch`), the device or the layer's screen was made anew. A state-change event line with the new
   generation or epoch is written; discards that follow from it reference the new epoch.

Routine outcomes (counted per window):

| Code | Where | Meaning |
|---|---|---|
| `same_aim` | `over_draw`, `same && !fresh` | the aim has not changed since the picture already shown |
| `no_take` | `over_draw`, `!fresh` with nothing taken | no picture to draw |
| `not_shown` | `over_draw`, the `!show` return | drawn for the test but not meant to be shown |
| `slot_passed` | `over_draw`, waitable frame-latency wait returning not-ready | the screen had not taken the picture before; slot passed over |
| `card_busy` | `over_thread`, after the 4 ms wait on the layer's fence | the card was still on the previous picture |
| `taken_replaced` | `over_thread` taken queue | an undrawn taken picture was replaced by a newer one (`fresh` already true) |
| `taken_trimmed` | `over_thread` taken queue | the taken queue was trimmed past 8 entries |
| `taken_stale` | `over_thread` and the `over_draw` top | a taken picture was discarded because its epoch is no longer current (names the epoch) |

State changes (written once when the state begins, not per iteration; the reason is recorded):

| Code | Where | Meaning |
|---|---|---|
| `not_eligible` | `over_thread`, `showable` false (L7681-7693) | the layer is not allowed over the game: off, gave up, menu open, game not foreground, minimised, ExtraFps 0, breaker hooked, frame generation asked, fallback untrusted, screen failed. The taken queue that is cleared at this point is counted (`taken_cleared`) - today it is dropped with no counter |
| `no_recent_picture` | `over_thread`, `!have` or `now - taken_us > 150000` | nothing taken for 150 ms (loading or stopped); the game's own window is seen again |
| `objects_unavailable` | `over_thread`, `layer_objects()` or `screen_make()` failed | the layer's objects or swap chain could not be made; retried every 50 ms - recorded when the failure begins, not on each retry, with the HRESULT where the maker has one |

Failures (event line + incident):

| Code | Where | Meaning |
|---|---|---|
| `reset_list` | `over_draw`, `layer_reset_list` returned null | the allocator or command list reset failed |
| `close_list` | `over_draw`, `layer_close_list` returned false | the command list could not be closed |
| `present_failed` | `over_draw`, the layer's `Present` returned a failed HRESULT | the hand-over itself failed (the one failure the add-on sees the HRESULT of directly) |
| `objects_failed` | `layer_objects()` / `screen_make()` | a one-time construction failure that leaves the layer unable to show (distinct from `objects_unavailable` only in that the maker has given up or has said the screen cannot be made) |

`layer_reset_list` and `layer_close_list` drop the HRESULT today (they return null / false);
`layer_objects.cpp` is extended to hand it back, without changing what they do.

A per-window line gathers the counts:

`Frame Warp not handed over: same aim 41, nothing taken 12, not meant to be shown 0, slot passed 2, card busy
1, taken replaced 3, taken trimmed 0, taken stale 0; degraded (warp eval failed) 0; failures: reset list 0,
close list 0, present 0, objects 0; state changes: not eligible 0, no recent picture 0, objects unavailable
0`

## New window lines (in the log and `<run>-events.log`)

The existing 5-second summaries stay exactly as they are. The writer thread adds its own lines on its 5 s
window boundary (measured from the record stream, so the two are within a frame of each other; every line
carries the window's start and end time):

1. Hand-over cadence, with the expected beat and how much it is trusted:

   `Frame Warp hand-over: 58 pictures a second handed over (median gap 16.7 ms); gaps p50 16.7, p95 33.4, p99
   51.2, worst 126.0 ms; over 1.5x the beat: 7 gaps, 0.61 s lost; over 2x: 3 gaps, 0.28 s lost; over 3x: 1
   gap, 0.13 s lost; expected beat 16.7 ms (source: layer on top, refresh x pace; confidence: high); rolling
   observed 16.7 ms, steady`

   The **expected beat** is not measured from the gaps on screen while the layer is on top:

   | Source | Beat | Confidence |
   |---|---|---|
   | layer on top | refresh period x pace in refreshes (from the desktop timing and the layer's own pace) | high - independent of the measured gaps |
   | layer not on top, a cap is configured | the cap (BaseFpsLimit / BaseFpsCap as set in the ini; the game may not hold it) | medium |
   | layer not on top, no cap | the median gap of the game's own hand-overs in the first stable 10 s after start-up, pinned for the session | medium |
   | none of the above usable | no beat | unknown |

   The **rolling observed cadence** is the window's median gap and is always reported next to it, so the two
   can be compared: the expected beat cannot drift to match a slowdown, and the drift is visible directly. A
   **cadence-shift event** is written when the rolling median is 1.5x or more above (or 1/1.5 or below) the
   expected beat for three windows running - the gradual 60 -> 30 fps case - and when it returns within 20%
   of the beat; both carry the two values and their sources. When the source is `unknown`, gaps are reported
   and percentiles shown, but the stall classes are left empty rather than guessed. Each gap is classified
   at 1.5x, 2x and 3x the beat; "lost" time is the gap minus one beat.

2. A stall line, written when a gap reaches 2x the known beat (at most 5 lines a second), with the state at
   that moment:

   `Frame Warp stall: 126.0 ms gap between hand-overs (beat 16.7 ms, 7.5x; source layer on top); previous
   pictures: A 16.7, L 16.7, A 16.7; layer thread waited 4.1 ms for the card; last layer picture pic 1843
   fence 912: hand-over-to-fence 88.2 ms, submission-to-fence 88.4 ms, fence state done; game frame 1811,
   31.4 ms old; 15 of 150 game presents held back; video memory 3.1 of 3.6 GB`

3. Card state and the add-on's own cost:

   `Frame Warp card: video memory 2.94 of 3.60 GB in use (budget 3.60; peak sample 3.12), shared 0.12 of 8.0
   GB; the recorder cost 0.6 us a record on average (at most 4.1 us; present hook 0.7, layer thread 0.5,
   logging 0.4 us) and 0 records were dropped; the present hook took 0.21 ms a present on average (at most
   4.3, the card's work excluded); the layer's thread spent 0.42 ms a picture (at most 2.9); the game was
   held back 3.1 ms a present on average (at most 21.0, 15 of 150 presents, the 50 ms cap hit 0 times);
   game present requests 150, finish_present returns 150, unconfirmed 0`

   Video memory comes from `IDXGIAdapter3::QueryVideoMemoryInfo` on the adapter of the device in use (local and
   non-local), sampled once a second on the writer thread; "peak sample" is the largest of those samples in
   the window, labelled as a sample because DXGI offers no true peak.

4. Display statistics (corroboration, not scan-out):

   `Frame Warp hand-over checks: layer presents 247, layer present-refresh 247, layer sync 247 (stats valid);
   game chain presents 150, present-refresh 150 (stats valid; the chain's counters can jump in bulk while
   covered); layer chain refreshes 247 over the window; layer pictures handed over after their boundary:
   2 of 247 (at most 1.36 ms late); hand-overs exceeded layer chain refreshes by 0`

## Tear and flip evidence

Tearing is not directly observable by software, and the plan does not pretend otherwise. What is recorded are
the conditions that make it possible or likely, and the counters that corroborate the hand-over cadence:

- the layer uses a no-wait tear-enabled present (`Present(0, DXGI_PRESENT_ALLOW_TEARING)`); the log already
  says so when the layer is made;
- how many layer pictures were handed over after the refresh boundary they were aimed at (the existing slot
  "late" count, now with the worst lateness in the same window);
- `GetFrameStatistics` on both swap chains, read once per window on the thread that owns the chain: the
  game chain as today (already gated on `PresentRefreshCount == SyncRefreshCount` for the latency tracker),
  the layer chain the same way; each read is marked "stats valid" or "stats not available". The counters
  are cumulative, so each valid read is turned into its change since the previous valid read; presents
  above refreshes means pictures did not each get a refresh of their own. In the field the game chain's
  counters froze for 15-60 s and then jumped in bulk while the layer covered its window, so its per-window
  figures are labelled as chain counters that can jump in bulk, its totals are checked against the counted
  game presents (G + g rows), and only the layer chain's refresh counter is used as the window's refresh
  count. Per the research note, flip statistics are unreliable in some multi-monitor and overlay setups, so
  a missing read is recorded as missing and never as zero;
- DWM's `DwmGetCompositionTimingInfo` supplies the display's refresh rate only (at session start): its
  `cRefresh` counts composition cycles (about 1.5 per display refresh on a 60 Hz screen in the field), not
  refreshes, so it is not used as a refresh count.

## Correlation ids

The sequence number identifies a recorder entry; it does not identify the picture the entry is about. So
every record - timeline row, outcome, event line, incident line - carries the ids that let a later reader
follow one picture from the game to the screen:

| Id | Assigned when | Meaning |
|---|---|---|
| `frame` | a game frame is taken / presented | the add-on's game-frame counter |
| `take` | a taken picture is queued | the taken picture's id; its parent is `frame` |
| `pic` | a layer picture is drawn | the layer picture's id; its parent is the `frame` and `take` it was drawn from |
| `fence` | `layer_submit()` | the layer fence value that marks the picture done |
| `epoch` | `forget_picture()` | the picture-set epoch (incremented by `g_epoch++` inside it) |
| `gen` | the card's device or the layer's screen is made anew | device / swap-chain generation |

With them an incident reads as a chain rather than a list: game frame 1842 -> taken 1842 (take 77) -> replaced
-> taken 1843 (take 78) -> layer picture 1844 (pic 513, fence 912, epoch 3, gen 2) -> handed over -> fence
done. Reason records, event lines and incidents name the ids of the picture concerned; the timeline carries
them in its columns.

## Incidents

When a trigger fires, the writer thread opens `<run>-incident-<n>.txt` containing the trigger line, the
record and event lines of roughly the 10 seconds before it (from its in-memory ring) and the 5 seconds after
it, then closes the file. Triggers: any failure reason code, any player marker, a hand-over gap of 3x the
known beat or more, the first queue drop after a clean window, and a cadence-shift event. While one incident
is open, further triggers are noted inside it rather than opening another. At most 20 incidents per run (the
count of triggers beyond that is recorded in the report). The ring costs about 150 KB of memory and no
hot-path work: the writer thread maintains it from records it has already drained.

## The marker key

F9 (F10, Page Up and Page Down are already used by the add-on). Polling it in the present path would make the
marker depend on the game presenting - exactly when the game is frozen for 500 ms the key press would not be
seen until presents resume, which is the one moment whose timestamp matters most. So the marker key gets its
own small poller thread, started with the session: it checks `GetAsyncKeyState(VK_F9)` about every 10 ms, only
when the foreground window belongs to the game's process, and on a press takes QPC immediately and enqueues a
marker record. The press can precede the stamp by up to one poll interval; the line records both the stamp
and the poll interval so that bound is known. The poller costs a couple of cheap calls every 10 ms and does
nothing else. It only runs while a session is active and stops with it.

The writer thread then writes:

- a `Frame Warp mark: 3 at 03:58.2` line in the log and the events file, with the same state as a stall line
  and the count of gaps over 1.5x the beat in the 3 seconds before it;
- the marker number in the `mark` column of the timeline from that row on, so the felt moment lines up with
  the pictures around it;
- an incident snapshot for the marker, including the state at the stamp (in particular whether pictures were
  being handed over at all, and the age of the last hand-over);
- a section in the report listing each marker with its time and surrounding figures.

The key is a single constant; if F9 clashes in a game it can be changed. A file-based trigger is not planned.

## The session report (`<run>-report.txt`)

Replaced atomically at every window, so it is always complete up to the last window. Sections: run
configuration (as in the timeline header); whole-session totals and rate; whole-session gap percentiles
p50/p95/p99/worst and stall counts and lost time at 1.5x/2x/3x, with the beat's source and confidence, and
the list of cadence-shift events; the outcome counts (handed over warped / degraded / not handed over by
design / failed / lifecycle) with every reason code; total hold-back count, average and worst, cap hits; the
present-request / finish_present counts; a table of every 5 s window (time, pictures handed over a second,
median/p95/worst gap, rolling observed vs expected beat, stalls over 2x and 3x, held-back count and average,
layer hand-over-to-fence and submission-to-fence average and worst, fence states, video memory at the window
end); the ten worst single gaps with the state beside them; markers with their surrounding figures;
display-statistics totals and how many reads were unavailable; recorder cost per producer and dropped-record
count.

## Where the code goes

New module `src/session_record.h` and `src/session_record.cpp`: plain C++ (no ReShade types; DXGI only for the
memory and flip reads), owning the record format, the lock-free bounded ring and its drop accounting, the
writer thread, the files, the window statistics, the percentiles, the expected/observed beat logic, the stall
test, the incident ring, the report text and pruning, and the marker poller. It is added to the compile lists
in `build.bat`, `build\make_addon.cmd` and the test build, and gets its own offline test header with synthetic
record streams (percentiles, stall counting against a beat, the 30 fps cap not read as a stall, the 2x/3x
buckets, expected vs rolling beat and the cadence-shift event, queue overflow accounting and sequence order
under two producers, atomic report replacement, incident window contents, correlation-id chain for a
replaced taken picture).

Hooks in `src/framewarp.cpp` are observation only - each turns values that already exist into an enqueued
record; none moves, reorders or re-gates anything:

| Where | What is enqueued |
|---|---|
| `on_present` entry and return (the game's present) | present request: time, game frame id, whether the layer was on top, epoch, generation |
| hold-back block at L10734-10743 | the wait actually taken, whether the 50 ms cap was hit (still the watcher fence: this is the game holding its own present back while the layer's work finishes) |
| `finish_present` (a second handler next to `look_finished` at L11453) | the time ReShade's present call returned, matched to the open request |
| `over_thread` L7681-7693, L7747, L7754 | `not_eligible` (with the sub-reason and the cleared taken count), `no_recent_picture`, `objects_unavailable` - as state changes |
| `over_thread` L7803-7806 | `card_busy` when the layer thread gives up on the card still being on the previous picture |
| `over_thread` L7724, L7738, L7741 | `taken_replaced`, `taken_trimmed`, `taken_stale` (with ids) |
| `over_thread` L7824-7831 | the fence wait's outcome (`done` / `timeout` / `setup`), `submit_fence_us`, `hand_fence_us`, fence value, pic id |
| `over_draw` L7440-7458 and each return above | the hand-over (`L`/`A`) with `shown_at`, slot lateness, pace, ids, and the outcome code for every attempt that did not hand over (including `warp_eval_failed` as degraded) |
| `forget_picture` (L7973) and the device/screen remake sites | lifecycle: new epoch, new generation, with the cause |
| `line()` at L8070 (called from `warp_at_present`, L8434) | the game chain's `GetFrameStatistics` read, once per 5 s window |
| `say()` path | copy of the finished line into a text record for the events file (writer thread writes it) |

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
value or a counter the add-on already has, plus two `GetFrameStatistics` reads per 5 s window and one DWM
timing read at session start, and one DXGI memory query a second, all off the hot path. On the CPU, a producer's per-picture
work is filling a fixed-size record, one QPC stamp and a lock-free claim into the ring; formatting,
statistics, report rewriting and all file I/O are on the writer thread, and the marker poller runs every
10 ms. The recorder measures its own producer-side enqueue cost per producer kind and the drop counts and
prints them in every card line, so the claim is checked in every session; if those numbers ever turn out
high, the switch can be turned off or the per-picture timeline narrowed.

## Limits (what the record cannot tell)

- Hand-over times are not scan-out times; DWM can hold or defer a frame. The cadence is an estimate from
  hand-overs, corroborated with `GetFrameStatistics` (the layer chain's refresh counter; DWM supplies the
  display's refresh rate), not captured from the monitor.
- The fence columns are submission-to-fence and hand-over-to-fence latencies on the layer's own queue; they
  include queueing and scheduling, completion is observed at the layer thread's wait (so it may be later than
  the true completion by wake-up granularity), and they do not include the layer's `Present` call (reported
  separately) or the time the screen takes to show the picture.
- The game's present is a request seen in ReShade's callback; `finish_present` confirms the call returned, not
  that it succeeded, and no HRESULT for it is visible to the add-on.
- Tearing is inferred from conditions (no-wait tear-enabled present, late hand-overs, presents over
  refreshes), not observed.
- Flip statistics can be unavailable (multi-monitor, overlays, fullscreen optimisations); an unavailable read
  is flagged, never filled in.
- Video memory is sampled once a second, not continuously; the budget is DXGI's, not a promise.
- GPU clock, temperature and power are not recorded; if the card slows down late in a session, the record
  shows that it did and by how much, but not why.
- The expected beat is only as good as its source; when the source is unknown, gaps are reported unclassified.
- The marker stamp can lag the physical key press by up to one poll interval (about 10 ms).
- This layer does not say why the add-on made a particular choice (aim, frame selection, gate timing, stale
  resources, warp path). That is the second layer below.

## The second layer: an internal FrameWarp trace

The experience recorder answers "what was it like". A separate follow-up answers "why did the add-on do
that": the same writer thread, record vocabulary, correlation ids, incident mechanism and run ids, fed with
correlated decision state - the camera aim the warp used and how old it was, which game frame was chosen and
why it was accepted or rejected, gate open waits and their lateness, slot reuse and stale-resource
detections, the warp path taken (Reflex, software, plain) and its outcome. It does not dump every camera
matrix every frame; records are emitted only when a decision is unusual, a state changes or an incident is
open, and an incident snapshot adds the state that explains the event. Nothing in this document depends on
it, and it is not scheduled here.

## How the answer to "what was it like?" is produced

From the report (whole-session figures, the per-window table, the worst gaps with their state, the outcome
counts, the markers) and the timeline and incident rows around the markers and worst gaps, in plain terms:
how long the session ran and at what rate pictures were handed over; where the cadence was steady and where
it was not; how many gaps over 2x and 3x the beat and how much time they cost, and which of them the player
marked; how the card's memory and the layer's fence latencies moved; how many game frames were held back and
for how long; whether hand-overs outran refreshes and whether the display statistics were valid; whether any
picture failed (and with what reason) or was handed over degraded. It says "handed over" and "estimated
cadence", not "shown on the monitor", and if the record cannot support a statement, the answer says so
instead of guessing.

## Plan of work

1. Recorder module: record format and ids, lock-free bounded ring with drop accounting, writer thread, CSV
   and event-file writers (single writer), atomic report replacement, statistics, expected/observed beat and
   cadence-shift event, and the offline tests; no hooks yet. Suite goes from 45 PASS to 45 plus the new
   tests; no new warnings.
2. The observation hooks, the outcome codes (including the `layer_objects` HRESULT hand-back), the new window
   lines, the marker poller, the `finish_present` handler, the lifecycle events and the incident snapshots;
   build, run the offline suite.
3. Player run with `framewarp-session.on` placed beside the add-on (only with the player's go-ahead; the game
   is never launched by the agent). Afterwards the player asks "what was it like?" and the answer is checked
   against what the player remembers - the markers are there to make that comparison concrete. Thresholds and
   line wording can be tuned from that run.
4. This document's status line is updated with the outcome, the same way the v1.x plans record theirs. The
   internal trace (second layer) gets its own plan if wanted.
