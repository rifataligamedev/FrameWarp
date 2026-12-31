# Architecture notes: shared state, locks, atomics and teardown

Status: verified snapshot of the code, not a design ideal and not a promise that the present structure is the
best one. It exists so that changes to `src/framewarp.cpp` and its extracted modules can be made without quietly
breaking a rule the add-on already keeps.

- Verified against: the working tree at commit `3028678` (`Give each warp-slot dispatch site its own descriptor
  range, test smear picture retirement`).
- Date of verification: 31 December 2026.
- Scope: the add-on's shared state across `src/framewarp.cpp` and the extracted modules that carry threads,
  locks, atomics, device-bound objects or descriptor layout: `src/watcher_state.cpp` and `.h`,
  `src/layer_objects.cpp` and `.h`, `src/device_record.cpp` and `.h`, `src/depth_copies.cpp` and `.h`,
  `src/hud_look.cpp` and `.h`, `src/bare_hud.cpp` and `.h`, `src/calibration.cpp` and `.h`,
  `src/plain_layer.cpp` and `.h`, `src/passes.cpp` and `.h`, `src/back_bridge.cpp` and `.h`,
  `src/smear.cpp` and `.h`, `src/hold.cpp` and `.h`, and the state-carrying headers `src/descriptor_layout.h`,
  `src/native_cameras.h`, `src/camera_profiles.h`, `src/base_cap.h`, `src/pc_latency.h` and `src/spaced_2x.h`.
  `src/sl1hook.cpp` is included for its atomics. Pure helpers (`src/gate_aim.h`, `src/axes.h`) and the other
  modules are mentioned only where they matter to a lock, atomic or lifetime rule.
- References are module, function, lock and object names. Line numbers were removed in this revision because
  they drifted after every extraction; use the commit above to look up a name if needed.

## How to read this file

- **Verified** means checked directly in the source at that commit, and for lock order additionally checked
  with a mechanical scan of the lock operations in `src/framewarp.cpp`, followed by hand through the module
  seams that carry a lock (`WatcherHost::late_lock`, `DeviceHost::lock`, `DepthHost::lock`) and through the
  module-owned locks (`g_hudlook_lock`, `camera_lock`). The checks and their limits are described below.
- **Assumed** means consistent with the code as read, but not proven: it depends on an external caller, a
  threading convention, or a platform guarantee that this audit did not test.
- **Uncertain / not verified** marks questions the audit could not answer. Do not build a refactor on one of
  these without first checking the answer in the code or in a run.

What was done: every `EnterCriticalSection` / `LeaveCriticalSection`, `lock_guard`, `unique_lock`,
`AcquireSRWLock*` / `ReleaseSRWLock*` and `call_once` use in `src/framewarp.cpp` and in the modules that take
locks was matched and checked for imbalance and re-entry; lock spans were overlapped within each function and
followed through calls in the same file and across the host bindings; the result was closed transitively and
checked for cycles. Atomics were read by declaration and by role, including the ones that moved into modules.
Teardown was read function by function across `framewarp.cpp` and the release helpers of each module.
Descriptor ranges for the warp slots were checked against `src/descriptor_layout.h`, its `static_assert`s and
the dispatch sites in `framewarp.cpp`, `hold.cpp` and `smear.cpp`.

What was not done and cannot be concluded from this file:

- The game was not run. No dynamic lock-order checker, ThreadSanitizer run, stress test or gameplay observation
  was part of this audit. The WARP lifecycle tests prove module logic on a software device; they are not
  in-game validation.
- Callbacks into the add-on from ReShade, D3D12, DXGI, NVIDIA NGX, Streamline 1.x, Detours, XInput or the raw
  input subsystem are not modelled. Locks those libraries hold when they call the add-on, and callbacks that
  may re-enter the add-on on the same or another thread, are outside the graph. A cycle that passes through
  external code therefore cannot be ruled out by "no cycles found" below.
- Wait relationships through OS objects (events, fences, thread handles, the COM ref-count of a device) are not
  lock edges in the graph. They are described where they matter, but not included in the cycle check.
- Module seams are trusted as bound: the checks assume `AddonInit` and the camera test's `install_test_host`
  bind each host pointer to the framewarp object named here. A wrong or missing binding would not show up as a
  lock-order edge.
- The most important uncertain items are collected at the end of each section.

The audit found no imbalance and no lock-order cycle in the static graph. Same-thread re-entry of `g_lock`
exists and is deliberate at the module seams listed in Section 2.2; it is a property of the recursive Win32
critical section, not an ordering edge. The two `return` statements that appear inside raw
`EnterCriticalSection` spans are lambda returns (see Section 2.2), not early function exits.

## 1. Execution contexts

| Context | Started / owned by | Stopped / joined by | Work it does | Named locks seen on its paths |
|---|---|---|---|---|
| Game render thread(s), present thread and ReShade callbacks | The game and ReShade | The game; device and swap-chain callbacks | `on_set_frame_camera`, `on_set_constants`, `sl1_set_constants`, `on_evaluate_feature`, `on_init_swapchain`, `on_destroy_swapchain`, `on_present_inner`, `on_destroy_device`, `warp_at_present`, HUD passes, `watcher_objects` / `watcher_remake`, layer/plain/bare hand-over, HUD-look handlers | Most locks in the file; see Section 2. The HUD-look handlers also take `g_hudlook_lock`; `on_set_frame_camera` reaches `camera_lock` through `views::resolve` |
| Raw input hook callbacks (on game threads) | The game's input path and this add-on's hooks | With the process | Raw input hook callbacks, `count_mouse_once`, `handed_out`, `rec` | `g_mouse_reads_lock`, `g_handout_lock`, `g_rec_lock` |
| `mouse_thread` and the hidden message window | `start_mouse`, started once from `AddonInit` | Never in this code; process lifetime. The thread handle is closed right after the ready event | Pumps `mouse_proc` for the hidden `FrameWarpMouse` window; harness messages and posted reports | No named lock in `mouse_thread` or `mouse_proc` was found |
| `pad_thread` | `rec_flush` (detached `std::thread`) when recording first starts | Detached; ends when recording ends | Reads the pad for the CSV record; calls `rec` | `g_rec_lock` through `rec` |
| `over_thread` (the add-on's own layer) | `over_thread_start`; called from `watcher_objects` and `AddonInit` | `over_thread_stop`, called from `release_device_objects` stage (0) | Owns its window and swap chain; takes pictures from `g_queue_of_taken`, calls `over_draw`, draws and presents | `g_ngx_lock` and `g_late_lock` (through `over_draw`), `g_lock` / `g_next_lock` / `g_mouse_reads_lock` / `g_rec_lock` / `g_stick_lock` (through `aim_again`), `g_taken_lock` (queue pop and drop only) |
| `watch_the_card` (in `src/watcher_state.cpp`) | `watcher_objects`, created after `g_sent_event` is made | `watcher_stop` in `release_device_objects` stage (a): stop flag, event, 3 s wait, close handle | Waits on `g_sent_event`, follows fence `g_fence`, re-aims a gated frame through `WatcherHost::aim_again`, records completion times and reports | `WatcherHost::late_lock` (the add-on's `g_late_lock`) around the gate re-aim and the aimed-time read; `g_lock`, `g_next_lock`, `g_mouse_reads_lock`, `g_rec_lock`, `g_stick_lock` through `aim_again` |
| One-shot beep thread | `beep` | Ends after one `Beep`; handle closed immediately | Plays a beep | None |

Notes:

- `over_thread` does not call `over_draw` while holding `g_taken_lock`. Its guards only pop or drop queued
  pictures; `plain_taken` and the other hand-over site push under `g_taken_lock` only. This is why there is no
  `g_taken_lock -> g_ngx_lock` edge.
- `aim_again` is documented `(Under g_late_lock.)` and is called only from `watch_the_card` (through
  `WatcherHost::aim_again`) and from `over_draw`; each caller holds `g_late_lock` across the call.
- `watch_the_card` creates its own local `finished` event and closes it when the loop ends.
- `watcher_objects` and `watcher_remake` start work by asking `WatcherHost::finish_release_pending` and, for a
  remake, `WatcherHost::forget_picture`; `over_thread_start` refuses to start while a release is pending.

## 2. Locks

### 2.1 Inventory

Objects declared in `src/framewarp.cpp`:

| Lock | Kind, declared | Guards (as used at this commit) | Taken at (key functions) |
|---|---|---|---|
| `g_trace_lock` | `CRITICAL_SECTION`, initialised in `DllMain` | Writes and flushes of the trace file `g_trace` | `row`; `line` (flush) |
| `g_mouse_reads_lock` | `std::mutex` | The ring of reads the game has made of the mouse (`g_mouse_reads`) and its count | `mouse_read_at`; `count_mouse_once` |
| `g_rec_lock` | `std::mutex` | The CSV record's text buffer and the recording flag's supporting data | `rec`; `rec_flush`; `pad_thread` through `rec` |
| `g_handout_lock` | `std::mutex` | The recent hand-outs of reports to the game (`g_handouts`) | `handed_out`; `warp_at_present` |
| `g_lock` | `CRITICAL_SECTION`, initialised in `DllMain`; bound to `DeviceHost::lock` and `DepthHost::lock` | Frame records (`g_frames`), game depth record and retired list, and helpers' small tables; through the modules, the device records and the depth copies | Long spans: `on_set_frame_camera`, `on_set_constants`, `sl1_set_constants`; also `line`. Short guards in helpers and in `device_record.cpp` (`device_game_from_list`, `device_game_from_queue`, `device_list_take`) and `depth_copies.cpp` (`depth_get`, `depth_set_tag`, `depth_forget`). `depth_copy` is called with `g_lock` already held and does not take it itself |
| `g_hud_rebuild_lock` | `SRWLOCK`, `SRWLOCK_INIT` | Serialises the once-only HUD shader rebuild decision and state (`g_hud_rebuilt`) | `hud_pipeline_wanted` (exclusive only) |
| `g_seq_code_lock` | `std::mutex` | The sequence-code table (`g_seq_*`) | `seq_pipeline_made`; `seq_pipeline`; `seq_write` |
| `g_next_lock` | `std::mutex` | The newest next-camera record (`g_next`), shared between the game thread and the warp side | `on_set_frame_camera`; `aim_again` (copies `g_next` before the pure decision); `warp_at_present` |
| `g_looked_lock` | `std::mutex` | The look bookkeeping block (`g_looked`) and the pending/speed hand-over from the game's own look code | `on_look_turn`; `on_set_frame_camera`; `line` |
| `g_stick_lock` | `std::mutex` | The stick history ring (`g_stick`) | `stick_at`; `on_set_frame_camera` |
| `g_planes_lock` | `std::mutex` | The plane-camera record (`g_planes`) | `on_plane_cameras`; `line` |
| `g_late_lock` | `CRITICAL_SECTION`, initialised in `DllMain`; bound to `WatcherHost::late_lock` | The late-warp state at the gate (`g_gate`, `g_gates`, the per-slot `Own` being re-aimed) and the release of the watcher-read state; `aim_next_camera` and `aim_again` are documented `(Under g_late_lock.)` | In `framewarp.cpp`: `over_draw`, `line`, `warp_at_present`. In `watcher_state.cpp` through the host pointer: `open_gate` (used by `watcher_open_all_gates` and `watcher_open_stale_gates`), `watch_the_card` (gate re-aim and aimed-time read), `watcher_remake`, `watcher_forget` |
| `g_burst_lock` | `std::mutex` | The burst record of before/after pictures and its notes (`g_burst`) | `burst_record`; `burst_write` |
| `g_ngx_lock` | `std::mutex` | Serialises the NVIDIA late-warp runtime's init, evaluate and release calls (`g_warp`) and protects the picture state handled by `over_draw` and `forget_picture` | `over_draw`; `forget_picture`; `warp_at_present` (runtime init and evaluate); `on_destroy_device` (`g_warp.releaseDevice`) |
| `g_taken_lock` | `std::mutex` | The queue of pictures handed to the add-on's own layer (`g_queue_of_taken`) and the plain-picture hand-over | `plain_taken` (push); `over_thread` (pop and drop); `forget_picture` (clear); `warp_at_present` (push) |
| `g_touched_lock` | `std::mutex` | The "touched" present-analysis record (`g_touched`) | `touched`; `look_reset`; `look_execute` |
| `g_hudlook_lock` | `std::mutex`, module-owned in `src/hud_look.cpp` | The HUD-look pipeline map, each list's state, the collected draws and copies and the look bookkeeping | The HUD-look handlers; `hudlook_pipeline_count`; `hudlook_forget`; `hudlook_write` (held across its log loop and the host's `trigger_done` callback) |
| `camera_lock` | `std::mutex`, module-owned in `src/native_cameras.h` (namespace `views`) | The camera matcher and snapshots for Cyberpunk's own camera calls | Four locked functions in `native_cameras.h`; reached from `views::resolve`, which `on_set_frame_camera` calls before it takes `g_lock` |

`std::once_flag g_big_once` guards `big_ready` through `std::call_once`: it builds the process-lifetime GDI
atlas for the large on-screen readout exactly once. It takes no other named lock inside its callback, and it
is not device-bound. It is outside the lock-order graph below.

Outside `framewarp.cpp`, and not listed in the table above:

- `src/device_record.cpp` and `src/depth_copies.cpp` declare no lock of their own. They use `g_lock` through
  `DeviceHost::lock` and `DepthHost::lock`. Their getters and slot accessors read or return borrowed pointers
  without the lock; callers rely on the surrounding `g_lock` or on the release gating described in Section 4.
  Do not add a writer to those records that assumes the getters are synchronised.
- `src/watcher_state.cpp` declares no lock object of its own. It uses `g_late_lock` through
  `WatcherHost::late_lock`; all other locking on its paths comes from `aim_again`.
- `src/layer_objects.cpp`, `src/plain_layer.cpp`, `src/passes.cpp`, `src/back_bridge.cpp`, `src/smear.cpp`,
  `src/hold.cpp`, `src/calibration.cpp` and `src/bare_hud.cpp` declare no named lock. Several of them carry
  atomics (Section 3) and rely on their callers' locks for object lifetime.
- `src/sl1hook.cpp` has atomics and counters but no named mutex in the code read. Its hooks call back into
  `framewarp.cpp`; any locks the game, Streamline or Detours hold across those callbacks are unknown.
- `src/base_cap.h`, `src/camera_profiles.h` and `src/pc_latency.h` carry atomics only. `src/shaderwarp.*`,
  `src/latewarp.*` and `src/gate_aim.h` declare no lock of their own. None of these were included in the
  lock-order closure except where a host pointer to one of their atomics is used by a module.

### 2.2 Matching and scoping

Verified at this commit:

- Every raw `EnterCriticalSection` in `src/framewarp.cpp`, `src/watcher_state.cpp`, `src/depth_copies.cpp` and
  `src/device_record.cpp` has a matching `LeaveCriticalSection` in the same function and on every path as
  read; no imbalance was found. The same holds for the `lock_guard` and SRW spans in `framewarp.cpp` and
  `hud_look.cpp`.
- No same-function re-entry was found for any lock other than the deliberate `g_lock` recursion below.
- Same-thread re-entry of `g_lock` is deliberate at the module seams and relies on `g_lock` being a recursive
  Win32 critical section:
  - `device_game_from_list` (takes `DeviceHost::lock`) is called from `on_evaluate_feature` and `sl1_evaluate`
    while they already hold `g_lock`.
  - `depth_get` (takes `DepthHost::lock`) is called from `sl1_evaluate` and `warp_at_present` while they
    already hold `g_lock`.
  - `retire_texture` (takes `g_lock`) is called from `depth_copy`, which runs under the caller's `g_lock`;
    the same host callback is also used by the extracted smear/hold/bare picture paths.
  Do not remove the caller's lock on the assumption that the helper's own guard is enough; do not add a path
  that enters these helpers without the recursive lock type.
- Two `return` statements sit lexically inside raw `EnterCriticalSection` spans, both for `g_lock`:
  `on_set_constants` (inside the `apart` lambda) and `warp_at_present` (inside the `remove_if` lambda that
  trims `g_retired`). Each is a return from a lambda given to an algorithm, not a return from the enclosing
  function. The enclosing function's `LeaveCriticalSection` is still reached. Do not "clean these up" without
  checking the lambda boundary.
- `hudlook_write` holds `g_hudlook_lock` across its `say` calls and the host's `trigger_done` callback
  (`DeleteFileW` of the trigger file). Those calls take no add-on lock as read, but they are external calls;
  keep `trigger_done` free of add-on locks and do not add a lock-taking callback under `g_hudlook_lock`.
- `g_lock` and `g_late_lock` are Win32 critical sections, so the same thread can re-enter them without
  self-deadlock. For `g_late_lock` the audit found no in-tree re-entry; callbacks that might cause one were not
  modelled.

### 2.3 Lock order (verified nesting edges)

The following edges mean: while the outer lock is held by a thread, code it calls can take the inner lock.
They are direct or call-edge relations; the transitive closure follows the table.

| Outer (held) | Inner (then taken) | Evidence at this commit |
|---|---|---|
| `g_ngx_lock` | `g_late_lock` | `over_draw` holds `g_ngx_lock` and takes `g_late_lock`. `forget_picture` holds `g_ngx_lock` and calls `watcher_open_all_gates` (`watcher_state.cpp`), which calls `open_gate` and takes `WatcherHost::late_lock` |
| `g_ngx_lock` | `g_taken_lock` | `forget_picture` takes `g_taken_lock` for the queue clear inside the `g_ngx_lock` guard |
| `g_ngx_lock` | `g_lock`, `g_next_lock`, `g_mouse_reads_lock`, `g_rec_lock`, `g_stick_lock` | Through `over_draw` -> (`g_late_lock`) -> `aim_again`; see the `g_late_lock` rows below |
| `g_late_lock` | `g_lock` | `watch_the_card` (through `WatcherHost::aim_again`) and `over_draw` hold `g_late_lock` and call `aim_again`, which calls `aim_next_camera`; `aim_next_camera` takes `g_lock` |
| `g_late_lock` | `g_next_lock` | `aim_again` takes `g_next_lock` to copy `g_next` before the pure decision; both callers hold `g_late_lock` |
| `g_late_lock` | `g_mouse_reads_lock`, `g_rec_lock`, `g_stick_lock` | Through `aim_again`: `stick_at` takes `g_stick_lock`, `mouse_read_at` takes `g_mouse_reads_lock`, and `rec` takes `g_rec_lock` |
| `g_lock` | `g_looked_lock` | `on_set_frame_camera` and `line` take `g_looked_lock` inside their `g_lock` spans |
| `g_lock` | `g_stick_lock` | `on_set_frame_camera` takes `g_stick_lock` inside its `g_lock` span |
| `g_lock` | `g_next_lock` | `on_set_frame_camera` takes `g_next_lock` inside its `g_lock` span |
| `g_lock` | `g_rec_lock` | `on_set_frame_camera` calls `rec` while holding `g_lock`; `rec` takes `g_rec_lock` |

`g_lock -> g_lock` through the recursive helpers listed in Section 2.2 is not a separate edge and adds no
ordering constraint, but a callee reached from inside a `g_lock` span inherits the caller's edges.

Transitive closure of the verified graph:

- `g_ngx_lock` can be followed by `g_late_lock`, `g_lock`, `g_next_lock`, `g_mouse_reads_lock`, `g_rec_lock`,
  `g_stick_lock` and `g_taken_lock`.
- `g_late_lock` can be followed by `g_lock`, `g_next_lock`, `g_mouse_reads_lock`, `g_rec_lock` and
  `g_stick_lock`.
- `g_lock` can be followed by `g_looked_lock`, `g_stick_lock`, `g_next_lock` and `g_rec_lock`.
- No outgoing edge was found from `g_trace_lock`, `g_hud_rebuild_lock`, `g_seq_code_lock`, `g_planes_lock`,
  `g_burst_lock`, `g_touched_lock`, `g_hudlook_lock`, `camera_lock`, `g_handout_lock`, `g_looked_lock`,
  `g_stick_lock`, `g_next_lock`, `g_rec_lock`, `g_mouse_reads_lock` or `g_taken_lock`. In this add-on they are
  leaves.
- No cycle was found in this over-approximate graph. This is a statement about the static model, not a proof
  about the running add-on; see the limits at the top.

Note on `aim_again`: its lock users are sequential, not nested with each other. `aim_again` first calls
`aim_next_camera` (which takes and releases `g_lock`), and later takes `g_next_lock` (and calls `stick_at`,
`mouse_read_at`, `rec`). Both happen under the caller's `g_late_lock`. Do not infer a `g_lock -> g_next_lock`
edge from that path; the only `g_lock -> g_next_lock` edge is in `on_set_frame_camera`.

### 2.4 Sequential, not nested

These lock spans look adjacent when reading one function, but each is released before the next is taken. They
are not edges in the graph:

- `warp_at_present`, in order: `g_lock`, `g_lock`, `g_handout_lock`, `g_next_lock` (twice), `g_ngx_lock`,
  `g_late_lock`; then `g_lock` three times, `g_ngx_lock`, `g_late_lock`, `g_taken_lock`. Each guard or raw
  span ends before the next begins. `finish_release_pending` at entry may itself run a release and take the
  locks listed under `release_device_objects`, but it returns before these guards.
- `release_device_objects`: no direct lock span. It calls `depth_forget` (takes `g_lock`), `layer_forget` (no
  shared lock), `watcher_forget` (takes `g_late_lock`), then the straight release helpers; `hudlook_forget`
  takes `g_hudlook_lock` at stage (j), and `device_forget` takes no lock. These are sequential calls, not
  nesting.
- `line`: `g_lock` with a nested `g_looked_lock`, then `g_late_lock` twice, then `g_planes_lock`, then
  `g_trace_lock`.
- `on_destroy_device`: `g_ngx_lock` around `g_warp.releaseDevice()` after `forget_picture`; then separately
  `g_lock` around the game-depth reset.
- `watcher_remake`: `finish_release_pending` and `forget_picture` run before `g_late_lock`; the late lock is
  held only around the list and slot reset. `watcher_objects` and `pass_heaps` run after it is released.
- `watcher_forget`: takes `WatcherHost::late_lock` for the list, slots and fences; the handles, rings and stop
  flag are cleared after it is released.
- `on_look_turn`, `on_plane_cameras`, `acquire`/`publish` helpers in `watcher_state.cpp`: single guards or no
  add-on guard beyond the caller's.

Guards that are nested (and therefore are edges): `g_taken_lock` inside `g_ngx_lock` in `forget_picture`;
`g_late_lock` inside `g_ngx_lock` in `forget_picture` (through `watcher_open_all_gates`) and in `over_draw`;
the `g_lock` spans and their inner guards in `on_set_frame_camera`; and everything `aim_again` takes under the
caller's `g_late_lock`.

### 2.5 Hold lengths and sensitive spots

These are not findings of a bug. They are the places where an extra call or an extra lock inside a span changes
what other threads wait on.

- `g_lock` is held across long spans: `on_set_frame_camera`, `on_set_constants` and `sl1_set_constants`. The
  present, look and Streamline hooks all contend for it. The recursive module helpers in Section 2.2 are
  called inside some of those spans.
- `g_late_lock` is held around the gate wait/re-aim span in `warp_at_present`, and around all of `aim_again`
  in `watch_the_card` and `over_draw`. `aim_again` can in turn take `g_lock`, `g_next_lock`, `g_stick_lock`,
  `g_mouse_reads_lock` and `g_rec_lock`. In `watcher_remake` and `watcher_forget` it covers only the list and
  slot reset.
- `g_ngx_lock` is the outermost lock where it appears. In `forget_picture` it is held across three waits: the
  layer fence (`layer_get()` snapshot, up to 2000 ms), the plain fence (`plain_get()` snapshot, up to 2000 ms)
  and `watcher_wait_all()` (up to 2000 ms). On failure the function returns without releasing anything and the
  waits are tried again later; the once-only failure log uses `g_said_forget_wait`. Do not add a path that
  takes `g_ngx_lock` while holding one of its inner locks.
- `g_hudlook_lock` is held across the report loop and the host's `trigger_done` in `hudlook_write`, and across
  each ReShade handler's map/list update. The lock is a leaf in the add-on graph; keep the callbacks under it
  free of add-on locks.
- `camera_lock` covers the small matcher/snapshot sections in `native_cameras.h`. `views::resolve` is called
  from `on_set_frame_camera` before `g_lock` is taken, so no add-on lock is held across it in the code read.
- `g_taken_lock` is kept to queue operations, the dropped-picture trim and the clear in `forget_picture`; do
  not call into the layer, the warp runtime or a module host callback while holding it.
- `g_hud_rebuild_lock` is a single-purpose lock around the once-only HUD shader rebuild. It is an SRW lock in
  exclusive mode only in the code read.

### 2.6 Uncertain in the lock picture

- External callbacks may hold locks from ReShade, D3D12/DXGI, NGX, Streamline, Detours, XInput or the raw
  input path while entering the add-on. Those are not in the graph. This includes the ReShade handlers in
  `hud_look.cpp`, the hooks installed from `native_cameras.h` and `sl1hook.cpp`, and the host's log callback
  called under `g_hudlook_lock`.
- `g_lock` permits recursive acquisition by the same thread and is deliberately re-entered at the three seams
  in Section 2.2. Any other re-entry would have to come through a callback or a future helper call; that was
  not tested.
- The edge `g_late_lock -> g_rec_lock` exists because `aim_again` calls `rec`. `rec` is a recorder: it only
  writes when recording is on. The lock is still taken on every call, so the edge is real, not conditionally
  absent.
- Lock order was checked mechanically for `framewarp.cpp` and by reading the module seams and the module-owned
  locks. A future edit that adds a lock acquisition inside a callee, or changes a host binding, can create a
  new edge without changing the caller's text. Re-run the check or update this section when moving code.

## 3. Atomics

At this commit a text scan found 158 `std::atomic<` tokens across `src` (excluding `src/ngx_compat.cpp`), 122
of them in `src/framewarp.cpp`. The count is informational and token-based; arrays and multi-declarator lines
expand it to more atomic objects. What matters is that most of those objects are counters or settings, and
only a small set carries thread-to-thread publication. This section groups them by that role, including the
ones that moved into modules.

### 3.1 Release/acquire publication pairs

For each row, the writer fills the data and then does a release store; the reader does an acquire load before
reading the data. The release store is what makes the plain or relaxed writes above it visible.

| Published data | Writer and store | Reader and acquire load | Notes |
|---|---|---|---|
| `g_arrived[]` (raw input reports and their sums) | `mouse_proc`, after filling the slot: `g_arrived_count.store(report, release)` | `rec_flush`; `on_set_frame_camera`; raw input hook paths; `aim_again`; `over_draw`; `warp_at_present`; `track_latency`; `on_present_inner` (all `g_arrived_count.load(acquire)`) | The counter is computed as `g_arrived_count.load(relaxed) + 1` and then stored release, not with a CAS. This relies on `mouse_proc` being the only writer at a time. That is assumed from the message-loop setup, not enforced by a lock. If a second writer path is ever added, this must become a CAS or move under a lock |
| `g_mouse_reads[]` and its count | `count_mouse_once`: writes the slot under `g_mouse_reads_lock`, then `g_mouse_reads_count.store(count + 1, release)` | Unlocked readers in `warp_at_present` use acquire loads. Locked readers (`mouse_read_at`, `count_mouse_once`) use relaxed loads inside the mutex | The mutex serialises writers and locked readers; the release/acquire pair covers the readers that do not take the mutex. Do not downgrade the store or the acquire loads in `warp_at_present` |
| `g_release_device` and the "release pending" state | `release_mark_pending` sets `g_release_device` (if empty), then `g_release_pending.store(true, release)`. Cleared with `store(false, release)` in stage (m) of `release_device_objects` and in the empty-device path of `finish_release_pending` | Acquire loads in `over_thread_start`, `finish_release_pending`, `warp_at_present` and `release_device_objects` | This is the teardown handshake: while true, no new device objects may be made and the device kept in `g_release_device` stays alive for the next retry. `layer_objects.cpp` reads the bound flag relaxed as a quick refusal in its build gate; that check is not the ordering point |
| `g_warp_report[64]` (now in `src/watcher_state.cpp`) | Release stores in `watch_the_card` (next slot, selected report), `watcher_run_gate` (submission path) and `watcher_signal_present` (the not-warped path clears slot 0) | Acquire load in `watcher_warp_report` | The release/acquire pair orders the reader after the write of the slot that the report belongs to. The submission path also publishes through `g_sent_known` (below) |
| `g_completed_us[64]` (now in `src/watcher_state.cpp`) | Release store in `watch_the_card`: the time the fence for that sent frame completed | Acquire load in `watcher_completed_us` | Same slot layout as `g_warp_report`; read by the same present-side consumer |

Adjacent but not a release/acquire pair:

- `g_sent_known` (default order, i.e. seq_cst) plus `g_sent_event` (both in `src/watcher_state.cpp`): the
  submission path writes the sent-slot rings (`g_sent_at_us`, `g_sent_simulated_us`, `g_sent_kind`,
  `g_sent_slot`, `g_sent_gate`, `g_warp_report`), increments `g_sent`, calls `watcher_notice` (which stores
  `g_sent_known = sent` and calls `SetEvent(g_sent_event)`). `watch_the_card` waits on the event, checks
  `g_watch_stop`, then loads `g_sent_known` and reads the slot arrays with default-order loads. The event
  supplies the wait/wake ordering and the default seq_cst operations keep the slot reads defined. This is a
  handshake, not a release/acquire pair. If someone ever weakens these to relaxed, they must first make
  `g_sent_known` a release store and the watch-side load an acquire load.
- `g_game_took` is a monotonic marker of the newest report the game has taken: `took` raises it with a
  `compare_exchange_weak` loop (default seq_cst), and readers use acquire or relaxed loads. It does not
  publish data of its own; it is the "how far the game has read" index that pairs with `g_arrived_count`.
- `g_sent_*[64]` slot arrays (in `watcher_state.cpp`) and `g_over_sent` (in `layer_objects.cpp`, read through
  `layer_get`) are default-order atomics used as indexes for fence waits and watch slots. Their safety comes
  from the handshake above and from the fact that `watch_the_card` is stopped before the slots are cleared in
  `watcher_forget` in release stage (c).
- `g_epoch` (still in `framewarp.cpp`): incremented in `forget_picture` while `g_ngx_lock` is held. Pictures
  taken for the add-on's layer store an epoch and are discarded by `over_draw` and `over_thread` when it no
  longer matches. Readers use default-order atomic loads; the atomic is the safety net, not a lock. Do not
  treat the epoch as making the picture's other fields safe to read without the existing hand-over rules.

### 3.2 Stop flags, teardown flags and event handshakes

- `g_watch_stop` (now in `src/watcher_state.cpp`): default-order load/store. Set true by `watcher_stop` before
  it signals `g_sent_event` and waits; cleared in `watcher_forget` after the watcher has left (stage (c)) and
  before the watcher is created in `watcher_objects`. `watch_the_card` checks it when it wakes and in its loop.
- `g_over_stop` and `g_over_stop_event` (in `framewarp.cpp`): created and reset in `over_thread_start`;
  `over_thread_stop` sets the flag, signals the event, waits up to the given time, and on success closes the
  thread handle, clears the handle and clears the flag. On timeout it leaves the flag, thread and handle in
  place for a later retry. Stores are default order; the quick refusal in `over_draw` reads the flag relaxed.
  The event is a manual-reset event.
- `g_release_pending`: see the publication table; it is also the "do not start or make anything new" flag.
  `finish_release_pending` retries with a zero wait for a thread that is already leaving, so a present-side
  retry does not hold the frame up. `watcher_objects` and `watcher_remake` call the host's
  `finish_release_pending` first; `layer_objects` refuses while the flag is set (relaxed).
- `g_epoch`: see Section 3.1.
- `g_over_drain_said`, `g_release_said_stage`: "say once" latches checked with `exchange`. They only suppress
  duplicate log lines; they are not control flow for teardown. `g_release_said_stage` is reset to 0 in stage
  (m).
- `g_said_forget_wait` (in `framewarp.cpp`, plain bool under `g_ngx_lock`): makes the failed-wait line in
  `forget_picture` print once; cleared after a later successful wait.

### 3.3 Config, tuning and mode flags

These are atomic so that a writer on one thread (menu, config load, bootstrap, test file polling) and readers
on another see a whole value. They are read with relaxed loads or default order, and no release/acquire pair
is built on them in the code read. Changing one is not a synchronisation point.

- Warp enable and mode: `g_on`, `g_gave_up`, `g_move`, `g_input_delay_ms`, `g_taken`, `g_batch_owned`,
  `g_rec`, `g_pad_thread` (latch, see 3.5), `g_stick_on`, `g_gun_own`, `g_hold_hud`, `g_generic_on`,
  `g_generic_auto`, `g_generic_dir`, `g_ahead_share`, `g_ahead_editing`, `g_bare_test`, `g_bare_nolay`,
  `g_bare_off`. The bare-HUD wanted flag itself lives in `src/bare_hud.cpp` as `g_bare_wanted`, reached
  through `bare_wanted()` and `bare_set_wanted()`.
- Tuning and test switches: `g_generic_turn`, `g_generic_fov`, `g_hud_show`, `g_hud_view`, `g_hud_pick`,
  `g_hud_save`, `g_fg_test`, `g_fg_mult`, `g_fg_most`, `g_fg_requested`, `g_fg_sizes[8]`, `g_spaced`,
  `g_dlssg_asked`, `g_swap_test`, `g_smear`, `g_gun_metres`, `g_freeze`, `g_black`, `g_black_auto`,
  `g_zoom_out`, `g_extra_fps`, `g_layer_test`, `g_layer_waitable`, `g_osd_hide`, `g_osd_big`, `g_menu_open`,
  `g_over_showing`, `g_over_test`, `g_over_screen_up`, `g_over_test_exit_hold`, `g_over_test_stop_ms`,
  `g_test_wait_fail`, `g_fallback_untrusted`. `g_hud_view`, `g_hud_pick` and `g_hud_save` are in
  `framewarp.cpp`; the look diagnostic's own state (`g_hudlook`, its wanted flag and present count) is in
  `hud_look.cpp` and is not a config atom.
- Display/bootstrap values written by the add-on and read elsewhere: `g_fps_base`, `g_fps_game`,
  `g_fps_shown`, `g_osd_trusted`, `g_osd_game_ms`, `g_osd_warp_ms`, `g_back_width`, `g_back_height`,
  `g_hud_format`, `g_game_cover`. The watcher's lag, reach, delay and on-screen counters also stay in
  `framewarp.cpp` and reach the watcher by host pointer; `g_osd_game_ms` and `g_osd_warp_ms` are examples.
- Identity and handles: `g_present_thread`, `g_camera_thread`, `g_game_window`, `g_game_mouse_window`,
  `g_over_window`, `g_game_mouse_flags`. See also 3.6 for raw pointer atomics.
- Status flags with a relaxed reader: `g_taken`, `g_batch_owned`, `g_raw_readers`, `g_raw_buffer_used`,
  `g_raw_batch_readers`, `g_raw_other_readers`, `g_presenting`, `g_hud_format`.

Some of these also feed logging or counters (for example `g_gave_up` gates the give-up message); that does not
make them publication points. In particular, `g_taken` has no acquire load; an acquire in the same expression
belongs to `g_arrived_count`, not to `g_taken`.

Atomics that now live in modules, beside the publication pairs above:

- `src/bare_hud.cpp`: `g_bare_wanted`, `g_bare_frames`, `g_bare_laid`, `g_bare_missed`. `bare_wanted` and
  `bare_set_wanted` are the intended accessors for the wanted flag; the counters are read by
  `bare_take_counts` with `exchange`.
- `src/depth_copies.cpp`: `g_depth_copies`, taken by `depth_copies_taken` with `exchange`.
- `src/hud_look.cpp`: `g_hudlook` (0 not started, 1 looking, 2 done), set by `hudlook_present`; the pipeline
  and draw maps it describes are under `g_hudlook_lock`.
- `src/layer_objects.cpp`: `g_over_sent`, exposed through `layer_get`.
- `src/watcher_state.cpp`: the late/forced counters, stop flag and sent/publication rings listed in these
  sections.
- Host bindings carry pointers to some framewarp atomics (`CalibrationHost`, `WatcherHost`, `LayerHost`).
  Those pointers must be bound in `AddonInit` and in the camera test's `install_test_host`; a module writing
  through an unbound pointer is not covered by anything in this file.

### 3.4 Counters and statistics

These are atomic so concurrent increments and reads do not race. They do not order any other data and can use
relaxed or default operations. They must not be used as evidence that another field is safe to read.

- The large statistics blocks: `g_over` members (shown, warped, plain, same, busy, failed, taken, dropped,
  timed, lag/wait sums and maxima, slot statistics, and so on), `g_fg` (frame-generation first/again counts,
  gaps, warped counts, threads), `g_ui_copied`, `g_ui_none`, `g_ui_unsure`, `g_ui_made_own`,
  `g_ui_made_worked`, and the HUD-pipe counters `g_hud_pipes`, `g_hud_pipes_made`, `g_hud_swapped`.
- Per-area counters and last values in `framewarp.cpp`: `g_presents`, `g_layer_copies`, `g_seq_count`,
  `g_cameras`, `g_sl1_cameras`, `g_sl1_evals`, `g_sl1_present_marked_us`, `g_sl_frame_us`,
  `g_last_sl_camera_us`, `g_smears`, `g_last_report_us`, `g_stick_us`, `g_stick_handed`, `g_stick_ahead`,
  `g_stick_warped`, `g_game_delay_us`, `g_able_us`, `g_reach_us`, `g_lag_sum_us`, `g_lag_count`,
  `g_lag_most_us`, `g_behind_sum`, `g_game_frames`, `g_passed_on`, `g_kept_back`, `g_pad_game_reads`,
  `g_pad_own_reads`, `g_seen_count`, `g_ui_layer_now`, `g_scene_now`, `g_place_score`, `g_place_score_sl1`,
  `g_rec_began_us`.
- Counters in modules: `g_depth_copies` (`depth_copies.cpp`), `g_late_count`, `g_late_sum_us`, `g_gates_forced`
  (`watcher_state.cpp`), `g_bare_frames`, `g_bare_laid`, `g_bare_missed` (`bare_hud.cpp`), and `g_over_sent`
  (`layer_objects.cpp`, an index as well as a source for the layer statistics).
- Accumulated mouse totals: `g_mouse_x`, `g_mouse_y` (relaxed `fetch_add` in `count_mouse_once`), and the
  counted-report fields `g_counted_handle`, `g_counted_time`, `g_counted_dx`, `g_counted_dy` (written relaxed
  under the once-per-report convention; see 3.6).
- The read/reset counters `g_late_count`, `g_cameras`, `g_depth_copies`, `g_bare_frames` and so on use
  `exchange` to take and clear a value; that is a read-modify-write for the count, not a publication of other
  data.

### 3.5 Once-only latches and small state machines

- `g_hud_rebuilt`: 0 unknown, then CAS to 1 for blocked/refused or store 2 for rebuilt inside
  `hud_pipeline_wanted`; it is under `g_hud_rebuild_lock` when changed.
- `g_said_game_depth`, `g_said_game_format`: exchange, log-once guards for messages about depth handling.
- `g_shot`: `mouse_proc` stores 1 on the harness message; the present side takes it with `exchange(0)`.
  One-shot request flag.
- `g_pad_thread`: `exchange(true)` in `rec_flush` makes sure only one pad thread is created; cleared when the
  pad thread ends.
- `g_dlssg_asked`, `g_fg_sizes[]`, `g_fg_mult`, `g_fg_most`, `g_fg_requested`, `g_spaced`: frame-generation
  experiment bookkeeping; exchanges/default stores where a value is handed across threads, but no
  release/acquire publication of neighbouring data.
- `g_latency_reset`: exchange, latency-window reset request.
- `g_hudlook` in `src/hud_look.cpp`: the HUD-look diagnostic's state machine (0 not started, 1 looking, 2
  done), set by `hudlook_present`. The look's maps and counters are read and changed under `g_hudlook_lock`;
  the atomic itself only decides whether a handler does any work.
- Function-local logging and sampling latches such as `g_sample_said`, `passed`, `refused`, `last` and
  `count`: default-order atomics used for once-only log lines or sampling windows; they do not publish data.
- `g_warp_report` and `g_completed_us` are publication pairs in 3.1. `g_sent_known` is the seq_cst handshake
  value there.

### 3.6 Raw pointer and handle atomics

- `g_runtime` (`reshade::api::effect_runtime *`): stored/published with CAS in the overlay path; read by the
  draw paths. It is an atomic pointer, not an owning reference; lifetime follows ReShade's runtime.
- `g_reflex_sleep` (`ReflexSleep *`), `g_over_test_chain` (`IDXGISwapChain3 *`, test only),
  `g_game_window` / `g_game_mouse_window` / `g_over_window` (`HWND`), `g_game_mouse_flags` (`DWORD`),
  `g_present_thread` / `g_camera_thread` (`DWORD`), `g_over_test_stop_ms` (`DWORD`).
- An atomic raw pointer does not keep the target alive and does not by itself make the target's fields safe.
  The audit did not trace the lifetime of every one of these (for example how `g_over_test_chain` is cleared
  relative to `on_destroy_device`, or who guarantees `g_reflex_sleep` is valid when read). Treat their
  lifetime rules as **uncertain** and do not add a new raw pointer atomic without a clear lifetime owner. The
  window handles are read early and often; they are stable for the process (the hidden message window) or for
  the swap-chain lifetime, but that is an assumption from usage, not a lock-backed guarantee.

### 3.7 Rules for atomics

- A release store only helps if the matching reader uses an acquire load. Do not downgrade the pairs in 3.1.
- A relaxed load of a published counter gives the number, not the data that the writer put before the release
  store. If you need the data, use the acquire load at the same point.
- If you add cross-thread publication, either put the whole multi-field object under an existing lock or add a
  named release/acquire pair and list the data it publishes here. Do not add a new handshake with
  default-order stores and then quietly change one side to relaxed.
- Counters and statistics are not flags. Do not read a counter to decide whether an object is alive.
- `compare_exchange` loops (for example `g_game_took` in `took`) are safe for multiple writers; the
  `load(relaxed); ...; store(release)` pattern for `g_arrived_count` is not. Do not copy that pattern into a
  path that can be entered from more than one thread.
- Atomics moved into a module still need the same rules. When adding one there, update this section and the
  module's host binding; do not assume the module boundary makes the ordering local.

## 4. Teardown and device-bound ownership

This section describes the current contracts; it does not claim that ownership is organised as cleanly as it
could be. The rules are what an extraction, or a new module, must preserve.

### 4.1 The contract in plain words

1. Device-bound objects are created in `watcher_objects` / `watcher_remake` (`src/watcher_state.cpp`),
   `layer_objects` / `layer_reset_list` (`src/layer_objects.cpp`), `pass_objects` / `pass_heaps`,
   `back_objects`, `smear_objects`, `hold_objects`, `plain_objects`, `bare_objects`, `calibration.cpp` and the
   HUD picture paths, always on the device reached through `device_list()` / `device_card()` or the modules'
   host bindings. `pass_heaps` makes the four `Own::views` descriptor heaps on `device_list()`.
2. `release_device_objects(native)` is the primary staged release path. It runs stages (0) through (m) in a
   fixed order. Stages (0), (a) and (b) can fail; on failure `release_mark_pending(native)` records the
   unfinished release and the function returns false without releasing anything else. Once stage (b) has
   succeeded, stages (b2)-(l) are straight releases and the function finishes in stage (m) with
   `g_release_pending = false` and `g_release_device.Reset()`. An early gate leaves a device alone when a
   different device's release is pending or when the device is unknown.
3. `finish_release_pending()` retries a previously failed release. It is called at the entry of
   `watcher_objects` and `watcher_remake` (through `WatcherHost`), at the entry of `on_destroy_device`, and
   from `warp_at_present` before making a new device object. While `g_release_pending` is true, no code may
   make a new device-bound object: `over_thread_start` refuses, `layer_objects` refuses through the bound
   `release_pending` pointer, and a creator that can run on a present calls `finish_release_pending` first.
   On a retry `over_thread_stop` is called with a zero wait so a thread that has already left is reaped
   without a new wait.
4. `forget_picture()` is the wait-then-release step for everything tied to the picture and the NVIDIA feature.
   It takes `g_ngx_lock` for its whole body. It bumps `g_epoch`, calls `watcher_open_all_gates()`, and waits
   for the layer fence (snapshot from `layer_get()`), the plain fence (snapshot from `plain_get()`) and the
   main sent fence (`watcher_wait_all()`); each wait is up to 2000 ms. If any wait fails it logs once through
   `g_said_forget_wait` and returns false **before releasing anything**. Only after all waits succeed does it
   clear `g_queue_of_taken` (under `g_taken_lock`), call `g_warp.releaseFeature()`, reset the picture textures
   and look state, call `hold_hud_forget()`, and reset the before-picture arrays and markers.
5. `on_destroy_device(device)` is the ReShade callback that orchestrates a device's end:
   `finish_release_pending()`; `release_device_objects(native)` when `device` is not null (return on false);
   `forget_picture()` (return on false); `g_warp.releaseDevice()` under `g_ngx_lock`; clear the failures and
   `g_gave_up`; clear the device-bound big readout resource if it belongs to this device; under `g_lock`
   clear `g_game_depth`, `g_barrier_next` and `g_barrier_notes`; reset `g_depth_copy`,
   `g_depth_copy_like` and `g_last_sl_camera_us`.
6. `on_destroy_swapchain` ignores the add-on's own layer window (by `g_over_window`) and otherwise calls
   `forget_picture()` when `watcher_fence()` is not null, ignoring its result. A failed wait leaves the
   release pending for a later call. `on_init_swapchain` (also early-returning for the layer window) is not a
   release of device objects: it updates window, size, format and generation, resets the latency window and
   the depth-format log latches, and under `g_lock` retires the old game depth resource onto `g_retired` and
   clears the game depth record and barrier state.
7. `AddonUninit` clears the base cap target (`g_cap.target`), calls `sl1_shutdown()` and unregisters the
   add-on. It does not itself call `release_device_objects` or `forget_picture`. This assumes ReShade has
   already sent the device-destroy callbacks; that ordering is supplied by ReShade and was not verified here.
   `DllMain` initialises `g_lock`, `g_trace_lock` and `g_late_lock` once and pins the module (it is never
   unloaded).

### 4.2 `release_device_objects`: stages in order

Do not reorder these stages without proving the dependency the new order would create. The letters are in the
comments in the source.

History: Steps 2-17 below are kept as written when each extraction landed. They are the record of how the
modules came out of `framewarp.cpp`; where a later step moved the same code, the stage table and the rest of
this section after the history are authoritative. The closing sentence of Step 7 about line numbers at
`e5a1b24` has been removed, since this revision cites no line numbers.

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
used only by the look's codes pass) and the release stage order are unchanged.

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

| Stage | What happens | On failure |
|---|---|---|
| (0) | `over_thread_stop(retry ? 0 : stop_ms)`: stop the layer's thread and wait for it to leave. `stop_ms` is `OVER_STOP_MS`, or `g_over_test_stop_ms` when the test switch is on. On a retry the wait is zero so a thread that has since ended is reaped at once | Log once through `g_release_said_stage` (exchange 1), `release_mark_pending(native)`, return false |
| (a) | `watcher_stop(3000)`: set `g_watch_stop`, signal `g_sent_event`, wait up to 3000 ms for `g_watch_thread`, close and clear the thread handle | Log once through `g_release_said_stage` (exchange 2), `release_mark_pending(native)`, return false |
| (b) | `forget_picture()`: wait for the layer, plain and watcher fences, then release the picture and the NVIDIA feature | Log once through `g_release_said_stage` (exchange 3), `release_mark_pending(native)`, return false |
| (b2) | `depth_forget()`: under `g_lock` reset `g_depth[]`, clear `g_depth_like` and `g_depth_tag`, clear `g_retired`, set `frame.depth = -1` for all `g_frames`. Then `layer_forget()`: close and reset the layer list and allocator, let go of its upload buffer (`layer_let_own`), reset `g_over_queue`, `g_over_fence`, `g_over_sent = 0`, the open flag and `g_over_tried` | None (straight release) |
| (c) | `watcher_forget()`: under `WatcherHost::late_lock` reset `g_list`, `g_list_inside`, each `g_own[4]` (views, upload buffer and map, allocator, sent mark), `g_fence` and `g_gate`. After the lock: close and clear `g_done` and `g_sent_event`; clear `g_gate_at_us`, the 64-entry sent rings (`g_sent_at_us`, `g_sent_simulated_us`, `g_sent_gate`, `g_sent_kind`, `g_sent_slot`, `g_completed_us`, `g_warp_report`); set `g_sent = 0`, `g_sent_known = 0`, `g_gates = 0`, `g_watch_stop = false` | None |
| (d) | `release_pass_objects()`: `pass_forget()`, resetting the twelve pass signature/pipeline pairs (`Cover`, `Mask`, `Apart`, `Unhud`, `Stretch`, `Gate`, `GateCover`, `FullScene`, `LayerFullScene`, `Swap`, `PqScene`, `Last`) and the build state to `Untried` | None |
| (e) | `back_forget()`: reset the back-bridge group and build state | None |
| (f) | `smear_forget()`: reset the edge smear pass (signature, pipeline, picture, picture record, build state) | None |
| (g) | `hold_forget()`: `hold_hud_forget()`, clear the hold build state, reset the hold signature and pipeline | None |
| (h) | `plain_forget()`: reset the plain layer list, four allocators/views and sent marks, fence, counters and build state | None |
| (i) | `bare_forget()`: reset the bare-HUD list, eight allocators/views and sent marks, fence, wait event, two pictures and their record, counters, failed and wanted flags | None |
| (j) | `hudlook_forget()`: clear the pipeline map under `g_hudlook_lock` (the lists and draws go at the next look's start) | None |
| (k) | `cal_forget_all()`: reset the picture-measured turn calibration | None |
| (l) | `device_forget(native)`: release the device record (`g_list_device`, `g_game_device`, `g_device`) if it is this device | None |
| (m) | One log line, naming the released groups; `g_release_said_stage = 0`; `g_release_pending.store(false, release)`; `g_release_device.Reset()`; return true | None |

The early gate at the top of `release_device_objects` deserves its own note: if a release is already pending for
a **different** device, it logs and returns false without touching this device. It will be retried later
through `finish_release_pending`. If the device is unknown (not in the device record and not equal to
`g_release_device`), it logs and returns false without doing anything. A null device reaches the same unknown
check and is left alone.

### 4.3 `forget_picture` order

Verified order at this commit:

1. Guard `g_ngx_lock` for the full call.
2. `g_epoch++` (invalidates pictures handed to the layer).
3. `watcher_open_all_gates()` (through `WatcherHost::late_lock`: lets the game's work waiting at the gate
   proceed so the waits can finish).
4. Wait for the layer fence from the `layer_get()` snapshot (with `fence_wait`, comparing against
   `watcher_done()`, up to 2000 ms), the plain fence from the `plain_get()` snapshot (same, up to 2000 ms),
   and the main sent fence through `watcher_wait_all()` (up to 2000 ms).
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
`release_device_objects` stage (b), `on_destroy_device` after the stage release, `on_destroy_swapchain` (when
`watcher_fence()` is not null, result ignored), and `watcher_remake` (through `WatcherHost::forget_picture`,
before the late-lock reset and before `watcher_objects` and `pass_heaps`); all rely on the "false means
nothing released" property.

### 4.4 Who creates and who releases each device-bound group

| Group | Made in | Let go in | Notes |
|---|---|---|---|
| Watcher core: `g_fence`, `g_gate`, `g_done`, `g_list` (+ `g_list_inside`), `g_own[4]` (views, upload buffer + map, allocator, sent mark), `g_sent_event`, `g_watch_thread` | `watcher_objects` (`src/watcher_state.cpp`) | Thread: `watcher_stop` stage (a). List, slots, fences, events and rings: `watcher_forget` stage (c). `watcher_remake` lets go only of the list and the `g_own` slots under `WatcherHost::late_lock`, then calls `watcher_objects` and `pass_heaps`; fences, events and the watcher stay | `watcher_objects` begins with `finish_release_pending()` (host) and takes the device through the host's device-list slot. `g_list` is created on `g_own[0].allocator`, closed immediately, and is at rest closed when stage (c) runs. `g_own[i]` is declared in `watcher_state.h` |
| Layer's own objects: layer queue (`g_over_queue`), layer fence (`g_over_fence`), layer list (`g_extra_list`), layer allocator (`g_extra_allocator`), layer upload buffer (`g_extra_own`), open/tried flags, sent marker | `layer_objects` (`src/layer_objects.cpp`); the upload buffer is made and let go through `layer_make_own` / `layer_let_own` in `framewarp.cpp` | `layer_forget` stage (b2) | The layer thread was stopped in stage (0), so its objects are safe to release here. The layer's thread, window, swap chain and pictures stay in `framewarp.cpp` and are let go by the thread as it leaves. `layer_objects` refuses while the bound `release_pending` or stop flag is set, or after a failed once-only try |
| Warp-slot descriptor heaps (`Own::views` for the four slots) | `pass_heaps` in `framewarp.cpp`, on `device_list()`, called by `pass_objects` and by `watcher_remake` | `watcher_forget` stage (c) under the host late lock, and `watcher_remake` under the host late lock before the remake | 64 descriptors per slot (`warp_views::heap_size`); every dispatch site has its own named range. See Section 4.7 |
| `g_warp` (NVIDIA runtime feature and device) | `g_warp.init` lazily under `g_ngx_lock` in `warp_at_present`, and `g_warp.evaluate` under `g_ngx_lock` | Feature: `forget_picture()` step 7. Device: `on_destroy_device` under `g_ngx_lock` | `forget_picture` waits for the card before `releaseFeature`; `releaseDevice` happens only after both `release_device_objects` and `forget_picture` succeed |
| Picture and warp textures/state: `g_colour`, `g_output`, `g_cover`, `g_fg_*` (`g_fg_apart`, `g_fg_cover`, `g_fg_layer`, `g_fg_scene`, `g_fg_like`, `g_fg_apart_of`), `g_depth_copy`, `g_codes`, `g_look`, before-picture arrays, `g_cover_gate`, `g_scene_full`, `g_frozen`, markers | Present and HUD paths under `g_lock` / `g_late_lock`, and `forget_picture`'s own reset | `forget_picture()` steps 8-10; `g_depth_copy` and `g_depth_copy_like` are also reset in `on_destroy_device` | `g_epoch` guards the layer's taken pictures. Stage (b2) separately clears the per-frame depth copies kept in `g_frames`, `g_depth` and `g_retired`, because those are kept by size/format |
| Game depth record: `g_game_depth`, `g_barrier_next`, `g_barrier_notes` | Present / game-depth path under `g_lock` | `on_destroy_device` under `g_lock`; `on_init_swapchain` under `g_lock` retires the old resource to `g_retired` and clears the record | Not released through `release_device_objects`; it is a plain record with ComPtr members. Old retired resources leave when the present count passes their entry (the `remove_if` lambda in `warp_at_present`) |
| Game depth copies (`src/depth_copies.cpp`): three copied textures, `g_depth_like`, `g_depth_tag`, `g_depth_copies`; also clears the host's retired list and frame depth markers | `depth_copy` on the game's list through the host's device (the caller holds `g_lock`); tag set by `on_evaluate_feature` / `sl1_evaluate` via `depth_set_tag` | `depth_forget` stage (b2) under `g_lock` | Old copies are retired through the host's `retire_texture` before remake; `depth_forget` clears `g_retired` and every frame's depth marker through `DepthHost`. `depth_get` is the read accessor |
| Twelve shared compute passes (`src/passes.cpp`): signature/pipeline pairs and build state | Lazily in the pass-building paths through `pass_objects` (then `pass_heaps`) | `release_pass_objects` -> `pass_forget` stage (d) | Private state; other code uses `pass_get`, `pass_build_state`, `pass_compile`, `pass_objects`, `pass_forget`. If a pass is added, add it to `PassId`, stage (d) and this table; do not rely on a ComPtr destructor at process exit |
| Back bridge (`src/back_bridge.cpp`): shader, root signatures, pipelines, view heaps, render-target heap and build state | `back_objects` through `BackBridgeHost` | `back_forget` stage (e) | Private state; other code uses `back_get` and `back_build_state`. `bgra_format`, `picture_format` and the present paths stay in `framewarp.cpp` |
| Edge smear (`src/smear.cpp`): shader, root signature, pipeline, picture, picture record and build state | `smear_objects` / `smear_edge` through `SmearHost` | `smear_forget` stage (f) | Old picture retired through the host's `retire_texture`; resize and old-picture retirement are covered by the WARP lifecycle test in `tests/device_lifecycle_tests.h` |
| HUD-hold fallback (`src/hold.cpp`): frame-before picture, three masks and their record, signature, pipeline, build state | `hold_objects` / `hold_hud_frame` through `HoldHost` | Pass objects: `hold_forget` stage (g). Pictures: `hold_hud_forget` step 9 of `forget_picture` and again at the top of `hold_forget` | `hold_hud_forget` is called from both places. Old pictures are retired through the host's `retire_texture` |
| Plain layer (`src/plain_layer.cpp`): list, four slots (allocators, view heaps, sent marks), fence, counters, build state | `plain_objects` / `take_plain` through `PlainHost` | `plain_forget` stage (h) | Old pictures retired through the host's `retire_texture`; `plain_get` is the snapshot accessor; `plain_taken` in `framewarp.cpp` builds the `Taken` record and pushes under `g_taken_lock` |
| Bare-HUD experiment (`src/bare_hud.cpp`): list, eight slots (allocators, view heaps, sent marks), fence, wait event, `g_bare_in` / `g_bare_out`, size/format record, wanted/failed flags and counters | `bare_objects` / `bare_draw` through `BareHost` | `bare_forget` stage (i) | `bare_wanted`, `bare_set_wanted`, `bare_shown_tag`, `bare_note_shown`, `bare_note_missed`, `bare_take_counts` are the accessors; the HUD-last decision and its settings stay in `framewarp.cpp` |
| HUD-look diagnostic (`src/hud_look.cpp`): pipeline map, list state, collected draws/copies, look state, counters | Lazily in the ReShade handlers during a look, started by `hudlook_enable` / `hudlook_present` | `hudlook_forget` stage (j): pipeline map only. Lists and draws go at the next look's start | No device GPU objects of its own. All map/list state is under `g_hudlook_lock`; `g_hudlook` is the atomic look state; `hudlook_write` calls the host's `hudlook_trigger_done` while holding the lock |
| Calibration (`src/calibration.cpp`): picture-measured turn state and pending measurements | Picture-measured turn code, lazily | `cal_forget_all` stage (k) | Reaches the add-on's device, fence, auto switch, turn value, clock and barrier helper through `CalibrationHost`, bound in `AddonInit` and `install_test_host`; host atomics are read through bound pointers |
| Device records (`src/device_record.cpp`): `g_list_device`, `g_game_device`, `g_device` | During init / first sight of the device (`device_game_from_queue`, `device_game_from_list`, `device_list_take`) | `device_forget` stage (l), only if they equal this device | Getter functions are lock-free snapshots/borrows; the three operating mutators take `g_lock` through `DeviceHost::lock`. `g_release_device` is reset in stage (m) |
| Big readout (`g_big_device`, `g_big_texture`, `g_big_view`) | `draw_big` lazily through ReShade's device | `on_destroy_device` if `device == g_big_device` | Not part of `release_device_objects`; cleared after the release succeeds. The GDI atlas behind it (`g_big`, built by `big_ready` via `g_big_once`) is process-lifetime and not device-bound |

Process-lifetime or not-per-device state:

- `mouse_thread` and its hidden window (started once at `AddonInit`) are not stopped by `release_device_objects`
  or `on_destroy_device`. `AddonUninit` does not stop them either in the code read.
- The base FPS cap's atomics live in `g_cap` (see `src/base_cap.h`); `AddonInit` / `AddonUninit` set
  `g_cap.target`, and `on_present_inner` uses `g_cap.pace` in the no-marker game path. The cap is not a
  device-bound object.
- `g_big_once` / `big_ready` and the GDI atlas `g_big` are process-lifetime. `sl1_shutdown` in `AddonUninit`
  removes the Streamline 1.x hooks; the next `AddonInit` puts them back through its poll.
- `g_hudlook_lock` and `camera_lock` are static mutexes that outlive every device; their state is not a
  device-bound object and is cleared by their own code (or is process-lifetime matcher state).

### 4.5 Rules for changing teardown

- Do not reorder stages (0)-(m) without showing why every earlier stage is not a precondition for the later
  one. The load-bearing order is: stop threads (0, a); wait for the card and release the picture (b); release
  depth copies and the layer's own objects (b2); release the watcher-read state and late-warp objects under
  `WatcherHost::late_lock` (c); release the remaining device objects (d)-(l); only then clear the pending
  flag (m).
- A new device-bound object must have exactly one release site in `release_device_objects` (or in
  `forget_picture` if it belongs to the picture, or in `on_destroy_device` if it is device-record-only) before
  stage (m). Put the storage in its module with a `*_forget` helper, call that helper from the stage, and add
  it to the table above.
- Any creator that can run while a release is pending must either call `finish_release_pending()` first or
  check `g_release_pending` and refuse, as `watcher_objects`, `watcher_remake`, `over_thread_start` and
  `layer_objects` do. A module that receives the pending flag through a host pointer must read it before
  making any device object.
- Do not move a `Reset()`, `releaseFeature()`, `releaseDevice()` or `CloseHandle()` above the wait that proves
  the card or thread is done with it.
- Keep the three waits in `forget_picture` ahead of every release. A failed wait must release nothing and leave
  the retry path working.
- Stage (0) and stage (a) must leave the thread handles and flags in their pending shape on timeout, so that a
  later call can reap them. Do not clear `g_over_stop` or `g_watch_stop` on failure; `g_watch_stop` is cleared
  by `watcher_forget` after the watcher has left, and `g_over_stop` by `over_thread_stop` after the join.
- The HUD-look pipeline map must be cleared under `g_hudlook_lock`. `g_own` and the host late-locked watcher
  state must be cleared under `WatcherHost::late_lock` in `watcher_forget` / `watcher_remake`, after the
  watcher has left and the gate is closed.
- The twelve-pass list, the module-owned passes and pictures (back bridge, smear, hold, plain, bare HUD) and
  the calibration state are device-bound GPU objects or records even though they are stored behind module
  statics or private `ComPtr`s. Process exit is not their release point.
- Every new dispatch site on `Own::views` needs its own named `warp_views` range (Section 4.7). Do not pass a
  numeric offset, and do not reuse a range that another dispatch in the same command list may write again.

### 4.6 Uncertain in teardown

- ReShade's ordering of `on_destroy_device`, `on_destroy_swapchain` and `AddonUninit` is assumed, not verified
  here. `AddonUninit` does not perform device release itself.
- The release retry path can be entered from a present (`warp_at_present`) as well as from device callbacks.
  The code is written for that, but no concurrency test of simultaneous retries was part of this audit.
  `g_release_device` is a `ComPtr` written without a lock in `release_mark_pending` and reset in stage (m); the
  code relies on stage (0)-(b) failure gating and the pending flag to keep that safe. Do not add a second
  writer without checking that argument. The WARP lifecycle test exercises the failed-drain and retry path on
  one thread; that is logic coverage, not a concurrency proof.
- `g_over_test_stop_ms` (test-only) changes the stage (0) wait. Its lifetime and who writes it were not
  audited; treat it as test-only state.
- `mouse_thread`'s hidden window and thread are process-lifetime. Whether Windows always runs the mouse window
  teardown or whether process exit handles it was not audited.
- The WARP lifecycle tests build and release the real modules on a software device, including the smear
  picture's resize and old-picture retirement. They do not exercise a real driver, a real swap chain, the
  game's own command lists, or a present racing a device destruction. Real-game validation is separate and
  still requires a run log; do not treat a passing offline suite as in-game proof.
- Module growth moves code and state behind host bindings. If a future module caches a device pointer,
  heap pointer or `Own` reference across calls, the binding's lifetime and lock assumption must be added here;
  the current audit only covers pointers read inside the host call.

### 4.7 Descriptor ranges on the warp-slot heaps (`Own::views`)

D3D12 descriptor tables name live heap memory: the table is not a snapshot taken at `Dispatch`. If a later
dispatch in the same command list rewrites the descriptors an earlier dispatch used, the earlier dispatch
reads the new contents when the card executes it. A command list can hold several of the add-on's dispatches,
so a shared low-index region was a correctness bug even though the shaders and root signatures were right.

`src/descriptor_layout.h` (namespace `warp_views`) now holds the layout. Every dispatch site on a slot's
`Own::views` heap has a permanent, non-overlapping range; the heap is 64 descriptors (`heap_size`). The ranges
are:

| Range | Descriptors | Dispatch site | Contents (from the header comments) |
|---|---|---|---|
| `cover` | 0..2 (3) | `work_out_cover` | shown, scene, into |
| `mask` | 3..4 (2) | `work_out_mask` | depth, into |
| `fg_apart` | 5..7 (3) | `two_into_one` call for the frame-generation apart picture | colour, scene, into |
| `fg_cover` | 8..10 (3) | `two_into_one` call for the frame-generation cover | colour, scene, into |
| `fg_unhud` | 11..13 (3) | `two_into_one` call for the frame-generation unhud picture | colour, apart, scene |
| `codes_fill` | 14..16 (3) | `two_into_one` call for the look's codes | look, look, into |
| `look` | 17..23 (7) | `rebuild` | six reads, into |
| `swap_scene` | 24..27 (4) | `three_into_one` call for the swap/pq scene | colour, scene, layer, into |
| `hold` | 28..31 (4) | `hold_hud_frame` (`src/hold.cpp`) | colour, previous, into (one spare) |
| `smear` | 32..35 (4) | `smear_edge` (`src/smear.cpp`) | picture, cover, into (one spare) |
| `stretch` | 36..37 (2) | `stretch_into` | picture, into |
| `cover_gate` | 38..40 (3) | `work_out_stretched` | shown, held, into |
| `gate_cover` | 41..44 (4) | `work_out_stretched` | shown, scene, gate cover, into |
| `full_scene` | 45..48 (4) | `work_out_stretched` | shown, scene, cover, into |
| `layer_full_scene` | 49..53 (5) | `work_out_stretched` | shown, scene, cover, layer, into |

The table is `all[]`. `end`, `within`, `overlaps`, `all_within` and `any_overlap` are `constexpr`, and two
`static_assert`s reject any range that is empty or reaches past `heap_size`, and any two ranges that overlap.
Descriptors 54..63 are unused headroom.

How it is wired and bounded:

- `pass_heaps()` makes one `Own::views` heap per slot on `device_list()` with `NumDescriptors =
  warp_views::heap_size`; `pass_objects` calls it through `PassHost::make_heaps`, and `watcher_remake` calls
  it after remaking the good state. `watcher_forget` and `watcher_remake` reset `Own::views` with the other
  `Own` members under `WatcherHost::late_lock`.
- A slot's heap is not used again until the card has finished the command list that names it, so a range may
  repeat from slot to slot; it must not repeat within one list as a write after an earlier read.
- Every dispatch site passes its named range's `first` (or a direct `constexpr` range constant) into its
  helper and computes both the CPU write handle and the GPU table start from that same offset. The only
  numeric offsets on `Own::views` left in the source are the generic helpers' `first` parameters and the
  offline tests' private heaps. `hold.cpp` and `smear.cpp` use `warp_views::hold` and `warp_views::smear`.
- The plain layer's view heaps (2 descriptors), the bare-HUD experiment's private view heaps (4 descriptors),
  the back bridge's own heaps, the pass modules' private heaps and the tests' heaps are different heaps and are
  not governed by this table. They do not share descriptor memory with `Own::views`.
- The checks cannot see a numeric offset passed directly to a generic helper, a range reused by a new
  dispatch site, or a write that happens later in the same list under a different name. Those remain review
  rules: when a pass needs descriptors, add a new entry to `warp_views`, append it to `all[]`, keep both
  `static_assert`s passing and raise `heap_size` only as a deliberate layout change. Do not reuse another
  entry's slots.
- Shader text, root-signature layouts and the descriptor-table root parameters were not changed by the
  layout fix; only the offsets used when writing views and binding tables changed.

## 5. Section map of `src/framewarp.cpp`

The file's own banner comments at this commit, in order, for orientation. Titles are stable; line numbers
were removed.

| # | Section |
|---|---|
| 1 | Streamline's structures (2.x layout) |
| 2 | Streamline 1.x's structures |
| 3 | Time, log, trace |
| 4 | The mouse, as the game reads it |
| 5 | The mouse, as it arrives |
| 6 | A record of the mouse and the frames |
| 7 | The pad, for the record |
| 8 | What is known of each frame |
| 9 | How far a mouse count turns the camera, measured |
| 10 | The frame's depth, copied |
| 11 | The picture without the HUD, and the HUD |
| 12 | The HUD, laid on last (Cyberpunk 2077, under frame generation) |
| 13 | The HUD's cover, from the game's own step (Cyberpunk 2077) |
| 14 | Depth and camera from a game that does not go through Streamline |
| 15 | A few frames' steps, in the order they are recorded |
| 16 | The game's calls into Streamline |
| 17 | Drawing ahead |
| 18 | The game's own look code (Cyberpunk 2077) |
| 19 | The stick |
| 20 | The cameras of the game's rendering planes (Cyberpunk 2077) |
| 21 | Streamline 1.x: what the add-on's hooks in `sl1hook.cpp` hand over |
| 22 | Import table entries |
| 23 | The warp, at the present |
| 24 | The bridge's formats |
| 25 | A look at the warp itself |
| 26 | Frames of the add-on's own, between the game's |
| 27 | The HUD, laid on last: at the present |
| 28 | A look at how the game presents |
| 29 | A look at how the game draws its HUD |
| 30 | What the screens show |
| 31 | The add-on |

Several sections still own pieces that their extracted modules now execute (for example section 10 names the
depth copies, section 13 the HUD cover pass, section 24 the bridge formats). Follow the module named in the
tables above for storage and release; the banner marks where the add-on's call site or shared helper lives.

## 6. Keeping this file true

- When a change adds, removes or moves a lock, an atomic publication pair, a thread, a device-bound object, a
  descriptor range on `Own::views`, or a host binding that carries a lock or atomic pointer, update this file
  in the same change. A stale ownership note is worse than none.
- Cite module, function, lock and object names, not line numbers. The header's commit is the verification
  point; re-run the lock scan (matching, overlap, call-following through host bindings, cycle check) and update
  the commit and date when re-verifying, rather than editing edges by hand.
- Every new lock edge must either fit the existing order (outer before inner) or come with a new graph and a
  reason. If a callee starts taking a lock it did not take before, or a module host binding starts pointing at
  a different lock, its callers' edges change even though the callers' text did not.
- Any change to `release_device_objects` stage order, `forget_picture` wait order, or the pending-release
  contract must be checked against Section 4 and called out in the commit message. A new device-bound group
  needs its release helper, its stage and its row in Section 4.4.
- Any new dispatch on a slot's `Own::views` heap needs an entry in `src/descriptor_layout.h` and its
  `all[]` list, with both `static_assert`s kept. The compile-time checks cover only declared ranges; the
  one-range-per-dispatch-site and no-later-rewrite rules are still review rules (Section 4.7).
- Offline and WARP tests prove logic on a software device. Never record in-game validation in this file or
  claim it in a change without a real game run log showing the result; keep that confirmation separate.
- Keep this file and changed source ASCII.
