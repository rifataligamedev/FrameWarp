#pragma once
// The warp's own working objects at the present (the core watcher/list/fence group): the command list and its
// four slots (Own: allocators, upload buffers, view heaps and sent marks), the fence the queue signals and the
// gate fence the card waits on, the watcher thread that re-aims each warp at the gate and times the card's
// completion, the events the watcher and the waits use, the rings the watcher reads and the counters for the
// log. (The warp passes themselves, the aim at the present and the release coordinator stay in framewarp.cpp.)
//
// The storage is private. Other code reads the objects through watcher_get, the own slots through watcher_own and
// the rings through watcher_rings; the present path builds the slots with watcher_objects and watcher_remake,
// resets and closes the list with watcher_reset_slot and watcher_close_list, hands the gated list over with
// watcher_run_gate, signals a plain present with watcher_signal_present and tells the watcher with watcher_notice,
// catches the list ReShade makes with watcher_made_command_list, waits with watcher_wait, watcher_wait_all and
// watcher_finished, opens the gate with watcher_open_all_gates and watcher_open_stale_gates, reads completion
// with watcher_card_done and watcher_behind, takes the log's counters with watcher_take_counters and lets things
// go with watcher_stop (release stage (a)) and watcher_forget (release stage (c)). The module reaches the add-on
// through WatcherHost: the late lock, the clock, the card's and list's devices, the card wait, the gate's
// aim-again helper, the release-pending finish, forget_picture, the pass heaps, the layer thread's start, the
// device-list take and the counters the watcher updates (reach, lag, game delay and the on-screen times);
// framewarp.cpp binds it in AddonInit (and the offline camera test binds it in install_test_host).

#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <atomic>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstring>
#include "axes.h"
#include "camera_profiles.h"

// One warp's own things: there are four, used in turn.
struct Own
{
	views::Pose profile = {};
	Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
	uint64_t sent = 0;
	// The two cameras as NVIDIA's runtime reads them when the card runs the
	// warp (Latewarp.MatrixBuffer), and what it takes to write them once more
	// at that moment, with the mouse as it is then. (Under g_late_lock.)
	Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
	float *map = nullptr;
	Axes axes = {};
	float view_to_clip[16] = {};
	double per_count[2] = {};
	int64_t base[2] = {};
	// The camera the picture was drawn with, if that is not axes (a picture frame generation made: see g_fg_test),
	// and how much earlier than now the mouse is read for it.
	Axes rendered = {};
	uint64_t earlier_us = 0, floor_us = 0;
	// The aimed camera's projection (wider than the drawn one's when the view is zoomed out), and whether the
	// picture is a frozen one: its camera may then stand any distance from where it was drawn.
	float clip_aimed[16] = {};
	bool any_distance = false;
	// The report the game drew the frame from.
	uint64_t took = 0;
	// (again_reads: a game that hands over no camera whose mouse is read as the game reads it; the aim again at the
	// gate compares the newest count read with base, the count the frame was drawn from.)
	bool again = false, again_mouse = false, again_reads = false, moving = false;
	// (again_reads: the number of mouse reads the frame's own sums are of: the input delay never looks further back.)
	uint64_t again_floor = 0;
	// The stick: whether it is read again when the card gets to the warp; the sum in the frame's camera; what it
	// had turned by at the present; and the time the picture's camera is of.
	bool stick = false;
	double stick_base[2] = {}, stick_was[2] = {};
	uint64_t stick_floor_us = 0;
	uint64_t handed_us = 0, aimed_us = 0;
	// When the game handed over the camera of the frame (0: not known, or not a frame of the game's own).
	uint64_t camera_us = 0;
	// The turn as it was at the present, and when its frame was simulated.
	double turn[2] = {};
	uint64_t simulated_us = 0;
	// Movement in the warp: which camera handed over the frame was drawn with, and where that one stands.
	bool place = false;
	uint64_t handed = 0;
	double pos[3] = {};
	// The game's own next camera (Streamline 1.x; see aim_next_camera): whether the present aims at it, the number of
	// the frame its camera is looked for after, the one last used (0: none), and where the picture's camera stands.
	bool aim_next = false, next_has_pos = false;
	uint32_t next_after = 0, next_used = 0;
	double next_pos[3] = {};
	// The warp maps each pixel's ray in one step, with no depth read: the target camera stands where the picture's
	// camera stands (see pure_turn). The gate may then only re-aim at cameras that stay in that place.
	bool rotation_only = false;
	// How far ahead of the game's own camera the frame was drawn.
	double lead[2] = {};
	// (The stop log: the camera the latest aim points the picture at, the turn it was made by, and how far ahead of
	// the game's own camera that is. Written with the aim; not copied by copy_aim.)
	Axes aim_target = {};
	double aim_turn[2] = {};
	double aim_ahead = 0;
	double aim_shift[3] = {};
	// One of the add-on's own frames between the game's (not counted with the warps of the game's frames).
	bool extra = false;
	// The three pictures of the pass that works out the HUD's cover, as the card is shown them.
	Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> views;
};

// The pointers are to framewarp.cpp's own globals and helpers; the binding lasts for the run.
struct WatcherHost
{
	CRITICAL_SECTION *late_lock = nullptr;
	uint64_t (*now_us)() = nullptr;
	ID3D12Device **card_device = nullptr;
	bool (*fence_wait)(ID3D12Fence *fence, uint64_t value, HANDLE done, DWORD ms) = nullptr;
	bool (*aim_again)(Own &own, uint64_t now, uint64_t *selected) = nullptr;
	bool (*finish_release_pending)() = nullptr;
	bool (*forget_picture)() = nullptr;
	bool (*pass_heaps)() = nullptr;
	bool (*over_thread_start)() = nullptr;
	void (*device_list_take)() = nullptr;
	Microsoft::WRL::ComPtr<ID3D12Device> *device_list = nullptr;
	std::atomic<uint64_t> *reach_us = nullptr;
	std::atomic<uint64_t> *lag_sum_us = nullptr;
	std::atomic<uint64_t> *lag_count = nullptr;
	std::atomic<uint64_t> *lag_most_us = nullptr;
	std::atomic<uint64_t> *game_delay_us = nullptr;
	std::atomic<float> *osd_game_ms = nullptr;
	std::atomic<float> *osd_warp_ms = nullptr;
};
void watcher_bind(const WatcherHost &binding);

// The list, the slots, the fences, the handles and the state that says what is there. The pointers are borrowed
// from the module: the caller must not release them or keep them as its own, and they are null again after
// watcher_forget (and before the build has made them).
struct WatcherObjects
{
	ID3D12GraphicsCommandList *list = nullptr;
	ID3D12CommandList *inside = nullptr;   // the list as the card's queue takes it: what ReShade's wrapper holds
	ID3D12Fence *fence = nullptr;
	ID3D12Fence *gate = nullptr;
	HANDLE done = nullptr;
	HANDLE sent_event = nullptr;
	HANDLE watch_thread = nullptr;
	bool watch_stop = false;
	bool list_open = false;    // between a successful reset and a successful close
	uint64_t sent = 0;
	uint64_t gates = 0;
};
WatcherObjects watcher_get();

// The rings the card watcher reads and writes, and the gate times. A snapshot: the values are loaded once.
struct WatcherRings
{
	uint64_t sent_known = 0;
	uint64_t sent_at_us[64] = {};
	uint64_t sent_simulated_us[64] = {};
	uint64_t sent_gate[64] = {};
	uint8_t sent_kind[64] = {};
	uint8_t sent_slot[64] = {};
	uint64_t gate_at_us[64] = {};
	uint64_t completed_us[64] = {};
	uint64_t warp_report[64] = {};
};
WatcherRings watcher_rings();

// The counters the gate and the watcher keep for the log, taken and cleared.
struct WatcherCounters
{
	uint64_t late_count = 0;
	uint64_t late_sum_us = 0;
	uint64_t gates_forced = 0;
};
WatcherCounters watcher_take_counters();

// Borrowed parts of the module, for the present path and the modules that share them.
Own *watcher_own(uint32_t slot);
ID3D12GraphicsCommandList *watcher_list();
ID3D12Fence *watcher_fence();
uint64_t watcher_sent();
HANDLE watcher_done();
Microsoft::WRL::ComPtr<ID3D12Fence> *watcher_fence_slot();
HANDLE *watcher_done_slot();

// ReShade tells of each list made through its device: the one made while the build has its flag up is the
// module's, and is kept as the list the card's queue takes (the wrapper ReShade holds).
void watcher_made_command_list(ID3D12CommandList *native);

// Makes the fences, the event, the four allocators, upload buffers and view heaps and the list once, and starts
// the watcher and the layer thread. False when an unfinished release, a missing device or a failed make stopped
// it; true when the list is there.
bool watcher_objects();
// Lets the list, the slots and their heaps go and makes them again; the fences, the watcher and its event stay.
bool watcher_remake();
// Resets one slot's allocator and the list for one more picture. Returns the allocator's result (the list's is
// put in list_result); the list is open only when both succeeded.
HRESULT watcher_reset_slot(uint32_t slot, HRESULT &list_result);
// Closes the list; true when it closed (the open flag is then clear). False leaves it open.
bool watcher_close_list();

// What one gated hand-over is: whose slot, when, the frame's simulated time, whether the warp was evaluated and
// the report the card's aim again selected (0: none or not used).
struct WatcherRun
{
	uint32_t slot = 0;
	uint64_t now = 0;
	uint64_t simulated_us = 0;
	bool evaluated = false;
	uint64_t report = 0;
};
// Hands the closed list to the card's queue behind the gate, signals the fence before and after, and records
// both signals in the rings. Returns the second (final) sent value.
uint64_t watcher_run_gate(ID3D12CommandQueue *native_queue, const WatcherRun &run);
// Signals the fence for a present that was not warped, records it in the rings and returns the sent value.
uint64_t watcher_signal_present(ID3D12CommandQueue *native_queue, uint64_t now, uint64_t simulated_us);
// Tells the watcher that sent is now the newest signal to look at.
void watcher_notice(uint64_t sent);
// Waits for the card to finish the work at value on the module's fence (at most 2 s).
bool watcher_wait(uint64_t value);
// Waits for every signal handed over so far on the module's fence.
bool watcher_wait_all();
// True when the card has finished every signal handed over so far.
bool watcher_finished();
// True when the card has finished the work at value (and there is a fence).
bool watcher_card_done(uint64_t value);
// How far behind the newest sent value the card is.
uint64_t watcher_behind();
// Lets the card past every gate handed over so far, and opens a gate the watcher has not opened in a quarter of
// a second (the card is never left waiting).
void watcher_open_all_gates();
void watcher_open_stale_gates(uint64_t now);
// What the final signal for a picture recorded: the report the gate selected and when the card finished it.
uint64_t watcher_warp_report(uint64_t signal);
uint64_t watcher_completed_us(uint64_t signal);

// Release stage (a): asks the watcher to stop and joins it, at most ms. False when it has not left in time (its
// handle stays open and a later call joins it). True when it is stopped (or was never started).
bool watcher_stop(DWORD ms);
// Release stage (c): lets the list, the slots, the fences, the rings and the handles go (the watcher has stopped
// and the card is done with the picture).
void watcher_forget();
