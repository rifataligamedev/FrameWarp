#pragma once
// Session diagnostics recorder: the record of what a play session was like (docs/plan-session-diagnostics.md,
// revision 3). Plain C++ (DXGI only for the video memory samples; no ReShade types). It owns the record format,
// the bounded lock-free ring and its drop accounting, the writer thread, the session files, the window
// statistics, the percentiles, the expected and rolling observed beat, the incident ring and snapshots, and the
// marker poller.
//
// Producers (the present hook, the layer thread, the logging path, the marker poller) only fill a compact
// fixed-size record and hand it to the ring; they never format, allocate, sort or touch a file. The writer
// thread is the only code that writes the session files. With no session active every hook is a branch on one
// cached flag and nothing else.
//
// The offline tests (tests/session_record_tests.h) drive the writer directly with synthetic records
// (writer_open, Writer::consume, Writer::advance, Writer::finish) and push a Ring from two threads, so no test
// depends on thread timing, a GPU or the game.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <windows.h>

namespace session_record
{

// Who enqueued a record: drop counts and enqueue cost are kept per producer.
enum Producer : uint8_t
{
	producer_present = 0,   // the game's present hook
	producer_layer,         // the add-on's own layer thread
	producer_logging,       // a say() line
	producer_poller,        // the marker poller aside from the mark itself
	producer_marker,        // a marker press
	producer_count
};

// Outcome codes by category (see "Outcomes and reason codes" in the plan).
enum Outcome : uint16_t
{
	// Routine, not handed over by design: counted per window, no event line.
	out_same_aim = 0,       // the aim has not changed since the picture already shown
	out_no_take,            // nothing taken to draw
	out_not_shown,          // drawn for the test but not meant to be shown
	out_slot_passed,        // the waitable chain's frame-latency wait returned not ready
	out_card_busy,          // the card was still on the previous picture after the 4 ms wait
	out_taken_replaced,     // an undrawn taken picture was replaced by a newer one
	out_taken_trimmed,      // the taken queue was trimmed past 8 entries
	out_taken_stale,        // a taken picture was discarded because its epoch is no longer current
	// Handed over, degraded (the warp evaluation failed; counted from the hand-over record).
	out_warp_eval_failed,
	// State changes: written once when the state begins; detail is the sub-reason or the HRESULT.
	out_not_eligible,       // the layer is not allowed over the game (detail: NotEligibleReason)
	out_no_recent_picture,  // nothing taken for 150 ms
	out_objects_unavailable,// the layer's objects or screen could not be made (retried)
	// Failures: event line and incident; value is the HRESULT where one exists.
	out_reset_list,
	out_close_list,
	out_present_failed,
	out_objects_failed,
	out_count
};

// Why the layer is not allowed over the game, for out_not_eligible, and why the objects failed.
enum NotEligibleReason : uint32_t
{
	eligible_ok = 0,
	eligible_off,             // Frame Warp is off (F10)
	eligible_gave_up,
	eligible_menu_open,       // ReShade's menu is open
	eligible_no_game_window,  // the game's window is not known yet
	eligible_not_foreground,
	eligible_minimised,
	eligible_extra_fps_zero,  // ExtraFps is 0
	eligible_breaker,         // another mod hooks the game's presenting: extra frames off
	eligible_generating,      // the game asked Streamline for frame generation
	eligible_paused,          // looking (freeze, zoom or black) or the test
	eligible_fallback_untrusted,
	eligible_screen_failed,   // the layer's own swap chain gave up
	eligible_no_layer_object  // the layer's queue/list is not there (or being remade)
};

// Lifecycle causes (state-change events, not attempts).
enum Lifecycle : uint16_t
{
	life_epoch = 0,          // forget_picture: the picture set was let go of; value is the new epoch
	life_gen_device,         // the card's device was taken anew
	life_gen_swapchain,      // the game's swap chain was made or resized
	life_gen_layer_screen,   // the layer's own screen was made anew
	life_gen_stats_failed,   // the layer's screen only: a make failed
	life_count
};

enum FenceState : uint16_t
{
	fence_done = 0,   // the layer fence showed the picture's command list done
	fence_timeout,    // patience ran out
	fence_setup       // SetEventOnCompletion failed: the wait could not be set up
};

// The source of a timeline row: the letter in the CSV's src column.
enum Src : uint16_t
{
	src_game = 0,      // G: game present request, layer not on top
	src_layer,         // L: layer picture on a new game frame
	src_aim,           // A: layer picture for a newer aim between game frames
	src_beneath,       // g: game present request while the layer is on top (goes beneath)
	src_count
};

enum Kind : uint16_t
{
	kind_none = 0,
	kind_present_enter,  // the game's present callback was entered
	kind_hand_over,      // a timeline row (src in code; a layer row waits for its fence record)
	kind_fence,          // the layer thread's fence wait outcome for the picture last handed over
	kind_outcome,        // an outcome code (code; detail in a; HRESULT in value)
	kind_text,           // a finished say() line (text)
	kind_lifecycle,      // code is the Lifecycle cause, value the new epoch or generation
	kind_finish_present, // ReShade's finish_present returned for the game's chain
	kind_layer_stats,    // the layer chain's GetFrameStatistics read
	kind_game_stats,     // the game chain's GetFrameStatistics read
	kind_marker          // the marker key was pressed (value: the poll interval before the stamp)
};

// Hand-over record flags (Record::flags).
enum : uint32_t
{
	flag_over = 1,        // the layer is on top at this hand-over
	flag_degraded = 2,    // layer picture: the warp evaluation failed (handed over as the game made it)
	flag_late_known = 4,  // late_us is the offset from the refresh boundary the hand-over was for
	flag_held = 8,        // game present: the present was held back for the layer's work
	flag_cap_hit = 16,    // game present: the hold-back's 50 ms cap was hit
	flag_stats_valid = 32, // stats record: the read succeeded
	flag_text_truncated = 64 // text record: the logged line was longer than kTextMax - 1
};

static constexpr size_t kTextMax = 512;      // a logged line's fixed text record (longer lines are truncated)
static constexpr size_t kRingCapacity = 8192; // the ring's records

// One record. Compact and fixed-size: no allocation, no formatting. The ring copies it whole into its cell and
// stamps seq with the claimed queue position.
struct Record
{
	uint64_t stamp_us = 0; // producer timestamp, the add-on's clock (microseconds)
	uint64_t seq = 0;      // queue position (claimed in the ring; sequence order is the writer's order)
	uint64_t fence = 0;    // layer fence value (fence record); unused elsewhere
	uint64_t value = 0;    // kind specific: HRESULT (outcome), counts (stats), late_us or refresh period...
	uint64_t value2 = 0;   // kind specific
	uint64_t value3 = 0;   // kind specific
	uint32_t frame = 0, take = 0, pic = 0, epoch = 0, gen = 0, mark = 0;
	uint16_t kind = kind_none;
	uint16_t code = 0;     // Outcome, Lifecycle cause, FenceState or Src
	uint32_t flags = 0;
	uint32_t a = 0, b = 0, c = 0;
	char text[kTextMax] = {};
};

// Bounded lock-free multi-producer, single-consumer ring: the classic per-cell sequence scheme. A producer
// claims a position with an atomic compare-and-exchange and writes its record into that cell; the sequence
// number is the claimed position, assigned at that serialization point, so sequence order is exactly the
// writer's order. The ring never blocks a producer: a full ring fails the claim at once.
class Ring
{
public:
	explicit Ring(size_t capacity = kRingCapacity);
	~Ring();
	Ring(const Ring &) = delete;
	Ring &operator=(const Ring &) = delete;
	// False when the ring is full (the record is dropped). On success record.seq is the claimed position.
	bool push(Record &record);
	// False when the ring is empty. Records come out in sequence order.
	bool pop(Record &record);
	// Pops without copying the text (for callers that only need the small part; same as pop otherwise).
	size_t capacity() const { return capacity_; }
private:
	struct Cell
	{
		std::atomic<size_t> seq;
		Record record;
	};
	Cell *cells_ = nullptr;
	size_t capacity_ = 0;
	size_t mask_ = 0;
	std::atomic<size_t> enqueue_pos_{0};
	std::atomic<size_t> dequeue_pos_{0};
};

// The producer side of one session: the ring, per-producer drop counts and enqueue cost (measured with QPC
// around the push, so the cost includes the measurement itself).
class Recorder
{
public:
	explicit Recorder(size_t capacity = kRingCapacity);
	// Never blocks. Returns false when the record was dropped (the ring was full); seq is assigned on success.
	bool enqueue(Producer producer, Record &record);
	// Consumer side: one record, false when the ring is empty.
	bool pop(Record &record);
	uint64_t drops(Producer producer) const { return drops_[producer].load(std::memory_order_relaxed); }
	uint64_t total_drops() const;
	// Enqueue cost since the last call, per producer (nanoseconds): sum, count, worst.
	void take_cost(uint64_t (&sum_ns)[producer_count], uint64_t (&count)[producer_count], uint64_t (&worst_ns)[producer_count]);
	// Clears the drop and cost counters (at session start).
	void reset_counts();
	Ring &ring() { return ring_; }
private:
	Ring ring_;
	std::atomic<uint64_t> drops_[producer_count];
	std::atomic<uint64_t> cost_sum_ns_[producer_count];
	std::atomic<uint64_t> cost_count_[producer_count];
	std::atomic<uint64_t> cost_worst_ns_[producer_count];
};

// Run configuration: written in the timeline's header and the report.
struct Config
{
	wchar_t folder[1024] = L"";           // where the run's files go (created when missing)
	uint64_t (*clock)() = nullptr;        // the add-on's clock (microseconds); never null while a session runs
	void (*log)(const char *text) = nullptr; // the host log for the writer's own lines (null: events file only)
	bool (*adapter)(LUID &luid) = nullptr;   // the adapter of the device in use (null: no video memory samples)
	char build[48] = "";                  // build name, for the header
	uint32_t width = 0, height = 0;
	int extra_fps = 0;                    // ExtraFps as set
	int base_fps_limit_x100 = 0;          // BaseFpsLimit as set, in hundredths of a frame a second
	int input_delay_ms = 0;               // InputDelay as set
	bool base_fps_cap = false;            // BaseFpsCap as set
	bool waitable_layer = false;          // the layer's swap chain is waitable at session start
	bool poll_marker_key = true;          // start the F9 marker poller
	bool system_samples = true;           // DWM refresh counter and video memory samples (off in the tests)
	uint32_t max_incidents = 20;
	uint32_t max_runs_kept = 20;
};

// A layer picture handed over to the screen (the layer thread's own timestamps and counters).
struct LayerHandOver
{
	uint64_t at = 0;          // just before the layer's Present call (the hand-over stamp)
	uint16_t src = src_layer; // src_layer (new game frame) or src_aim (newer aim between game frames)
	uint32_t pic = 0, take = 0, frame = 0, epoch = 0;
	bool degraded = false;    // the warp evaluation failed; handed over as the game made it
	bool late_known = false;  // late_us is the offset from the refresh boundary it was for
	uint64_t late_us = 0;
	uint64_t refresh_us = 0;  // refresh period in use (0: unknown)
	uint32_t pace = 0;        // refreshes per picture (0: unknown)
	uint64_t wait_us = 0;     // the layer thread's wait for the card to finish the picture before
	uint64_t age_us = 0;      // age of the game frame the picture was drawn from
	uint64_t work_us = 0;     // the layer thread's work for this picture (to the hand-over)
};

// Cost and drop counters a window line prints (taken from the Recorder at each window boundary).
struct WindowCost
{
	uint64_t sum_ns[producer_count] = {}, count[producer_count] = {}, worst_ns[producer_count] = {}, drops[producer_count] = {};
};

// The whole session's files and statistics. Not thread-safe: one thread (the writer thread, or a test) uses
// it. writer_open makes the folder, prunes old run sets, makes the run's files and writes their headers.
class Writer
{
public:
	virtual ~Writer() {}
	// One record from the ring, in sequence order.
	virtual void consume(const Record &record) = 0;
	// Time has passed (the add-on's clock): close elapsed 5 s windows, flush a stale pending row, sample video
	// memory, close an incident's 5 s tail.
	virtual void advance(uint64_t now) = 0;
	// The session is over: flush, close the last window, write the final report, close the files.
	virtual void finish(uint64_t now) = 0;
	virtual const std::wstring &run_id() const = 0;
	virtual const std::wstring &frames_path() const = 0;
	virtual const std::wstring &events_path() const = 0;
	virtual const std::wstring &report_path() const = 0;
	virtual uint32_t incidents_opened() const = 0;
};

// Makes a session's writer (files created, headers written). Null on failure, with a short reason in *error.
// cost may be null (the tests); otherwise its counters are taken at each window boundary for the card line.
std::unique_ptr<Writer> writer_open(const Config &config, uint64_t now, std::string *error, Recorder *cost);

// --- The add-on's hooks: no-ops while no session is active ----------------------------------------------

bool active();
uint32_t mark();        // the number of the most recent marker (0 before the first)
uint32_t generation();  // the current device / swap-chain generation
uint32_t next_pic();    // a new layer picture id (also becomes pic_now() on this thread)
uint32_t pic_now();     // the layer picture id last assigned on this thread

// Copies a finished say() line into a text record (truncated to kTextMax - 1, counted in the report).
void log_line(const char *text);
void present_enter(uint64_t at, uint32_t frame, bool over, uint32_t epoch);
void present_return(uint64_t at, uint32_t frame, bool over, uint32_t epoch, uint64_t wait_us, bool held, bool cap_hit, uint64_t age_us,
	uint64_t late_us, bool late_known);
void finish_present(uint64_t at);
void hand_over_layer(const LayerHandOver &hand_over);
void layer_fence(uint64_t at, uint32_t pic, uint64_t fence, FenceState state, bool shown, uint64_t submit_fence_us, uint64_t hand_fence_us);
// frame, take, pic, epoch, fence: the ids the outcome is about; detail: sub-reason or old epoch; value: HRESULT
// or the count cleared (not eligible: the taken queue cleared).
void outcome(Outcome code, uint32_t frame, uint32_t take, uint32_t pic, uint32_t epoch, uint64_t fence, uint32_t detail, uint64_t value);
void lifecycle_epoch(uint32_t new_epoch);
uint32_t lifecycle_gen(Lifecycle cause, uint64_t detail = 0);   // bumps the generation, enqueues the event, returns the new value
void layer_stats(bool valid, uint64_t presents, uint64_t present_refresh, uint64_t sync);
void game_stats(bool valid, uint64_t presents, uint64_t present_refresh, uint64_t sync);

// Starts a session (true when active). The switch file is the caller's business.
bool start(const Config &config);
// Ends the session: drains the ring, writes the final report (including the last partial window), closes the
// files, stops the threads. The add-on calls it from AddonUninit when ReShade unloads it; a hard exit loses at
// most the current window because the files are flushed at each window boundary.
void stop();

} // namespace session_record
