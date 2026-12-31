#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "watcher_state.h"
#include "host.h"

using Microsoft::WRL::ComPtr;

// The module's binding to the rest of the add-on (one binding, made once at start-up; see watcher_state.h).
static WatcherHost watcher_host;

void watcher_bind(const WatcherHost &binding)
{
	watcher_host = binding;
}

// One line of the add-on's log, the same formatter the add-on uses.
static void say(const char *format, ...)
{
	char text[1400];
	va_list args;
	va_start(args, format);
	_vsnprintf_s(text, sizeof(text), _TRUNCATE, format, args);
	va_end(args);
	host::log_info(text);
}

// The warp's four slots and the objects the card watcher reads.
static Own g_own[4];
// NVIDIA's own plugin has the card wait, right before the warp, on a fence
// that is signalled once the newest camera is in the buffer. So here: the
// card waits at a gate before each warp, and the thread that watches the
// card writes the buffer again and opens the gate the moment the card gets
// there. A gate that is not opened in a quarter of a second is opened anyway.
static ComPtr<ID3D12Fence> g_gate;
static uint64_t g_gates = 0, g_gate_at_us[64] = {};
static std::atomic<uint64_t> g_late_count{0}, g_late_sum_us{0}, g_gates_forced{0};
static ComPtr<ID3D12GraphicsCommandList> g_list;
// (True between a successful Reset and a successful Close: a list already closed is not closed again, which the
// debug layer reports as an error.)
static bool g_list_open = false;
// The list above as the card's queue takes it: what ReShade's wrapper holds.
static ID3D12CommandList *g_list_inside = nullptr;
static thread_local bool t_making_list = false;
static ComPtr<ID3D12Fence> g_fence;
static uint64_t g_sent = 0;
static HANDLE g_done = nullptr;
static HANDLE g_sent_event = nullptr;
// (The card watcher stops when this is set and its event is set; the handle is kept so that it can be joined before
// anything it reads is let go of.)
static std::atomic<bool> g_watch_stop{false};
static HANDLE g_watch_thread = nullptr;

// How long after a warp was aimed (the mouse read, the list handed to the
// queue) the card had finished it: a thread waits on the fence for each.
static std::atomic<uint64_t> g_sent_known{0}, g_sent_at_us[64];
// For the counter on screen: of each present, when the game began to simulate
// its frame (0: not known) and whether it was warped. From those and the time
// the card was done: how old the mouse in the picture is when the card has
// finished it, as the game made it and as shown.
static std::atomic<uint64_t> g_sent_simulated_us[64], g_sent_gate[64];
// What each signal on the fence marks: 0 a frame as the game made it, 1 the
// card about to run a warp (it waits at the gate), 2 a warp done. And whose.
static std::atomic<uint8_t> g_sent_kind[64], g_sent_slot[64];
// Indexed by the final fence signal for a picture. The GPU gate may replace
// the initial mouse selection right up until it releases the warp.
static std::atomic<uint64_t> g_completed_us[64]{}, g_warp_report[64]{};

WatcherObjects watcher_get()
{
	WatcherObjects objects;
	objects.list = g_list.Get();
	objects.inside = g_list_inside;
	objects.fence = g_fence.Get();
	objects.gate = g_gate.Get();
	objects.done = g_done;
	objects.sent_event = g_sent_event;
	objects.watch_thread = g_watch_thread;
	objects.watch_stop = g_watch_stop.load();
	objects.list_open = g_list_open;
	objects.sent = g_sent;
	objects.gates = g_gates;
	return objects;
}

WatcherRings watcher_rings()
{
	WatcherRings rings;
	rings.sent_known = g_sent_known.load();
	for (int i = 0; i < 64; i++)
	{
		rings.sent_at_us[i] = g_sent_at_us[i].load();
		rings.sent_simulated_us[i] = g_sent_simulated_us[i].load();
		rings.sent_gate[i] = g_sent_gate[i].load();
		rings.sent_kind[i] = g_sent_kind[i].load();
		rings.sent_slot[i] = g_sent_slot[i].load();
		rings.gate_at_us[i] = g_gate_at_us[i];
		rings.completed_us[i] = g_completed_us[i].load();
		rings.warp_report[i] = g_warp_report[i].load();
	}
	return rings;
}

WatcherCounters watcher_take_counters()
{
	WatcherCounters counters;
	counters.late_count = g_late_count.exchange(0);
	counters.late_sum_us = g_late_sum_us.exchange(0);
	counters.gates_forced = g_gates_forced.exchange(0);
	return counters;
}

Own *watcher_own(uint32_t slot)
{
	return &g_own[slot % 4];
}

ID3D12GraphicsCommandList *watcher_list()
{
	return g_list.Get();
}

ID3D12Fence *watcher_fence()
{
	return g_fence.Get();
}

uint64_t watcher_sent()
{
	return g_sent;
}

HANDLE watcher_done()
{
	return g_done;
}

ComPtr<ID3D12Fence> *watcher_fence_slot()
{
	return &g_fence;
}

HANDLE *watcher_done_slot()
{
	return &g_done;
}

void watcher_made_command_list(ID3D12CommandList *native)
{
	if (t_making_list)
		g_list_inside = native;
}

static void open_gate(uint64_t gate)
{
	EnterCriticalSection(watcher_host.late_lock);
	if (g_gate != nullptr && g_gate->GetCompletedValue() < gate)
		g_gate->Signal(gate);
	LeaveCriticalSection(watcher_host.late_lock);
}

static DWORD WINAPI watch_the_card(void *)
{
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
	const HANDLE finished = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	uint64_t seen = 0, since = watcher_host.now_us(), game_sum = 0, game_count = 0, warp_sum = 0, warp_count = 0;
	for (;;)
	{
		WaitForSingleObject(g_sent_event, 500);
		if (g_watch_stop.load())
			break;
		const uint64_t sent = g_sent_known.load();
		ID3D12Fence *fence = g_fence.Get();
		if (fence == nullptr || finished == nullptr)
			continue;
		while (seen < sent)
		{
			if (g_watch_stop.load())
				break;
			const uint64_t next = seen + 1;
			// (Found done already, and not the newest: when it was done is not known.)
			bool timed = true;
			if (fence->GetCompletedValue() < next)
			{
				if (FAILED(fence->SetEventOnCompletion(next, finished)) || WaitForSingleObject(finished, 1000) != WAIT_OBJECT_0)
					break;
			}
			else if (next < sent)
				timed = false;
			seen = next;
			const uint64_t done = watcher_host.now_us(), simulated = g_sent_simulated_us[seen % 64].load();
			const uint8_t kind = g_sent_kind[seen % 64].load();
			Own &own = g_own[g_sent_slot[seen % 64].load() % 4];
			if (kind == 1)
			{
				// The card has the game's frame done and waits at the gate: the cameras once more, and on.
				const uint64_t gate = g_sent_gate[seen % 64].load();
				EnterCriticalSection(watcher_host.late_lock);
				if (g_gate != nullptr && g_gate->GetCompletedValue() < gate)
				{
					uint64_t selected = 0;
					if (watcher_host.aim_again(own, done, &selected))
					{
						if (selected && g_sent_kind[(seen + 1) % 64].load() == 2)
							g_warp_report[(seen + 1) % 64].store(selected, std::memory_order_release);
						g_late_count++;
						g_late_sum_us += done - own.handed_us;
					}
					if (own.camera_us != 0 && done > own.camera_us && done - own.camera_us < 200000)
					{
						const uint64_t reach = done - own.camera_us, before = watcher_host.reach_us->load(std::memory_order_relaxed);
						watcher_host.reach_us->store(before == 0 ? reach : static_cast<uint64_t>(static_cast<double>(before) + (static_cast<double>(reach) - static_cast<double>(before)) * 0.05),
							std::memory_order_relaxed);
						own.camera_us = 0;
					}
					g_gate->Signal(gate);
				}
				LeaveCriticalSection(watcher_host.late_lock);
				continue;
			}
			if (timed)
				g_completed_us[seen % 64].store(done, std::memory_order_release);
			if (kind == 2 && timed)
			{
				EnterCriticalSection(watcher_host.late_lock);
				const uint64_t aimed = own.aimed_us;
				const bool moving = own.moving;
				LeaveCriticalSection(watcher_host.late_lock);
				const uint64_t lag = done - aimed;
				if (done > aimed && lag < 1000000)
				{
					*watcher_host.lag_sum_us += lag;
					(*watcher_host.lag_count)++;
					if (lag > watcher_host.lag_most_us->load())
						*watcher_host.lag_most_us = lag;
					if (moving)
					{
						warp_sum += lag;
						warp_count++;
					}
				}
			}
			if (timed && simulated != 0 && done > simulated && done - simulated < 1000000)
			{
				game_sum += done - simulated;
				game_count++;
			}
			if (done - since >= 500000)
			{
				if (game_count != 0)
				{
					*watcher_host.osd_game_ms = static_cast<float>(game_sum / 1e3 / game_count);
					*watcher_host.game_delay_us = game_sum / game_count;
				}
				if (warp_count >= 3)
				{
					*watcher_host.osd_warp_ms = static_cast<float>(warp_sum / 1e3 / warp_count);
				}
				since = done;
				game_sum = game_count = warp_sum = warp_count = 0;
			}
		}
	}
	if (finished != nullptr)
		CloseHandle(finished);
	return 0;
}

void watcher_open_all_gates()
{
	open_gate(g_gates);
}

// A gate the watching thread has not opened in a quarter of a second is opened here: the card is never left waiting.
void watcher_open_stale_gates(uint64_t now)
{
	if (g_gate == nullptr)
		return;
	const uint64_t open = g_gate->GetCompletedValue();
	for (uint64_t gate = g_gates; gate > open && g_gates - gate < 60; gate--)
	{
		if (now - g_gate_at_us[gate % 64] < 250000)
			continue;
		open_gate(gate);
		g_gates_forced++;
		break;
	}
}

bool watcher_wait(uint64_t value)
{
	return watcher_host.fence_wait(g_fence.Get(), value, g_done, 2000);
}

bool watcher_wait_all()
{
	return watcher_wait(g_sent);
}

bool watcher_finished()
{
	return g_fence != nullptr && g_fence->GetCompletedValue() >= g_sent;
}

bool watcher_card_done(uint64_t value)
{
	return g_fence != nullptr && g_fence->GetCompletedValue() >= value;
}

uint64_t watcher_behind()
{
	return g_sent - std::min(g_sent, g_fence->GetCompletedValue());
}

void watcher_notice(uint64_t sent)
{
	g_sent_known = sent;
	if (g_sent_event != nullptr)
		SetEvent(g_sent_event);
}

HRESULT watcher_reset_slot(uint32_t slot, HRESULT &list_result)
{
	list_result = S_OK;
	Own &own = g_own[slot % 4];
	const HRESULT allocator_result = own.allocator->Reset();
	if (SUCCEEDED(allocator_result))
	{
		list_result = g_list->Reset(own.allocator.Get(), nullptr);
		if (SUCCEEDED(list_result))
			g_list_open = true;
	}
	return allocator_result;
}

bool watcher_close_list()
{
	if (FAILED(g_list->Close()))
		return false;
	g_list_open = false;
	return true;
}

uint64_t watcher_run_gate(ID3D12CommandQueue *native_queue, const WatcherRun &run)
{
	ID3D12CommandList *lists[] = {g_list_inside};
	// The card tells when it gets to the warp, and waits there for the gate.
	const uint64_t gate = ++g_gates;
	g_gate_at_us[gate % 64] = run.now;
	g_sent++;
	g_sent_at_us[g_sent % 64] = run.now;
	g_sent_simulated_us[g_sent % 64] = 0;
	g_sent_kind[g_sent % 64] = 1;
	g_sent_slot[g_sent % 64] = static_cast<uint8_t>(run.slot);
	g_sent_gate[g_sent % 64] = gate;
	native_queue->Signal(g_fence.Get(), g_sent);
	native_queue->Wait(g_gate.Get(), gate);
	native_queue->ExecuteCommandLists(1, lists);
	g_sent++;
	g_sent_at_us[g_sent % 64] = run.now;
	g_sent_simulated_us[g_sent % 64] = run.simulated_us;
	g_sent_kind[g_sent % 64] = run.evaluated ? 2 : 0;
	g_warp_report[g_sent % 64].store(run.report, std::memory_order_release);
	g_sent_slot[g_sent % 64] = static_cast<uint8_t>(run.slot);
	native_queue->Signal(g_fence.Get(), g_sent);
	return g_sent;
}

uint64_t watcher_signal_present(ID3D12CommandQueue *native_queue, uint64_t now, uint64_t simulated_us)
{
	g_sent++;
	g_sent_at_us[g_sent % 64] = now;
	g_sent_simulated_us[g_sent % 64] = simulated_us;
	g_sent_kind[g_sent % 64] = 0;
	g_warp_report[g_sent % 64].store(0, std::memory_order_release);
	native_queue->Signal(g_fence.Get(), g_sent);
	return g_sent;
}

uint64_t watcher_warp_report(uint64_t signal)
{
	return g_warp_report[signal % 64].load(std::memory_order_acquire);
}

uint64_t watcher_completed_us(uint64_t signal)
{
	return g_completed_us[signal % 64].load(std::memory_order_acquire);
}

bool watcher_objects()
{
	// (An unfinished release of an earlier device comes first: no object of a new device may be made while the old
	// device's objects are still held.)
	if (!watcher_host.finish_release_pending())
		return false;
	watcher_host.device_list_take();
	// (Not known before the game has evaluated DLSS once.)
	ID3D12Device *device = watcher_host.device_list->Get();
	if (device == nullptr)
		return false;
	if (g_fence == nullptr && FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_fence))))
		return false;
	if (g_gate == nullptr && FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_gate))))
		return false;
	if (g_done == nullptr && (g_done = CreateEventW(nullptr, FALSE, FALSE, nullptr)) == nullptr)
		return false;
	if (g_list != nullptr)
	{
		watcher_host.over_thread_start();
		return true;
	}
	for (int i = 0; i < 4; i++)
	{
		Own &own = g_own[i];
		if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&own.allocator))))
			return false;
		D3D12_HEAP_PROPERTIES heap = {};
		heap.Type = D3D12_HEAP_TYPE_UPLOAD;
		D3D12_RESOURCE_DESC desc = {};
		desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		desc.Width = 256;
		desc.Height = 1;
		desc.DepthOrArraySize = 1;
		desc.MipLevels = 1;
		desc.SampleDesc.Count = 1;
		desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
		void *map = nullptr;
		if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
				IID_PPV_ARGS(&own.buffer))) ||
			FAILED(own.buffer->Map(0, nullptr, &map)))
			return false;
		own.map = static_cast<float *>(map);
	}
	t_making_list = true;
	const HRESULT made = device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_own[0].allocator.Get(), nullptr, IID_PPV_ARGS(&g_list));
	t_making_list = false;
	if (FAILED(made))
		return false;
	if (FAILED(g_list->Close()))
	{
		g_list.Reset();
		return false;
	}
	g_list_open = false;
	// (No word from ReShade: the list is not wrapped.)
	if (g_list_inside == nullptr)
		g_list_inside = g_list.Get();
	say("Frame Warp: its command list was made through the game's device (%s the card's own device; the list %s wrapped)",
		device == *watcher_host.card_device ? "which is" : "a wrapper of", g_list_inside == static_cast<ID3D12CommandList *>(g_list.Get()) ? "is not" : "is");
	if (g_sent_event == nullptr)
	{
		g_sent_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
		if (g_sent_event != nullptr)
		{
			g_watch_stop.store(false);
			g_watch_thread = CreateThread(nullptr, 0, watch_the_card, nullptr, 0, nullptr);
		}
	}
	// (The layer's thread, for the device this list was made on: it leaves when the device is released and is
	// started again on the next one.)
	watcher_host.over_thread_start();
	return true;
}

// (The card list was refused the use of its allocator, or would not close. The card is first let finish what it was
// given; then the list, the allocators and their buffers are let go of and made again. The fences, the watching
// thread and its event stay, so that what was handed over before is still counted and timed as it was.)
bool watcher_remake()
{
	if (!watcher_host.finish_release_pending() || !watcher_host.forget_picture())
		return false;
	if (g_list != nullptr && g_list_open)
		g_list->Close();
	g_list_open = false;
	EnterCriticalSection(watcher_host.late_lock);
	g_list.Reset();
	g_list_inside = nullptr;
	for (int i = 0; i < 4; i++)
	{
		Own &own = g_own[i];
		own.views.Reset();
		own.buffer.Reset();
		own.map = nullptr;
		own.allocator.Reset();
		own.sent = 0;
	}
	LeaveCriticalSection(watcher_host.late_lock);
	if (!watcher_objects())
		return false;
	return watcher_host.pass_heaps();
}

bool watcher_stop(DWORD ms)
{
	g_watch_stop.store(true);
	if (g_sent_event != nullptr)
		SetEvent(g_sent_event);
	if (g_watch_thread != nullptr)
	{
		if (WaitForSingleObject(g_watch_thread, ms) != WAIT_OBJECT_0)
			return false;
		CloseHandle(g_watch_thread);
		g_watch_thread = nullptr;
	}
	return true;
}

void watcher_forget()
{
	if (g_list != nullptr && g_list_open)
		g_list->Close();
	g_list_open = false;
	EnterCriticalSection(watcher_host.late_lock);
	g_list.Reset();
	g_list_inside = nullptr;
	for (int i = 0; i < 4; i++)
	{
		Own &own = g_own[i];
		own.views.Reset();
		own.buffer.Reset();
		own.map = nullptr;
		own.allocator.Reset();
		own.sent = 0;
	}
	g_fence.Reset();
	g_gate.Reset();
	LeaveCriticalSection(watcher_host.late_lock);
	if (g_done != nullptr)
	{
		CloseHandle(g_done);
		g_done = nullptr;
	}
	if (g_sent_event != nullptr)
	{
		CloseHandle(g_sent_event);
		g_sent_event = nullptr;
	}
	g_sent = 0;
	g_sent_known.store(0);
	g_gates = 0;
	memset(g_gate_at_us, 0, sizeof(g_gate_at_us));
	for (int i = 0; i < 64; i++)
	{
		g_sent_at_us[i].store(0);
		g_sent_simulated_us[i].store(0);
		g_sent_gate[i].store(0);
		g_sent_kind[i].store(0);
		g_sent_slot[i].store(0);
	}
	memset(g_completed_us, 0, sizeof(g_completed_us));
	memset(g_warp_report, 0, sizeof(g_warp_report));
	g_watch_stop.store(false);
}
