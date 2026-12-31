# Architecture notes: shared state, locks, atomics and teardown

Status: verified snapshot of the code, not a design ideal and not a promise that the present structure is the
best one. It exists so that changes to `src/framewarp.cpp` can be made without quietly breaking a rule that the
file already keeps.

- Verified against: `main` at commit `e5a1b24` (`Replay measured movement profiles through the option B predictor offline`).
- Date of verification: 31 December 2026.
- Scope: `src/framewarp.cpp` (14,868 lines at that commit). Other source files are mentioned only where they
  carry their own locks or atomics that a reader of `framewarp.cpp` needs to know about.
- Line numbers in this file are for that commit. They will drift. Function names, lock names and object names
  are the durable references; use the line numbers only to find the code quickly.

## How to read this file

- **Verified** means checked directly in the source at that commit, and for lock order also checked with a
  mechanical scan of every lock operation (token/brace-based, over-approximate). The checks and their limits
  are described below.
- **Assumed** means consistent with the code as read, but not proven: it depends on an external caller, a
  threading convention, or a platform guarantee that this audit did not test.
- **Uncertain / not verified** marks questions the audit could not answer. Do not build a refactor on one of
  these without first checking the answer in the code or in a run.

What was done: every `EnterCriticalSection` / `LeaveCriticalSection`, `lock_guard`, `AcquireSRWLock*` /
`ReleaseSRWLock*` and `call_once` use in `src/framewarp.cpp` was matched and checked for imbalance and
re-entry; lock spans were overlapped within each function and followed through calls to other functions in the
same file; the result was closed transitively and checked for cycles. Atomics were read by declaration and
by role. Teardown was read function by function.

What was not done and cannot be concluded from this file:

- The game was not run. No dynamic lock-order checker, ThreadSanitizer run, stress test or gameplay observation
  was part of this audit.
- Callbacks into the add-on from ReShade, D3D12, DXGI, NVIDIA NGX, Streamline 1.x, Detours, XInput or the raw
  input subsystem are not modelled. Locks those libraries hold when they call the add-on, and callbacks that
  may re-enter the add-on on the same or another thread, are outside the graph. A cycle that passes through
  external code therefore cannot be ruled out by "no cycles found" below.
- Wait relationships through OS objects (events, fences, thread handles, the COM ref-count of a device) are not
  lock edges in the graph. They are described where they matter, but not included in the cycle check.
- Where a function was only glanced at and its lock use copied from its signature or from a comment, the entry
  says so. The most important uncertain items are collected at the end of each section.

The audit found no imbalance, no same-function re-entry, and no lock-order cycle in the static graph. The three
`return` statements that appear inside raw `EnterCriticalSection` spans are lambda returns (see Section 2.2),
not early function exits.

## 1. Execution contexts

| Context | Started / owned by | Stopped / joined by | Work it does | Named locks seen on its paths |
|---|---|---|---|---|
| Game render thread(s), present thread and ReShade callbacks | The game and ReShade | The game; device and swap-chain callbacks | `on_set_frame_camera`, `on_set_constants`, `sl1_set_constants`, `on_init_swapchain`, `on_destroy_swapchain`, `on_present_inner`, `on_destroy_device`, `warp_at_present`, HUD passes | Most locks in the file; see Section 2 |
| Raw input hook callbacks (on game threads) | The game's input path and this add-on's hooks | With the process | Raw input hook callbacks, `count_mouse_once`, `handed_out`, `rec` | `g_mouse_reads_lock`, `g_handout_lock`, `g_rec_lock` |
| `mouse_thread` and the hidden message window | `start_mouse` (866; thread at 873), started once from `AddonInit` (14831) | Never in this file; process lifetime. The thread handle is closed right after the ready event (881) | Pumps `mouse_proc` for the hidden `FrameWarpMouse` window; harness messages and posted reports | No named lock in `mouse_thread` or `mouse_proc` was found |
| `pad_thread` | `rec_flush` (582; detached `std::thread` at 588) when recording first starts | Detached; ends when recording ends | Reads the pad for the CSV record; calls `rec` | `g_rec_lock` through `rec` |
| `over_thread` (the add-on's own layer) | `over_thread_start` (9992; `CreateThread` at 10007); called from `own_objects` (10164, 10215) and `AddonInit` (14769) | `over_thread_stop` (10018), called from `release_device_objects` stage (0) | Owns its window and swap chain; takes pictures from `g_queue_of_taken`, calls `over_draw`, draws and presents | `g_ngx_lock`, `g_late_lock` (through `over_draw` -> `aim_again`), `g_lock` / `g_next_lock` / `g_mouse_reads_lock` / `g_rec_lock` / `g_stick_lock` (through `aim_again`), `g_taken_lock` (queue pop only) |
| `watch_the_card` | `own_objects` (10210), created after `g_sent_event` is made | `release_device_objects` stage (a): stop flag, event, 3 s wait, close handle | Waits on `g_sent_event`, follows fence `g_fence`, re-aims a gated frame through `aim_again`, records completion times and reports | `g_late_lock` around the gate re-aim; `g_lock`, `g_next_lock`, `g_mouse_reads_lock`, `g_rec_lock`, `g_stick_lock` through `aim_again` |
| One-shot beep thread | `beep` (10561; `CreateThread` at 10566) | Ends after one `Beep` | Plays a beep; the handle is closed immediately | None |

Notes:

- `over_thread` does not call `over_draw` while holding `g_taken_lock`. The two guards in `over_thread` around
  lines 9757 and 9789 only pop the queue; `take_plain` holds `g_taken_lock` only around its `push_back`
  (8586-8588). This is why there is no `g_taken_lock -> g_ngx_lock` edge.
- `aim_again` is documented `(Under g_late_lock.)` and is called only from `watch_the_card` (8213) and
  `over_draw` (9397), each of which holds `g_late_lock` across the call.
- `watch_the_card` creates its own local `finished` event (`CreateEventW`, 8176) and closes it when the loop
  ends (8276).

## 2. Locks

### 2.1 Inventory

Objects declared in `src/framewarp.cpp`:

| Lock | Kind, declared | Guards (as used at this commit) | Taken at (key sites) |
|---|---|---|---|
| `g_trace_lock` | `CRITICAL_SECTION`, 256, initialised in `DllMain` | Writes/flushes of the trace file `g_trace` | `row` 301-303; `line` 10558-10560 (flush) |
| `g_mouse_reads_lock` | `std::mutex`, 338 | The ring of reads the game has made of the mouse (`g_mouse_reads`, `g_mouse_reads_count`) | `mouse_read_at` 347-382; `count_mouse_once` 402-405 |
| `g_rec_lock` | `std::mutex`, 464 | The CSV record's text buffer and the recording flag's supporting data | `rec` 482-483; `rec_flush` 582-583 and 601-602 |
| `g_handout_lock` | `std::mutex`, 672 | The recent hand-outs of reports to the game (`g_handouts`) | `handed_out` 682-684; `warp_at_present` 11041 |
| `g_lock` | `CRITICAL_SECTION`, 1129, initialised in `DllMain` | Frame records (`g_frames`), game depth records, device/queue records, HUD debug records, and helpers' small tables | Long spans: `on_set_frame_camera` 3231-3459, `on_set_constants` 3856-3992, `sl1_set_constants` 4217-4367, `line` 10270-10312. Many short guards in helpers, including 2022-2276, 3094-3100, 3536-3553, 4024-4138, 4417-4514, 6175-6189, 7030-7148, 7289-7401, 7984-7986, 10149-10151, 10737-10745, 10915-10918, 10932-10950, 10978-10981, 11716-11725, 11778-11784, 12061-12063, 12395-12399, 12573-12577, 12656-12659, 12661-12711, 13781-13788, 13799-13839, 14045-14053, 14250-14254, 14647-14653 |
| `g_hud_rebuild_lock` | `SRWLOCK`, 1867, `SRWLOCK_INIT` | Serialises the once-only HUD shader rebuild decision and state (`g_hud_rebuilt`) | `hud_pipeline_wanted` 2335-2363 |
| `g_seq_code_lock` | `std::mutex`, 2603 | The sequence-code table (`g_seq_*`) | `seq_pipeline_made` 2614; `seq_pipeline` 2652; `seq_write` 2784 |
| `g_next_lock` | `std::mutex`, 2882 | The newest next-camera record (`g_next`) shared between game thread and warp side | `on_set_frame_camera` 3432-3439; `aim_again` 8123-8125; `warp_at_present` 11301 and 11315 |
| `g_looked_lock` | `std::mutex`, 2993 | The look bookkeeping block (`g_looked`) and the pending/speed hand-over from the game's own look code | `on_look_turn` 3104; `on_set_frame_camera` 3235-3290; `line` 10292-10310 |
| `g_stick_lock` | `std::mutex`, 3017 | The stick history ring (`g_stick`) | `stick_at` 3030; `on_set_frame_camera` 3387-3397 |
| `g_planes_lock` | `std::mutex`, 3507 | The plane-camera record (`g_planes`) | `on_plane_cameras` 3572; `line` 10448-10451 |
| `g_late_lock` | `CRITICAL_SECTION`, 5276, initialised in `DllMain` | The late-warp state at the gate (`g_gate`, `g_gates`, the per-slot `Own` being re-aimed) and the release of the watcher-read rings; `aim_next_camera` and `aim_again` are documented `(Under g_late_lock.)` | Long span `warp_at_present` 11637-11698; `open_gate` 7925-7930; `watch_the_card` 8209-8229 and 8236-8239; `over_draw` 9393-9400; `remake_own_objects` 10229-10240; `line` 10346-10351 and 10426-10429; `release_device_objects` stage (c) 14061-14074; `warp_at_present` 12277-12279 |
| `g_burst_lock` | `std::mutex`, 7461 | The burst record of before/after pictures and its notes | `burst_record` 7525; `burst_write` 7531 |
| `g_ngx_lock` | `std::mutex`, 8378 | Serialises the NVIDIA late-warp runtime's init, evaluate and release calls (`g_warp`) and protects the picture state handled by `over_draw` and `forget_picture` | `over_draw` guard from 9386; `forget_picture` guard from 10043; `g_warp.init` in `warp_at_present` 11452; `g_warp.evaluate` in `warp_at_present` 12122; `on_destroy_device` 14234-14237 (`g_warp.releaseDevice`) |
| `g_taken_lock` | `std::mutex`, 8399 | The queue of pictures handed to the add-on's own layer (`g_queue_of_taken`) and the plain-picture hand-over | `take_plain` 8586-8588; `over_thread` queue pops 9757 and 9789; `forget_picture` 10064-10065; `warp_at_present` 12289-12291 |
| `g_touched_lock` | `std::mutex`, 12925 | The "touched" present-analysis record (`g_touched_*`) | 12957, 13002, 13011 |
| `g_hudlook_lock` | `std::mutex`, 13143 | The HUD look pipeline map (`g_hud_pipelines`) and its bookkeeping | Many short guards 13188-13345; `release_device_objects` stage (j) 14193-14195 |

`std::once_flag g_big_once` (8775) guards `big_ready` (8777-8779): it builds the process-lifetime GDI atlas for
the large on-screen readout exactly once. It takes no other named lock inside its callback, and it is not
device-bound. It is outside the lock-order graph below.

Outside `framewarp.cpp`:

- `src/native_cameras.h` declares its own `std::mutex camera_lock` (line 7) and takes it in four functions
  (49, 59, 76, 110). It is a leaf in that file as read. Whether any `framewarp.cpp` path calls those functions
  while holding one of its own locks was not traced. Treat it as an unverified external edge.
- `src/sl1hook.cpp` has atomics and counters but no named mutex in the code read. Its hooks call back into
  `framewarp.cpp`; any locks the game, Streamline or Detours hold across those callbacks are unknown.
- `src/base_cap.h`, `src/camera_profiles.h` and `src/pc_latency.h` carry atomics only. `shaderwarp.*` and
  `latewarp.*` declare no lock or atomic of their own in the files read. None of these were included in the
  lock-order closure.

### 2.2 Matching and scoping

Verified at this commit:

- Every raw `EnterCriticalSection` in `src/framewarp.cpp` has a matching `LeaveCriticalSection` in the same
  function and on every path as read; no imbalance was found.
- No same-function re-entry was found: no lock is acquired a second time while already held in the same
  function (including `lock_guard` in a raw span).
- Three `return` statements sit lexically inside raw `EnterCriticalSection` spans:
  `on_set_constants` 3929 (inside `g_lock` 3856-3992), `warp_at_present` 10949 (inside `g_lock` 10932-10950),
  and `hud_debug_present` 12687 (inside `g_lock` 12661-12711). Each is a return from a lambda given to an
  algorithm, not a return from the enclosing function. The enclosing function's `LeaveCriticalSection` is
  still reached. Do not "clean these up" without checking the lambda boundary.
- `g_lock` and `g_late_lock` are Win32 critical sections, so the same thread can re-enter them without
  self-deadlock. That is a property of the lock type, not a licence to rely on re-entry: the audit found no
  re-entry, and callbacks that might cause one were not modelled.

### 2.3 Lock order (verified nesting edges)

The following edges mean: while the outer lock is held by a thread, code it calls can take the inner lock.
They are direct or call-edge relations; the transitive closure follows the table.

| Outer (held) | Inner (then taken) | Evidence at this commit |
|---|---|---|
| `g_ngx_lock` | `g_late_lock` | `over_draw` holds `g_ngx_lock` (guard from 9386) and takes `g_late_lock` 9393-9400. `forget_picture` holds `g_ngx_lock` (guard from 10043) and calls `open_gate` (7925), which takes `g_late_lock` 7927-7930 |
| `g_ngx_lock` | `g_taken_lock` | `forget_picture` guard from 10043 contains guard 10064-10065 |
| `g_ngx_lock` | `g_lock`, `g_next_lock`, `g_mouse_reads_lock`, `g_rec_lock`, `g_stick_lock` | Through `over_draw` -> (`g_late_lock`) -> `aim_again`; see the `g_late_lock` rows below |
| `g_late_lock` | `g_lock` | `watch_the_card` 8209-8229 and `over_draw` 9393-9400 hold `g_late_lock` and call `aim_again` (8038), which calls `aim_next_camera` (7980); `aim_next_camera` takes `g_lock` at 7984-7986 |
| `g_late_lock` | `g_next_lock` | `aim_again` takes `g_next_lock` at 8123-8125; both callers hold `g_late_lock` |
| `g_late_lock` | `g_mouse_reads_lock`, `g_rec_lock`, `g_stick_lock` | Through `aim_again`: `mouse_read_at` takes `g_mouse_reads_lock`; `rec` (called at 8152) takes `g_rec_lock`; `stick_at` takes `g_stick_lock` |
| `g_lock` | `g_looked_lock` | `on_set_frame_camera` holds `g_lock` 3231-3459 and takes `g_looked_lock` 3235-3290. `line` holds `g_lock` 10270-10312 and takes `g_looked_lock` 10292-10310 |
| `g_lock` | `g_stick_lock` | `on_set_frame_camera` guard 3387-3397 inside the `g_lock` span |
| `g_lock` | `g_next_lock` | `on_set_frame_camera` guard 3432-3439 inside the `g_lock` span |
| `g_lock` | `g_rec_lock` | `on_set_frame_camera` calls `rec` at 3414 and 3415 while holding `g_lock`; `rec` takes `g_rec_lock` at 482-483 |

Transitive closure of the verified graph:

- `g_ngx_lock` can be followed by `g_late_lock`, `g_lock`, `g_next_lock`, `g_mouse_reads_lock`, `g_rec_lock`,
  `g_stick_lock` and `g_taken_lock`.
- `g_late_lock` can be followed by `g_lock`, `g_next_lock`, `g_mouse_reads_lock`, `g_rec_lock` and
  `g_stick_lock`.
- `g_lock` can be followed by `g_looked_lock`, `g_stick_lock`, `g_next_lock` and `g_rec_lock`.
- No outgoing edge was found from `g_trace_lock`, `g_hud_rebuild_lock`, `g_seq_code_lock`, `g_planes_lock`,
  `g_burst_lock`, `g_touched_lock`, `g_hudlook_lock`, `g_handout_lock`, `g_looked_lock`, `g_stick_lock`,
  `g_next_lock`, `g_rec_lock`, `g_mouse_reads_lock` or `g_taken_lock`. In this file they are leaves.
- No cycle was found in this over-approximate graph. This is a statement about the static model, not a proof
  about the running add-on; see the limits at the top.

Note on `aim_again`: its two lock users are sequential, not nested with each other. `aim_again` first calls
`aim_next_camera` (which takes and releases `g_lock`), and later takes `g_next_lock` (and calls `stick_at`,
`mouse_read_at`, `rec`). Both happen under the caller's `g_late_lock`. Do not infer a `g_lock -> g_next_lock`
edge from that path; the only `g_lock -> g_next_lock` edge is in `on_set_frame_camera`.

### 2.4 Sequential, not nested

These pairs can look like nesting when reading one function, but the first lock is released before the second
is taken. They are not edges in the graph:

- `warp_at_present`: `g_late_lock` 11637-11698, then `g_lock` 11716-11725. Earlier short `g_lock` guards
  (10915-10918, 10932-10950, 10978-10981) and later ones (11778-11784, 12061-12063) are separate too.
- `release_device_objects`: `g_lock` 14045-14053, then `g_late_lock` 14061-14074; `g_hudlook_lock` 14193 alone
  in stage (j).
- `line`: `g_lock` 10270-10312, then `g_late_lock` 10346-10351 and 10426-10429, then `g_planes_lock`
  10448-10451, then `g_trace_lock` 10558-10560.
- `on_destroy_device`: `g_ngx_lock` 14234-14237 (around `g_warp.releaseDevice()`), then `g_lock` 14250-14254.
- `own_objects`: `g_lock` 10149-10151 only.
- `forget_picture`: `g_ngx_lock` is held for the main body, and a nested `g_taken_lock` guard 10064-10065 is
  taken and released inside it. (That one is an edge: `g_ngx_lock -> g_taken_lock`.)

### 2.5 Hold lengths and sensitive spots

These are not findings of a bug. They are the places where an extra call or an extra lock inside a span changes
what other threads wait on.

- `g_lock` is held across long spans: `on_set_frame_camera` 3231-3459 (229 lines), `on_set_constants` 3856-3992
  (137 lines), `sl1_set_constants` 4217-4367 (151 lines). The present, look and Streamline hooks all contend
  for it.
- `g_late_lock` is held for 62 lines in `warp_at_present` (11637-11698), and around all of `aim_again` in
  `watch_the_card` and `over_draw`. `aim_again` can in turn take `g_lock`, `g_next_lock`, `g_stick_lock`,
  `g_mouse_reads_lock` and `g_rec_lock`.
- `g_ngx_lock` is the outermost lock where it appears, and in `forget_picture` it is held across three fence
  waits: `g_over_fence` / `g_over_sent` (up to 2000 ms), `g_plain_fence` / `g_plain_sent` (up to 2000 ms), and
  `wait_for(g_sent)` (up to 2000 ms). On failure it returns without releasing anything and the waits are tried
  again later. Do not add a path that takes `g_ngx_lock` while holding one of its inner locks.
- `g_hud_rebuild_lock` is a single purpose lock around the once-only HUD shader rebuild. It is an SRW lock in
  exclusive mode only in the code read.

### 2.6 Uncertain in the lock picture

- External callbacks may hold locks from ReShade, D3D12/DXGI, NGX, Streamline, Detours, XInput or the raw input
  path while entering the add-on. Those are not in the graph.
- `src/native_cameras.h`'s `camera_lock` is a leaf in its own file. Any call from `framewarp.cpp` into those
  functions while one of the above locks is held was not traced, so no cross-file order is claimed.
- `g_lock` and `g_late_lock` allow recursive acquisition by the same thread. The audit found no explicit
  re-entry, but a callback could in principle cause one; this was not tested.
- The edge `g_late_lock -> g_rec_lock` exists because `aim_again` calls `rec`. `rec` is a recorder: it only
  writes when recording is on. The lock is still taken on every call when recording is off in the code read
  (the guard is at the top of `rec`), so the edge is real, not conditionally absent.
- Lock order was checked for the locks in this file only. A future edit that adds a lock acquisition inside a
  callee can create a new edge without changing the caller. Re-run the check or update this section when
  moving code.

## 3. Atomics

At this commit a text scan found 139 `std::atomic` declaration starts, which expand to 220 atomic objects
(arrays and multi-declarator lines counted separately). The count is informational. What matters is that most
of those objects are counters or settings, and only a small set carries thread-to-thread publication. This
section groups them by that role.

### 3.1 Release/acquire publication pairs

For each row, the writer fills the data and then does a release store; the reader does an acquire load before
reading the data. The release store is what makes the plain or relaxed writes above it visible.

| Published data | Writer and store | Reader and acquire load | Notes |
|---|---|---|---|
| `g_arrived[]` (raw input reports and their sums) | `mouse_proc`, after filling the slot: `g_arrived_count.store(report, release)` at 737 and 787 | `rec_flush` 579 and 591; `on_set_frame_camera` 3297; raw input hooks 4784, 4835, 4955; `aim_again` 8068; `over_draw` 9538; `warp_at_present` 11036, 11133, 11249; `track_latency` 13676; `on_present_inner` 13692 (all `g_arrived_count.load(acquire)`) | The counter is computed as `g_arrived_count.load(relaxed) + 1` and then stored release (lines 714/737 and 776/787), not with a CAS. This relies on `mouse_proc` being the only writer at a time. That is assumed from the message-loop setup, not enforced by a lock. If a second writer path is ever added, this must become a CAS or move under a lock |
| `g_mouse_reads[]` and its count | `count_mouse_once`: writes the slot under `g_mouse_reads_lock`, then `g_mouse_reads_count.store(count + 1, release)` at 405 | Unlocked readers in `warp_at_present`: acquire loads at 11093 and 11145. Locked readers (`mouse_read_at` 348, `count_mouse_once` 403) use relaxed loads inside the mutex | The mutex serialises writers and locked readers; the release/acquire pair covers the readers that do not take the mutex. Do not downgrade the store or the two 11093/11145 loads |
| `g_release_device` and the "release pending" state | `release_mark_pending` 10118-10125 sets `g_release_device` (if empty), then `g_release_pending.store(true, release)`. Cleared with `release_pending.store(false, release)` at 10137 and 14208 after the release has finished | Acquire loads in `over_thread_start` 9994, `finish_release_pending` 10132, `warp_at_present` 10895, `release_device_objects` 13988 | This is the teardown handshake: while true, no new device objects may be made and the device kept in `g_release_device` stays alive for the next retry. `over_draw` also checks it relaxed at 8670 as a quick refusal next to `g_over_stop`; that check is not the ordering point |
| `g_warp_report[64]` | Release stores: `watch_the_card` 8216 (next slot, selected report), submission path 12241, not-warped path in `on_present_inner` 13973 (clears slot 0) | Acquire load at 13696 (the lambda reading a slot's report) | The release/acquire pair orders the reader after the write of the slot that the report belongs to. The submission path also publishes through `g_sent_known` (below) |
| `g_completed_us[64]` | `watch_the_card` 8233: release store of the time the fence for that sent frame completed | Acquire load at 13697 | Same slot layout as `g_warp_report`; read by the same present-side consumer |

Adjacent but not a release/acquire pair:

- `g_sent_known` (default order, i.e. seq_cst) plus `g_sent_event`: the submission path writes the sent-slot
  rings (`g_sent_at_us`, `g_sent_simulated_us`, `g_sent_kind`, `g_sent_slot`, `g_sent_gate`,
  `g_warp_report`), increments `g_sent`, stores `g_sent_known = g_sent` (12259; also 13975 in the not-warped
  path), then calls `SetEvent(g_sent_event)`. `watch_the_card` waits on the event, checks `g_watch_stop`, then
  loads `g_sent_known` (8183) and reads the slot arrays with default-order loads. The event supplies the
  wait/wake ordering and the default seq_cst operations keep the slot reads defined. This is a handshake, not
  a release/acquire pair. If someone ever weakens these to relaxed, they must first make `g_sent_known` a
  release store and the watch-side load an acquire load.
- `g_game_took` is a monotonic marker of the newest report the game has taken: `took` (642-648) raises it with
  a `compare_exchange_weak` loop (default seq_cst), and readers use acquire loads (3092, 3278, 3297, 4118,
  4331, 4835, 11036) or relaxed loads (644, 4805). It does not publish data of its own; it is the "how far the
  game has read" index that pairs with `g_arrived_count`.
- `g_sent_*[64]` slot arrays and `g_over_sent` are themselves default-order atomics used as indexes for fence
  waits and watch slots. Their safety comes from the handshake above and from the fact that `watch_the_card`
  is stopped before the slots are cleared in release stage (c).

### 3.2 Stop flags, teardown flags and event handshakes

- `g_watch_stop` (declared 7922): default-order load/store. Set true before stopping `watch_the_card` in
  `release_device_objects` stage (a) (14016), cleared when the watcher has left (14099) and before creating it
  (10209). The watcher checks it at 8181 and 8189. The stop is also woken by `SetEvent(g_sent_event)` (14018).
- `g_over_stop` and `g_over_stop_event`: created and reset in `over_thread_start` (9992-10016); `over_thread_stop`
  (10018-10032) sets the flag, signals the event, waits up to the given time, and on success closes the thread
  handle, clears the handle and clears the flag. On timeout it leaves the flag, thread and handle in place for a
  later retry. Stores are default order; the quick refusal in `over_draw` reads it relaxed (8670). The event is a
  manual-reset event (`CreateEventW(nullptr, TRUE, FALSE, nullptr)`).
- `g_release_pending`: see the publication table; it is also the "do not start or make anything new" flag.
- `g_epoch` (declared 8379): incremented in `forget_picture` (10044) while `g_ngx_lock` is held. Pictures taken
  for the add-on's layer store an epoch (8578, 9774, 12268) and are discarded when it no longer matches
  (`over_draw` 9387, `over_thread` 9810). Readers use default-order atomic loads; the atomic is the safety net,
  not a lock. Do not treat the epoch as making the picture's other fields safe to read without the existing
  hand-over rules.
- `g_over_drain_said`, `g_release_said_stage`: "say once" latches checked with `exchange` (9223, 9977; 14010,
  14023, 14035). They only suppress duplicate log lines; they are not control flow for teardown.

### 3.3 Config, tuning and mode flags

These are atomic so that a writer on one thread (menu, config load, bootstrap, test file polling) and readers
on another see a whole value. They are read with relaxed loads or default order, and no release/acquire pair
is built on them in the code read. Changing one is not a synchronisation point.

- Warp enable and mode: `g_on`, `g_gave_up`, `g_move`, `g_input_delay_ms`, `g_taken`, `g_batch_owned`,
  `g_rec`, `g_pad_thread` (latch, see 3.5), `g_stick_on`, `g_gun_own`, `g_hold_hud`, `g_generic_on`,
  `g_generic_auto`, `g_generic_dir`, `g_ahead_share`, `g_ahead_editing`, `g_bare_wanted`, `g_bare_test`,
  `g_bare_nolay`, `g_bare_off`.
- Tuning and test switches: `g_generic_turn`, `g_generic_fov`, `g_hud_show`, `g_hud_threshold`, `g_hud_view`,
  `g_hud_pick`, `g_hud_save`, `g_fg_test`, `g_fg_mult`, `g_fg_most`, `g_fg_requested`, `g_fg_sizes[8]`,
  `g_spaced`, `g_dlssg_asked`, `g_swap_test`, `g_smear`, `g_gun_metres`, `g_freeze`, `g_black`, `g_black_auto`,
  `g_zoom_out`, `g_extra_fps`, `g_layer_test`, `g_layer_waitable`, `g_osd_hide`, `g_osd_big`, `g_menu_open`,
  `g_over_showing`, `g_over_test`, `g_over_screen_up`, `g_over_test_exit_hold`, `g_over_test_stop_ms`,
  `g_test_wait_fail`, `g_fallback_untrusted`, `g_gave_up`.
- Display/bootstrap values written by the add-on and read elsewhere: `g_fps_base`, `g_fps_game`,
  `g_fps_shown`, `g_osd_trusted`, `g_osd_game_ms`, `g_osd_warp_ms`, `g_back_width`, `g_back_height`,
  `g_hud_format`, `g_game_cover`.
- Identity and handles: `g_present_thread`, `g_camera_thread`, `g_game_window`, `g_game_mouse_window`,
  `g_over_window`, `g_game_mouse_flags`. See also 3.6 for raw pointer atomics.
- Status flags with a relaxed reader: `g_taken`, `g_batch_owned`, `g_raw_readers`, `g_raw_buffer_used`,
  `g_raw_batch_readers`, `g_raw_other_readers`, `g_presenting`, `g_hud_format`.

Some of these also feed logging or counters (for example `g_gave_up` gates the give-up message); that does not
make them publication points. In particular, `g_taken` has no acquire load at 11133 or elsewhere: the acquire
there belongs to `g_arrived_count` in the same expression.

### 3.4 Counters and statistics

These are atomic so concurrent increments and reads do not race. They do not order any other data and can use
relaxed or default operations. They must not be used as evidence that another field is safe to read.

- The large statistics blocks: `g_over` members (8405-8425: shown, warped, plain, same, busy, failed, taken,
  dropped, timed, lag/wait sums and maxima, slot statistics, and so on), `g_fg` (4542-4545: frame-generation
  first/again counts, gaps, warped counts, threads), `g_hud_seen`/`g_hud_missed`/`g_hud_drawn`,
  `g_ui_copied`/`g_ui_none`/`g_ui_unsure`/`g_ui_made_own`/`g_ui_made_worked`.
- Per-area counters and last values: `g_presents`, `g_depth_copies`, `g_layer_copies`, `g_bare_frames`,
  `g_bare_laid`, `g_bare_missed`, `g_hud_swapped[]`, `g_hud_pipes[]`, `g_hud_pipes_made[]`, `g_seq_count`,
  `g_cameras`, `g_sl1_cameras`, `g_sl1_evals`, `g_sl1_present_marked_us`, `g_sl_frame_us`, `g_last_sl_camera_us`,
  `g_smears`, `g_last_report_us`, `g_stick_us`, `g_stick_handed`, `g_stick_ahead`, `g_stick_warped`,
  `g_game_delay_us`, `g_able_us`, `g_reach_us`, `g_late_count`, `g_late_sum_us`, `g_gates_forced`,
  `g_lag_sum_us`, `g_lag_count`, `g_lag_most_us`, `g_behind_sum`, `g_game_frames`, `g_passed_on`, `g_kept_back`,
  `g_pad_game_reads`, `g_pad_own_reads`, `g_seen_count`, `g_bare_frames`, `g_ui_layer_now`, `g_scene_now`,
  `g_place_score`, `g_place_score_sl1`.
- Accumulated mouse totals: `g_mouse_x`, `g_mouse_y` (relaxed `fetch_add` in `count_mouse_once`), and the
  counted-report fields `g_counted_handle`, `g_counted_time`, `g_counted_dx`, `g_counted_dy` (written relaxed
  under the once-per-report convention; see 3.6).
- The `read`/reset counters `g_late_count`, `g_cameras`, `g_depth_copies`, `g_bare_frames`, etc. use `exchange`
  to take and clear a value; that is a read-modify-write for the count, not a publication of other data.

### 3.5 Once-only latches and small state machines

- `g_hud_rebuilt` (1869): 0 unknown, then CAS to 1 for blocked/refused or store 2 for rebuilt inside
  `hud_pipeline_wanted` (2353, 2359); read at 14420. It is under `g_hud_rebuild_lock` when changed.
- `g_said_game_depth`, `g_said_game_format` (1957): exchange, log-once guards for messages about depth handling.
- `g_shot` (699): `mouse_proc` stores 1 on the harness message (706); the present side takes it with
  `exchange(0)` (13487). One-shot request flag.
- `g_pad_thread` (493): `exchange(true)` in `rec_flush` (587) makes sure only one pad thread is created;
  cleared at 559 when the pad thread ends.
- `g_dlssg_asked`, `g_fg_sizes[]`, `g_fg_mult`, `g_fg_most`, `g_fg_requested`, `g_spaced`: frame-generation
  experiment bookkeeping; exchanges/default stores where a value is handed across threads, but no release/acquire
  publication of neighbouring data.
- `g_latency_reset` (5333): exchange, latency-window reset request.
- `g_shot`-style and logging latches local to functions: `ready` (1864, ready event wait), `g_sample_said`
  (4372), `first` (4543), `passed` (4612), `refused` (4626), `last` (4686), `count` (4726). Also the `Generated`
  and `Over` statistics members; see 3.4.
- `g_warp_report` / `g_completed_us` are covered as publication pairs in 3.1. `g_sent_known` is the seq_cst
  handshake value there.

### 3.6 Raw pointer and handle atomics

- `g_runtime` (`reshade::api::effect_runtime *`, 13376): stored/published with CAS in the overlay path; read by
  the draw paths. It is an atomic pointer, not an owning reference; lifetime follows ReShade's runtime.
- `g_reflex_sleep` (`ReflexSleep *`, 2809), `g_over_test_chain` (`IDXGISwapChain3 *`, 8633, test only),
  `g_game_window` / `g_game_mouse_window` / `g_over_window` (`HWND`, 634 and 8376),
  `g_game_mouse_flags` (`DWORD`, 635), `g_present_thread` / `g_camera_thread` (`DWORD`, 674 and 2946),
  `g_over_test_stop_ms` (`DWORD`, 8637).
- An atomic raw pointer does not keep the target alive and does not by itself make the target's fields safe.
  The audit did not trace the lifetime of every one of these (for example how `g_over_test_chain` is cleared
  relative to `on_destroy_device`, or who guarantees `g_reflex_sleep` is valid when read). Treat their lifetime
  rules as **uncertain** and do not add a new raw pointer atomic without a clear lifetime owner. The window
  handles are read early and often; they are stable for the process (the hidden message window) or for the
  swap-chain lifetime, but that is an assumption from usage, not a lock-backed guarantee.

### 3.7 Rules for atomics

- A release store only helps if the matching reader uses an acquire load. Do not downgrade the pairs in 3.1.
- A relaxed load of a published counter gives the number, not the data that the writer put before the release
  store. If you need the data, use the acquire load at the same point.
- If you add cross-thread publication, either put the whole multi-field object under an existing lock or add a
  named release/acquire pair and list the data it publishes here. Do not add a new handshake with default-order
  stores and then quietly change one side to relaxed.
- Counters and statistics are not flags. Do not read a counter to decide whether an object is alive.
- `compare_exchange` loops (for example `g_game_took` in `took`) are safe for multiple writers; the
  `load(relaxed); ...; store(release)` pattern for `g_arrived_count` is not. Do not copy that pattern into a
  path that can be entered from more than one thread.

## 4. Teardown and device-bound ownership

This section describes the current contracts; it does not claim that ownership is organised as cleanly as it
could be. The rules are what an extraction must preserve.

### 4.1 The contract in plain words

1. Device-bound objects are created in `own_objects`, `remake_own_objects`, `over_objects`, `pass_heaps`, the
   HUD rebuild paths, or lazily on the present/over threads, always on the device in `g_list_device` / `g_device`.
2. `release_device_objects(native)` (13985-14215) is the primary staged release path for the objects made by
   `own_objects`, `remake_own_objects`, `over_objects`, `pass_heaps` and the HUD rebuild paths on the device
   in `g_list_device` / `g_device`. It is not the only release site: `forget_picture()` lets go of the
   picture and the NVIDIA feature, and `on_destroy_device()` directly releases the NVIDIA device, the big
   readout and the game depth record (item 5 and the table in 4.4). `release_device_objects` runs stages (0)
   through (m) in a fixed order. Stages (0), (a) and (b) can fail; on failure the helper
   `release_mark_pending(native)` (10118-10125) records the unfinished release and the function returns false
   without releasing anything else. Once a stage past (b) is reached, the remaining stages are straight
   releases and the function finishes with `g_release_pending = false` and `g_release_device.Reset()`.
3. `finish_release_pending()` (10130-10141) retries a previously failed release. It is called at the entry of
   `own_objects` (10146), `remake_own_objects` (10224), `on_destroy_device` (14221), and from `warp_at_present`
   (10895) before making a new device object. While `g_release_pending` is true, no code may make a new
   device-bound object; `over_thread_start` (9994) and `over_objects` (8670) refuse, and `over_thread_stop` is
   called with a zero wait on retries so a thread that has already left is reaped without a new wait.
4. `forget_picture()` (10040-10099) is the wait-then-release step for everything tied to the picture and the
   NVIDIA feature. It takes `g_ngx_lock` for its whole body. It bumps the epoch, opens the gates, waits for
   the layer fence, the plain fence and the main sent fence (each up to 2000 ms in `fence_wait`/`wait_for`).
   If any wait fails it logs once and returns false **before releasing anything**. Only after all waits succeed
   does it clear `g_queue_of_taken` (under `g_taken_lock`), call `g_warp.releaseFeature()`, reset the picture
   textures and look state, call `hold_hud_forget()`, and reset the before-picture arrays.
5. `on_destroy_device(device)` (14218-14258) is the ReShade callback that orchestrates a device's end:
   `finish_release_pending()`; `release_device_objects(native)` (return on false); `forget_picture()` (return on
   false); `g_warp.releaseDevice()` under `g_ngx_lock`; clear `g_failures`/`g_gave_up`; clear the device-bound
   big readout resource if it belongs to this device; `hud_debug_clear()`; under `g_lock` clear `g_game_depth`,
   `g_barrier_next`, `g_barrier_notes`; reset `g_depth_copy`, `g_depth_copy_like`, `g_last_sl_camera_us`.
6. `on_destroy_swapchain` (14673-14679) calls `forget_picture()` when `g_fence != nullptr`, ignoring its result.
   A failed wait leaves the release pending for a later call. `on_init_swapchain` (14632-14663) is not a
   release of device objects: it updates window/size/format, calls `hud_debug_clear()`, and under `g_lock`
   retires the old game depth record.
7. `AddonUninit` (14835-14841) clears the base cap target (`g_cap.target`), calls `sl1_shutdown()` and
   unregisters the add-on. It does not itself call `release_device_objects` or `forget_picture`. This assumes
   ReShade has already sent the device-destroy callbacks; that ordering is supplied by ReShade and was not
   verified here.

### 4.2 `release_device_objects`: stages in order

Do not reorder these stages without proving the dependency the new order would create. The letters are in the
comments in the source.

Step 2 moved the straight-release stages (b2)-(l) into named helpers that `release_device_objects` calls in the
order of the table: `depth_forget` (b2, followed by `layer_forget`), `watcher_forget` (c),
`release_pass_objects` (d), `smear_forget` (f), `hold_forget` (g), `plain_forget` (h),
`bare_forget` (i), `hudlook_forget` (j) and `device_forget` (l). Stages (e) and (k) stay one line
at the call site, and stages (0), (a), (b) and the pending-release handling stay in `release_device_objects`
itself. Since Step 17 stage (a) asks the watcher to stop through `watcher_stop(3000)`; the join, the
close and the log/pending handling on failure stay as before (the failure line and `release_mark_pending`
are still in `release_device_objects`). Step 3 moved the picture-measured turn calibration out of `framewarp.cpp` into `src/calibration.cpp` and
`src/calibration.h`: the `CAL_*` constants, `CalSlot`/`CalPending`/`CalSnap`/`CalState`, `g_cal` and every `cal_*`
function. The calibration owns that state and reaches the card and the add-on through one binding
(`CalibrationHost`: list device, fence, auto switch, turn per count, clock and barrier helper), made in
`AddonInit` and in the camera test's `install_test_host`; its log line and saved setting still go through
`host.h`. Stage (k) still calls `cal_forget_all()` in the same place and order. Step 4 moved the gate's aim decision out
of `aim_next_camera` and `aim_again` into `src/gate_aim.h`: `gate_aim::next_aim` and `gate_aim::again_aim` take the
inputs and return the chosen camera, shift, turn, angles and outcome as pure arithmetic (no locks, logging or
add-on state). The two functions in `framewarp.cpp` remain as wrappers that gather the inputs, build the two
cameras' matrices and update the same counters and record. `aim_again` still tries the next camera first, still
takes `g_next_lock` to copy `g_next` before calling the pure decision when `own.place`, and still runs under
`g_late_lock`; the lock order is unchanged. The old bodies were compared with the wrappers over an input table
with no mismatch before they were removed, and `tests/gate_aim_tests.h` checks the pure decisions directly. Step 5 moved
the twelve shared compute passes out of `framewarp.cpp` into `src/passes.cpp` and `src/passes.h`: the shader sources
and their comments, the root signatures and pipelines (`g_*_signature` and `g_*_pipeline`), `g_passes_tried` and
`g_passes`, `one_pass` (now `pass_compile`) and `pass_objects` (build the twelve in order, then make the slot heaps).
`pass_forget` resets all twelve passes and both flags, and release stage (d) calls it in the same place. The module
reaches the add-on through `PassHost` (the card's `g_list_device` and the `pass_heaps` callback), bound in
`AddonInit` and in the camera test's `install_test_host`. `pass_heaps`, every dispatch function, the pass order,
the presentation paths, the shader text and the root-signature layouts are unchanged; the look's codes pass and
the HUD debug pass still live in `framewarp.cpp` and call `pass_compile` for the same recipe. The device lifecycle
test's WARP checks still build all twelve, remake the slot heaps without touching the passes, and see them cleared
on release. Step 6 finished that encapsulation: the twelve root signatures, pipelines and the build state now live
privately in `src/passes.cpp`, with one `PassBuildState` (Untried, NotReady or Ready) in place of `g_passes_tried`
and `g_passes`, so an inconsistent pair of flags cannot exist. `passes.h` exposes `PassId`, `pass_get` (a pair of
borrowed raw pointers, null again after `pass_forget`), `pass_build_state`, `pass_bind`, `pass_compile`,
`pass_objects` and `pass_forget`; `framewarp.cpp` and the HUD test read the passes through `pass_get`. The device
lifecycle test no longer reaches into the pass storage: it uses `pass_get`/`pass_build_state` and makes the real
`pass_objects` fail partway through at three points, using a test-only hook (`FRAMEWARP_TEST_HOOKS`, defined only on
the camera test's compile line and never in the add-on): before a pass is compiled, after its root signature is made
but before its pipeline, and (by binding a failing slot-heap callback) after all twelve are made. The `PassHost`
bindings in `AddonInit` and `install_test_host` now pass `std::addressof(g_list_device)`: `&g_list_device` selects
`ComPtr`'s own `operator&`, whose conversion to `ComPtr*` clears the pointer. Shader text, pass order, dispatch,
`pass_heaps` and release stage (d) are unchanged. Step 7 removed the parked green-tint HUD experiment: the
`HUD_EXPERIMENT_PARKED` switch and everything that existed only for it in `framewarp.cpp` (the candidate records
and tuning atomics, `hud_debug_wanted`/`hud_debug_note_state`/`hud_debug_clear`/`hud_debug_targets`, the
`HUD_DEBUG_SOURCE` shader, its device objects, `hud_objects`, `hud_save_bmp`, `hud_debug_present`, its call before
`warp_at_present`, its four config reads in `AddonInit`, and its globals in the lifecycle test's release checks).
The shared infrastructure it sat beside is kept: `game_depth_barrier` and `game_depth_targets` (depth tracking for
the generic fallback) and their registrations, and the separate `framewarp-hud.on` diagnostic (`g_hud_pipelines`,
`g_hud_lists`, `hudlook_*` and its event registrations). Release stage (j) remains in the same position and now
calls `release_hud_look()`, which clears `g_hud_pipelines` under `g_hudlook_lock`; the lifecycle test fills that
map before the release and checks it is empty afterwards. The release log line names `HUD look` in place of
`HUD debug`. The twelve passes, their recipes, dispatch, shader text, root-signature layouts, `pass_compile` (now
used only by the look's codes pass) and the release stage order are unchanged. The line numbers in the tables are
still the snapshot at `e5a1b24`.

Step 8 began the D3D12 resource-group extraction with the BGRA back bridge, the smallest group that owns its
resources outright. Its shader sources, comments, root signatures, pipelines, view heaps, render-target heap,
`BackBridge` storage, build state (`tried`/`ready`), once-only build (`back_objects`) and the two helpers that
use them (`back_to_colour`, the static `colour_to_back` and `put_on_back`) moved from `framewarp.cpp` into
`src/back_bridge.cpp` and `src/back_bridge.h`. The shader text and root-signature layouts are copied verbatim.
`back_bridge.h` exposes `BackBridgeState`, `BackBridgeObjects`, `back_get` (borrowed raw pointers), `back_build_state`,
`back_objects`, `back_forget` and `back_bind`; `BackBridgeHost` carries only the card's device, so the module
reaches the rest of the add-on through a binding made in `AddonInit` and `install_test_host` with
`std::addressof(g_list_device)`. Release stage (e) stays in the same place and now calls `back_forget()`, which
resets the group's storage and build state as `g_back_bridge = BackBridge{}` did before. `bgra_format`,
`picture_format` and the present paths stay in `framewarp.cpp`. The lifecycle test no longer writes the bridge's
internals: it builds the real bridge on the WARP device, checks the borrowed object snapshot and `Ready`, and after
release checks the snapshot is empty and the state is `Untried`. The BGRA bridge test reads its view through
`back_get()` and releases with `back_forget()`. `src/back_bridge.cpp` is on all four compile lines (the two add-on
builds and the two camera-test builds).

Step 9 extracted the edge smear, the next group that owns its resources outright. Its shader source and comment, root
signature, pipeline, picture (`g_smeared`), picture record (`g_smeared_like`), build state (`g_smear_tried`), the
build and picture remake (`smear_objects`), the release and the dispatch (`smear_edge`) moved from `framewarp.cpp`
into `src/smear.cpp` and `src/smear.h`. The shader text, root-signature layout, dispatch body and release body are
unchanged. `smear.h` exposes `SmearBuildState`, `SmearObjects`, `smear_get` (borrowed raw pointers),
`smear_build_state`, `smear_objects`, `smear_forget`, `smear_edge` and `smear_bind`; `SmearHost` carries the
card's device, the texture maker (`texture`) and the retired-picture callback (`retire_texture`, which takes
`g_lock` and puts the old picture on `g_retired` as the inline code did). `smear_edge` takes the slot heap and the
camera buffer as raw arguments instead of `Own &`. The `Edge blur` strength (`g_smear`) and the counter
(`g_smears`) stay in `framewarp.cpp`; the present path calls `smear_edge` and reads the written picture through
`smear_get().picture` for its barriers and `put_on_back` in the same order. Release stage (f) stays in the same place
and now calls `smear_forget()`. The lifecycle test builds the real smear on the WARP device, checks the borrowed
snapshot and `Ready`, and after release checks every borrowed pointer is null and the state is `Untried`.
`src/smear.cpp` is on all four compile lines (the two add-on builds and the two camera-test builds).

Step 10 extracted the HUD-holding fallback (the pass that marks the pixels that stayed while the view turned, so
the shader warp can keep the game's HUD still on games without Streamline). Its explanation, shader source, root
signature, pipeline, the frame-before picture, the mark's three masks and their record, the mark timers and slot,
the build and picture remake (`hold_objects`), the picture reset, the full release and the per-frame mark
(`hold_hud_frame`) moved from `framewarp.cpp` into `src/hold.cpp` and `src/hold.h`. The shader text,
root-signature layout, pass build, mask arithmetic and copy order are unchanged. `hold.h` exposes
`HoldHudObjects`, `hold_hud_get` (borrowed raw pointers for the signature, pipeline, frame-before picture, the
three masks, the current slot and its mark time), `HoldBuildState`, `hold_hud_build_state`, `hold_objects`,
`hold_hud_forget`, `hold_forget`, `hold_hud_frame` and `hold_bind`; `HoldHost` carries the card's device,
the texture maker (`texture`) and the retired-picture callback (`retire_texture`). The old inline retire put the
four old pictures on `g_retired` under one `g_lock` hold; the module calls `retire_texture` for each old picture,
which takes the same lock for each and inserts the same entry. `hold_hud_frame` now takes the slot heap and the
frame itself (`g_colour`) as raw arguments instead of `Own &`. The `HoldHudAuto` setting (`g_hold_hud`), the
parked switch (`HOLD_HUD_TEST_PARKED`) and the call-site conditions stay in `framewarp.cpp`. `forget_picture`
still calls `hold_hud_forget()` in step 9 of its order, letting go of the pictures and keeping the pass. Release
stage (g) stays in the same place and now calls `hold_forget()`, which does what `release_hold_fallback` did
(pictures, build flags, signature, pipeline). The lifecycle test builds the real hold on the WARP device, checks the
borrowed snapshot and `Ready`, and after release checks every borrowed pointer is null, the slot and mark time are
back to their starting values and the state is `Untried`; `tests/hold.h` reads the slot and the masks through
`hold_hud_get()` and releases with `hold_forget()`. `src/hold.cpp` is on all four compile lines (the two add-on
builds and the two camera-test builds).

Step 11 extracted the plain layer (the list, four slots and fence by which a frame of the game's that was not
warped, such as the mouse still or a menu, is copied into the picture as it is and handed to the add-on's own
layer). The list and its native wrapper, the thread-local flag that catches the list ReShade makes, the four
allocators and view heaps, the sent marks, the fence, the counters and the wait message's once flag, the lazy
build, the slot wait, the copy and submit and the release moved from `framewarp.cpp` into `src/plain_layer.cpp`
and `src/plain_layer.h`. The list build, slot wait, copy (the BGRA bridge path or the plain copy), submit and
signal are unchanged; `take_plain` now takes the card's queue and the back buffer directly (the ReShade API
check moved to the call site in `on_present_inner`). `plain_layer.h` exposes `PlainHost` (the device, the output
picture, the picture, the wait event, the picture record `g_picture_like`, the texture maker, `turn_pictures`
and the hand-over), `plain_bind`, `PlainObjects`, `plain_get` (borrowed raw pointers), `PlainBuildState`,
`plain_build_state`, `plain_objects`, `plain_forget`, `plain_made_command_list` (called by
`on_init_command_list`) and `take_plain`. The hand-over builds the `Taken` record in `plain_taken` in
`framewarp.cpp`, which fills the same fields and pushes the same entry under `g_taken_lock` as the old tail of
`take_plain` did. `forget_picture` reads the plain fence and sent count through `plain_get()` once and uses
that snapshot for the wait and for the failure log line; the wait still uses `framewarp.cpp`'s `fence_wait`
and so still sees the test hook. `PlainBuildState` is derived from the objects: `Ready` once the list is
made, `NotReady` when the fence was made but the list was not (the old code did not try again then either),
`Untried` before anything is made. `take_plain` keeps the checks of the add-on's own state through the bound
host pointers. Release stage (h) stays in the same place and now calls `plain_forget()`, which does what
`release_plain_layer` did. The lifecycle test builds the real plain layer on WARP, checks the borrowed snapshot
and `Ready`, and after release checks every borrowed pointer is null, the counters are zero and the state is
`Untried`; the tests no longer touch the plain layer's storage. `src/plain_layer.cpp` is on all four compile
lines (the two add-on builds and the two camera-test builds).

Step 12 extracted the bare-HUD experiment (framewarp-hudlast: the game shows its frames without the HUD and the
HUD is laid on last, over the warped picture, through the last pass). The list and its native wrapper, the
thread-local flag that catches the list ReShade makes, the eight allocators and view heaps, the sent marks, the
fence, the wait event, the two pictures the pass works in and their size-and-format record, the once-only-failed
flag, the wanted flag, the counters and the tag of the HUD's copies at the last frame shown bare moved from
`framewarp.cpp` into `src/bare_hud.cpp` and `src/bare_hud.h`. The build (`bare_objects`), the wait event
and slot setup, the copy in, the call of `three_into_one` with `pass_get(PassId::Last)`, the copy back, the
submit and signal are unchanged. `bare_hud.h` exposes `BareHost` (the device, the texture maker, the
retired-picture callback, `own_objects` and `three_into_one`), `bare_bind`, `BareHudObjects`, `bare_get`
(borrowed raw pointers), `bare_wanted`, `bare_set_wanted`, `bare_shown_tag`, `bare_note_shown`,
`bare_note_missed`, `bare_take_counts`, `bare_objects`, `bare_draw`, `bare_made_command_list` (called by
`on_init_command_list`) and `bare_forget`. The old pictures are retired one at a time (`in` then `out`) through
the host's `retire_texture` instead of under one `g_lock` hold: the same entries in the same order, with one lock
hold each. `hud_last` keeps the HUD-last decision, its settings (`g_bare_test`, `g_bare_nolay`, `g_bare_off`),
`bare_picture`, `hud_format`, the `fits` check and its log lines; it asks the module through
`bare_set_wanted`/`bare_wanted`, draws through `bare_draw` and takes the counters through `bare_take_counts`.
`ui_show_bare` notes a frame shown bare with `bare_note_shown(g_ui.tagged)` and the present path reads
`bare_wanted()` and `bare_shown_tag()`. Release stage (i) stays in the same place and now calls `bare_forget()`,
which does what `release_bare_hud` did. The lifecycle test builds the real bare HUD on WARP for the test colour's
size and format, checks the borrowed snapshot, and after release checks every borrowed pointer is null, the
counters and marks are zero, the two pictures are gone and the wanted flag is clear; the tests no longer touch the
bare HUD's storage. `src/bare_hud.cpp` is on all four compile lines (the two add-on builds and the two
camera-test builds).

Step 13 extracted the HUD-look diagnostic (framewarp-hud.on: for 240 presents every draw into a screen-sized picture,
with the pipeline it uses and how that blends, and whether it comes after the game handed over the frame without its
HUD on the same list, and every copy from or to such a picture). The pipeline map (`HudPipeline`, now
`HudLookPipeline` in the header), each list's state, the draws and copies collected, the look's state, its wanted
flag, present count, size and counters, the thread-local handed-over flag and all ten ReShade handlers moved from
`framewarp.cpp` into `src/hud_look.cpp` and `src/hud_look.h`. The handlers' bodies and the report are unchanged; the
pipeline handler's insertion is the new `hudlook_record_pipeline`, and the bind handler is renamed
`hudlook_pipeline_bound` so the host binding can keep the `hudlook_bind` name. `hud_look.h` exposes `HudLookHost`
(the callback that removes the trigger file), `hudlook_bind`, `HudLookPipeline`, `hudlook_enable` (sets the wanted
flag and registers the handlers in the old order), `hudlook_present` (the old start and 240-present finish, called
from `on_present` with `g_said_hud && g_stats.warped > 20`), `hudlook_tagged`, `hudlook_record_pipeline`,
`hudlook_pipeline_count` and `hudlook_forget`. `AddonInit` still checks the file, calls `hudlook_enable()` and logs
the same line; `hudlook_write` removes the trigger file through the host's `hudlook_trigger_done` (in
`framewarp.cpp`: `DeleteFileW(beside(L"framewarp-hud.on").c_str())`). Release stage (j) stays in the same place and
now calls `hudlook_forget()`, which does what `release_hud_look` did (clears the pipeline map only; the lists and
draws go at the next look's start). The lifecycle test records two pipelines through `hudlook_record_pipeline`,
checks the count and, after release, checks the map is empty through `hudlook_pipeline_count`; it no longer touches
the diagnostic's storage. `src/hud_look.cpp` is on all four compile lines (the two add-on builds and the two
camera-test builds).

Step 14 extracted the game's depth copies (release stage (b2)). The tagged resource (`DepthTag`) and its state and size,
the three copied textures and their size-and-format record, the copy counter, the format families
(`depth_copy_format`) and the copying (`depth_copy`, formerly `copy_depth`) moved from `framewarp.cpp` into
`src/depth_copies.cpp` and `src/depth_copies.h`. The copying and the record are unchanged; the host supplies the lock
(`&g_lock`), the device (`&g_device`), the texture maker, the retired-picture callback (the old direct retired-list
push under the lock now goes through `retire_texture`; the critical section is recursive), the retired list's clear and
the two frame markers (`frame_note_depth` and `frames_forget_depth` in `framewarp.cpp`, which replace the old direct
`frame_for` writes and all-frame loop). `depth_copies.h` exposes `DepthHost`, `depth_bind`, `DepthTag`, `DepthCopies`,
`depth_get`, `depth_set_tag`, `depth_copy`, `depth_copy_format`, `depth_copies_taken` and `depth_forget`. The
handlers set the tag through `depth_set_tag`; `sl1_evaluate` reads it through `depth_get`; the report takes the
counter through `depth_copies_taken`; the present path takes the frame's texture through `depth_get`. Release stage
(b2) stays in the same place and now calls `depth_forget()`, which does what `release_depth_copies` did under the same
lock (the three copies, their record, the tag, the retired list and every frame's depth marker). `AddonInit` and the
camera test's `install_test_host` bind `DepthHost`. The lifecycle test makes the three ring copies the real way
through `depth_copy` on a list of device 1, stages the tagged depth and a retired picture, checks the record, the ring
and the frame markers before and after release through `depth_get`, and no longer touches the module's storage; the
Streamline 1.x HUD test sets the tag and resets through the module's calls. `src/depth_copies.cpp` is on all four
compile lines (the two add-on builds and the two camera-test builds).

Step 15 extracted the layer's own device objects (the second half of release stage (b2)). The queue, the fence and
its sent mark, the list (and the thread-local flag that catches it as ReShade makes it), the list the card's queue
takes (`inside`), the allocator, the upload buffer record (`Own`), the open flag, the tried flag and the test's
build count moved from `framewarp.cpp` into `src/layer_objects.cpp` and `src/layer_objects.h`. The layer's thread,
window, swap chain and pictures stay in `framewarp.cpp`. The upload buffer's creation and let-go (a new `Own`, its
upload buffer, map and extra flag, and the test's debug name) are host helpers (`layer_make_own`, `layer_let_own`
in `framewarp.cpp`) because `Own` stays in `framewarp.cpp`; the host also hands over the device the list is made on,
the card's device, the release-pending, stop and test flags and `fence_wait` (so the test's forced wait failure
still applies). `layer_objects.h` exposes `LayerHost`, `layer_bind`, `LayerObjects`, `layer_get`, `layer_objects`,
`layer_reset_list` and `layer_close_list` (the open flag never leaves the module), `layer_submit` (execute, signal
the next sent value and keep it), `layer_drain` (the old `over_queue_drained`), `layer_made_command_list` (called
in `on_init_command_list` before the plain and bare hooks), `layer_made_count` (the test's build count, read by
`screen_make`) and `layer_forget`. Release stage (b2) stays in the same place and now calls `layer_forget()` after
`depth_forget()`. `AddonInit` and the camera test's `install_test_host` bind `LayerHost`. The lifecycle test checks
the layer's objects and the clean state through `layer_get` instead of the globals; the checks are unchanged.
`src/layer_objects.cpp` is on all four compile lines (the two add-on builds and the two camera-test builds).

Step 16 extracted the device record. The card's own device, the game's device (ReShade's wrapper of the card's,
and Streamline's of that) and the device the add-on's own list and the modules' objects are made on moved from
`framewarp.cpp` into `src/device_record.cpp` and `src/device_record.h`. The storage is private;
`device_record.h` exposes `DeviceHost` (the lock, `g_lock`), `device_bind`, `DeviceRecord` (the three borrowed
raw pointers), `device_get`, `device_card`, `device_game`, `device_list`, the slots (`device_card_slot`,
`device_game_slot`, `device_list_slot`) and `device_card_set` for the modules and the offline tests,
`device_game_from_list` (capture from the list the game evaluates DLSS on, under the lock; the callers still
hold `g_lock`, which is recursive), `device_game_from_queue` (the present's queue: the queue's call outside the
lock, the record filled under the lock and only if still unknown), `device_list_take` (the add-on's list device
takes the game's device, under the lock), `device_known` (a destroyed device is one of the three and not null;
it replaces the comparison in the unknown-device check) and `device_forget` (release stage (l), the old
`release_device_record`). The pending-release state (`g_release_pending`, `g_release_device`,
`g_release_said_stage`) and the release stage order stay in `framewarp.cpp`. `AddonInit` and the camera test's
`install_test_host` bind `DeviceHost` first and hand the other modules `device_list_slot()` and
`device_card_slot()` instead of `std::addressof(g_list_device)` and `&g_device`. The offline tests make and
reset the three through the slots, `device_card_set` and the getters; the checks are unchanged.
`src/device_record.cpp` is on all four compile lines (the two add-on builds and the two camera-test builds).

Step 17 extracted the core watcher/list/fence group, the last and largest group, after all the others. The warp's
four slots (`Own`: allocators, upload buffers, view heaps, sent marks and the aim records), the command list (and the
thread-local flag that catches it as ReShade makes it), the list the card's queue takes (`g_list_inside`), the fence
the queue signals, the gate fence the card waits on, the card watcher thread (`watch_the_card`), the wait and stop
events, the gate times and the 64-entry timing rings, and the late and forced-gate counters moved from
`framewarp.cpp` into `src/watcher_state.cpp` and `src/watcher_state.h` (the lag, reach, delay and on-screen
counters stay in `framewarp.cpp`; the watcher updates them through the binding). The shared `Vec3`/`vec`/`dot`/`Axes` moved
to `src/axes.h` so `Own` and `camera_profiles.h` can use them; `Own` itself is declared in `watcher_state.h`. The
storage is private; `watcher_state.h` exposes `WatcherHost`, `watcher_bind`, `Own`, `WatcherObjects`, `watcher_get`,
`WatcherRings`, `watcher_rings`, `WatcherCounters`, `watcher_take_counters`, `watcher_own`, `watcher_list`,
`watcher_fence`, `watcher_sent`, `watcher_done`, `watcher_fence_slot`, `watcher_done_slot`,
`watcher_made_command_list`, `watcher_objects`, `watcher_remake`, `watcher_reset_slot`, `watcher_close_list`,
`WatcherRun`, `watcher_run_gate`, `watcher_signal_present`, `watcher_notice`, `watcher_wait`, `watcher_wait_all`,
`watcher_finished`, `watcher_card_done`, `watcher_behind`, `watcher_open_all_gates`, `watcher_open_stale_gates`,
`watcher_warp_report`, `watcher_completed_us`, `watcher_stop` and `watcher_forget`. `WatcherHost` carries the late
lock, clock, card and list devices, card wait, gate aim-again helper, pending-release finish, `forget_picture`, pass
heaps, layer-thread start, device-list take and the watcher-updated counters; `AddonInit` and the camera test's
`install_test_host` bind it. Release stage (a) calls `watcher_stop(3000)` (the timeout log and pending-release
handling stay in `release_device_objects`); stage (c) calls `watcher_forget()`, which does what
`release_watcher_state` did. The gate comment moved with the gate; `g_late_lock` and `g_warps` stay in
`framewarp.cpp`. The untouched behaviour: `forget_picture` still opens all gates first and then waits on the layer,
the plain layer and all watcher signals; `on_init_command_list` still records the list the same way;
`warp_at_present`, `on_present_inner`, the present tail, `on_destroy_swapchain`, the marker experiments and
`warp_at_present`'s control flow are unchanged in order. The lifecycle test now checks the watcher through
`watcher_get`, `watcher_own`, `watcher_rings` and the same borrowed slots (including the open flag, the rings and
the unknown-device no-touch check); the camera-test setup binds `WatcherHost` and uses `watcher_fence_slot()`,
`watcher_done_slot()` and `watcher_objects` where it used the globals. `src/watcher_state.cpp` is on all four
compile lines (the two add-on builds and the two camera-test builds).

| Stage | Line | What happens | On failure |
|---|---|---|---|
| (0) | 13999 | Stop `over_thread` with `over_thread_stop(retry ? 0 : stop_ms)` (`OVER_STOP_MS`, or the test override `g_over_test_stop_ms` when `g_over_test`) | Log once, `release_mark_pending(native)`, return false |
| (a) | 14015 | Stop `watch_the_card`: set `g_watch_stop`, signal `g_sent_event`, wait up to 3000 ms, close `g_watch_thread` and clear it | Log once, `release_mark_pending(native)`, return false |
| (b) | 14031 | `forget_picture()`: waits for the card and releases the picture and the NVIDIA feature | Log once, `release_mark_pending(native)`, return false |
| (b2) | 14040 | Under `g_lock`: reset `g_depth[]`, clear `g_depth_like` and `g_depth_tag`, clear `g_retired`, set `frame.depth = -1` for all `g_frames`. Then `over_forget_objects()` (8641-8657): close/reset the layer list and allocator and its upload buffer/own slot, reset `g_over_queue`, `g_over_fence`, `g_over_sent = 0`, `g_over_tried = false` | None (straight release) |
| (c) | 14056 | Under `g_late_lock`: reset `g_list`, `g_list_inside`, each `g_own[4]` (views, upload buffer/map, allocator, sent marker); reset `g_fence`, `g_gate`; close and clear `g_done` and `g_sent_event`; clear the 64-entry sent rings (`g_sent_at_us`, `g_sent_simulated_us`, `g_sent_gate`, `g_sent_kind`, `g_sent_slot`, `g_completed_us`, `g_warp_report`); set `g_sent = 0`, `g_sent_known = 0`, `g_gates = 0`, `g_watch_stop = false` | None |
| (d) | 14100 | Reset the twelve pass signature/pipeline pairs: cover, mask, apart, unhud, stretch, gate, gate_cover, full_scene, layer_full_scene, swap, pq_scene, last. Set `g_passes_tried = g_passes = false` | None |
| (e) | 14126 | Reset the back-bridge object (`g_back_bridge = BackBridge{}`) | None |
| (f) | 14128 | Reset the edge smear pass: signature, pipeline, `g_smeared`, `g_smeared_like`, `g_smear_tried` | None |
| (g) | 14134 | `hold_hud_forget()`, clear `g_hold_tried` / `g_hold_ok`, reset the hold signature and pipeline | None |
| (h) | 14139 | Reset the plain layer list/fence: `g_plain_list`, `g_plain_inside`, four allocators/views and their sent marks, `g_plain_fence`, `g_plain_sent = g_plains = 0` | None |
| (i) | 14150 | Reset the bare-HUD experiment: list, eight allocators/views and sent marks, `g_bare_fence`, close `g_bare_done`, reset `g_bare_in`/`g_bare_out`, `g_bare_like`, counters, `g_bare_failed` | None |
| (j) | 14170 | Reset the HUD debug experiment: list, four allocators/views and sent marks, `g_hud_fence`, close `g_hud_done`, reset `g_hud_in`/`g_hud_cand_copy`/`g_hud_out`, `g_hud_like`, flags, signature/pipeline; clear `g_hud_pipelines` under `g_hudlook_lock` | None |
| (k) | 14196 | `cal_forget_all()` (the picture-measured turn calibration) | None |
| (l) | 14198 | Release the device record if it is this device: `g_list_device`, `g_game_device`, `g_device` | None |
| (m) | 14205 | One log line; `g_release_said_stage = 0`; `g_release_pending.store(false, release)`; `g_release_device.Reset()`; return true | None |

The early gate at 13988-13996 deserves its own note: if a release is already pending for a **different**
device, `release_device_objects` logs and returns false without touching this device. It will be retried later
through `finish_release_pending`. If the device is unknown (not in `g_list_device`, `g_game_device`, `g_device`
or `g_release_device`), it logs and returns false without doing anything.

### 4.3 `forget_picture` order

Verified order at this commit:

1. Guard `g_ngx_lock` for the full call.
2. `g_epoch++` (invalidates pictures handed to the layer).
3. `open_gate(g_gates)` (lets the game's work waiting at the gate proceed so the waits can finish).
4. Wait for `g_over_fence` / `g_over_sent` (2000 ms), `g_plain_fence` / `g_plain_sent` (2000 ms), and
   `wait_for(g_sent)` (2000 ms).
5. If any wait fails: log once via `g_said_forget_wait` and return false with nothing released. Once a later
   call succeeds the latch is cleared.
6. Under `g_taken_lock`: clear `g_queue_of_taken`.
7. `g_warp.releaseFeature()`.
8. Reset `g_colour`, `g_output`, `g_cover`, `g_fg_apart`, `g_fg_cover`, `g_fg_layer`, `g_fg_scene`, the
   `g_fg_like` and `g_fg_apart_of` markers, `g_frozen`, `g_depth_copy`, `g_depth_copy_like`, `g_codes`,
   `g_look`, `g_look_like`, `g_codes_filled`.
9. `hold_hud_forget()`.
10. Reset `g_colour_before[2]`, `g_cover_before[2]`, `g_cover_gate_before[2]`, `g_scene_full_before[2]`,
    `g_cover_gate`, `g_scene_full`, `g_cover_gate_like`, `g_full_like`, `g_picture_like`. Return true.

The waits must stay before step 6, and no release may be moved above step 5. The call is made from
`release_device_objects` stage (b), `on_destroy_device` after stage release, `on_destroy_swapchain`, and
`remake_own_objects` (10226); all rely on the "false means nothing released" property.

### 4.4 Who creates and who releases each device-bound group

| Group | Made in | Let go in | Notes |
|---|---|---|---|
| `g_fence`, `g_gate`, `g_done`, `g_list` (+ `g_list_inside`), `g_own[4]` (views, upload buffer + map, allocator, sent marker), `g_sent_event`, watcher thread | `own_objects` (10143-10220) | Watcher: stage (a). List/slots/fences/events/rings: stage (c). `remake_own_objects` (10222-10244) lets go only of the list and the `g_own` slots under `g_late_lock`, then calls `own_objects` and `pass_heaps`; fences, events and the watcher stay | `own_objects` begins with `finish_release_pending()`. `g_list` is created on `g_own[0].allocator`, closed immediately, and is at rest closed when stage (c) runs |
| Layer queue, layer fence, layer list, layer allocator, layer upload buffer (`g_extra_list`, `g_extra_allocator`, `g_extra_own`, `g_over_queue`, `g_over_fence`) | `over_objects` (8660 onward) | `over_forget_objects()` (8641-8657), called in stage (b2) | The layer thread was stopped in stage (0), so its objects are safe to release here |
| `g_warp` (NVIDIA runtime feature and device) | `g_warp.init` lazily (under `g_ngx_lock`, 11452) and `g_warp.evaluate` (under `g_ngx_lock`, 12122) | Feature: `forget_picture()` step 7. Device: `on_destroy_device` under `g_ngx_lock` (14234-14237) | `forget_picture` waits for the card before `releaseFeature`; `releaseDevice` happens only after both `release_device_objects` and `forget_picture` succeed |
| Picture and warp textures/state (`g_colour`, `g_output`, `g_cover`, `g_fg_*`, `g_depth_copy`, `g_codes`, `g_look`, before-picture arrays, `g_cover_gate`, `g_scene_full`, markers) | Present and HUD paths under `g_lock` / `g_late_lock`, and `forget_picture`'s own reset | `forget_picture()` steps 8-10; `g_depth_copy` also reset in `on_destroy_device` | `g_epoch` guards the layer's taken pictures. Stage (b2) separately clears the per-frame depth copies kept in `g_frames`, `g_depth`, `g_retired` because those are kept by size/format |
| Game depth record (`g_game_depth`, `g_barrier_next`, `g_barrier_notes`) | Present / game-depth path under `g_lock` | `on_destroy_device` under `g_lock` (14250-14254); `on_init_swapchain` under `g_lock` (14647-14653) | Not released through `release_device_objects`; it is a plain record with ComPtr members |
| Twelve pass pipeline/signature pairs | Lazily in the pass-building paths (`pass_heaps` and friends) | Stage (d) | Listed in the stage table. If a pass is added, add it to stage (d) and to this table; do not rely on a ComPtr destructor at process exit |
| Back bridge (`g_back_bridge`) | Present / bridge path | Stage (e) | Plain struct of ComPtrs |
| Smear pass | Smear path | Stage (f) | |
| HUD hold fallback (`hold_hud_forget`, `g_hold_tried`, `g_hold_ok`, hold signature/pipeline) | HUD hold path | Stage (g) and inside `forget_picture` step 9 | `hold_hud_forget` is called from both places |
| Plain layer list/fence (`g_plain_list`, `g_plain_inside`, `g_plain_allocator[4]`, `g_plain_views[4]`, `g_plain_sent_of[4]`, `g_plain_fence`, counters) | Plain hand-over path | Stage (h) | |
| Bare-HUD experiment (`g_bare_list`, `g_bare_allocator[8]`, `g_bare_views[8]`, `g_bare_sent_of[8]`, `g_bare_fence`, `g_bare_done`, `g_bare_in`, `g_bare_out`, `g_bare_like`, flags) | Bare-HUD experiment path | Stage (i) | |
| HUD debug experiment (`g_hud_list`, `g_hud_allocator[4]`, `g_hud_views[4]`, `g_hud_sent_of[4]`, `g_hud_fence`, `g_hud_done`, `g_hud_in`, `g_hud_cand_copy`, `g_hud_out`, `g_hud_like`, flags, signature/pipeline, `g_hud_pipelines` map) | HUD debug path | Stage (j); `g_hud_pipelines` cleared under `g_hudlook_lock` | `hud_debug_clear()` is called separately in `on_destroy_device` and `on_init_swapchain`; it clears the debug record, not this experiment's pipeline objects |
| Calibration (`cal_*`, `g_cal`, in `src/calibration.cpp`) | Picture-measured turn code | Stage (k) via `cal_forget_all()` | Bound to the add-on's device, fence, auto switch, turn value, clock and barrier helper in `AddonInit` (and in `install_test_host` for the camera test) |
| Device records (`g_list_device`, `g_game_device`, `g_device`) | During init / first sight of the device | Stage (l), only if they equal this device | `g_release_device` is reset in stage (m) |
| Big readout (`g_big_device`, `g_big_texture`, `g_big_view`) | `draw_big` (lazily, 14265 onward) | `on_destroy_device` if `device == g_big_device` (14242-14246) | Not part of `release_device_objects`; cleared after the release succeeds. The GDI atlas behind it (`g_big`, built by `big_ready` via `g_big_once`) is process-lifetime and not device-bound |

Process-lifetime or not-per-device state:

- `mouse_thread` and its hidden window (started once at `AddonInit` 14831) are not stopped by
  `release_device_objects` or `on_destroy_device`. `AddonUninit` does not stop them either in the code read.
- The base FPS cap's atomics live in `g_cap` (see `src/base_cap.h`); `AddonInit`/`AddonUninit` set
  `g_cap.target`, and `on_present_inner` uses `g_cap.pace` in the no-marker game path (13953 onward). The cap is
  not a device-bound object.
- `g_hud_pipelines` is cleared in stage (j) under `g_hudlook_lock`; its other readers take the same lock.

### 4.5 Rules for changing teardown

- Do not reorder stages (0)-(m) without showing why every earlier stage is not a precondition for the later
  one. The load-bearing order is: stop threads (0, a); wait for the card and release the picture (b); release
  depth copies and the layer's own objects (b2); release the watcher-read rings and late-warp objects under
  `g_late_lock` (c); release the remaining device objects (d)-(l); only then clear the pending flag (m).
- A new device-bound object must have exactly one release site in `release_device_objects` (or in
  `forget_picture` if it belongs to the picture, or in `on_destroy_device` if it is device-record-only) before
  stage (m). Add it to the table above.
- Any creator that can run while a release is pending must either call `finish_release_pending()` first or
  check `g_release_pending` and refuse, as `over_objects` does at 8670.
- Do not move a `Reset()`, `releaseFeature()`, `releaseDevice()` or `CloseHandle()` above the wait that proves
  the card or thread is done with it.
- Keep the three waits in `forget_picture` ahead of every release. A failed wait must release nothing and leave
  the retry path working.
- Stage (0) and stage (a) must leave the thread handles and flags in their pending shape on timeout, so that a
  later call can reap them. Do not clear `g_over_stop` or `g_watch_stop` on failure.
- `g_hud_pipelines` must be cleared under `g_hudlook_lock`. `g_own` and the sent rings must be cleared under
  `g_late_lock` in stage (c), after the watcher has left and the gate is closed.
- The twelve-pass list, the plain/bare/HUD experiment lists and the back bridge are device-bound GPU objects even
  though they are declared as global `ComPtr`s. Process exit is not their release point.

### 4.6 Uncertain in teardown

- ReShade's ordering of `on_destroy_device`, `on_destroy_swapchain` and `AddonUninit` is assumed, not verified
  here. `AddonUninit` does not perform device release itself.
- The release retry path can be entered from a present (`warp_at_present` 10895) as well as from device
  callbacks. The code is written for that, but no concurrency test of simultaneous retries was part of this
  audit. `g_release_device` is a `ComPtr` written without a lock in `release_mark_pending` and reset in stage
  (m); the code relies on stage (0)-(b) failure gating and the pending flag to keep that safe. Do not add a
  second writer without checking that argument.
- `g_over_test_stop_ms` (test-only) changes the stage (0) wait. Its lifetime and who writes it were not audited;
  treat it as test-only state.
- `mouse_thread`'s hidden window and thread are process-lifetime. Whether Windows always runs the mouse window
  teardown or whether the process exit handles it was not audited.

## 5. Section map of `src/framewarp.cpp`

The file's own banner comments at this commit, for orientation. Line numbers drift; the titles are stable.

| Line | Section |
|---|---|
| 110 | Streamline's structures (2.x layout) |
| 209 | Streamline 1.x structures |
| 252 | Time, log, trace |
| 316 | The mouse, as the game reads it |
| 409 | The mouse, as it arrives |
| 445 | A record of the mouse and the frames |
| 485 | The pad, for the record |
| 915 | What is known of each frame |
| 1161 | How far a mouse count turns the camera, measured |
| 1571 | The frame's depth, copied |
| 1728 | The picture without the HUD, and the HUD |
| 1763 | The HUD, laid on last |
| 1840 | The HUD's cover, from the game's own step |
| 1881 | Depth and camera from a game that does not go through Streamline |
| 1968 | The HUD experiment |
| 2587 | A few frames' steps, in the order they are recorded |
| 2801 | The game's calls into Streamline |
| 2824 | Drawing ahead |
| 2922 | The game's own look code |
| 2995 | The stick |
| 3467 | The cameras of the game's rendering planes |
| 4159 | Streamline 1.x: what the hooks in `sl1hook.cpp` hand over |
| 4978 | Import table entries |
| 5201 | The warp, at the present |
| 5911 | The bridge to a BGRA back buffer |
| 6294 | The turn per mouse count, measured from the picture |
| 7158 | A look at the warp itself |
| 8324 | Frames of the add-on's own, between the game's |
| 10602 | Holding the HUD still without the game's help |
| 12346 | The HUD, laid on last: at the present |
| 12492 | The HUD experiment: at the present |
| 12902 | A look at how the game presents |
| 13117 | A look at how the game draws its HUD |
| 13491 | What the screens show |
| 14681 | The add-on |

## 6. Keeping this file true

- When a change adds, removes or moves a lock, an atomic publication pair, a thread, or a device-bound object,
  update this file in the same change. A stale ownership note is worse than none.
- Prefer citing function names. If you update line numbers, update the "Verified against" commit and date at
  the top and re-run the lock scan (matching, overlap, call-following, cycle check) rather than editing the
  edges by hand.
- Every new lock edge must either fit the existing order (outer before inner) or come with a new graph and a
  reason. If a callee starts taking a lock it did not take before, its callers' edges change even though the
  callers' text did not.
- Any change to `release_device_objects` stage order, `forget_picture` wait order, or the pending-release
  contract must be checked against Section 4 and called out in the commit message.
- Keep this file and changed source ASCII.