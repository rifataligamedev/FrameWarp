#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdint>
#include <cstdarg>
#include <cstdio>

#include "layer_objects.h"
#include "host.h"

using Microsoft::WRL::ComPtr;

// The module's binding to the rest of the add-on (one binding, made once at start-up; see layer_objects.h).
static LayerHost layer_host;

void layer_bind(const LayerHost &binding)
{
	layer_host = binding;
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

// The layer's own queue, fence, list, allocator and upload buffer, and the state that says they were made.
static ComPtr<ID3D12GraphicsCommandList> g_extra_list;
// (True between a successful Reset and a successful Close, as for g_list.)
static bool g_extra_open = false;
static ID3D12CommandList *g_extra_inside = nullptr;
static thread_local bool t_making_extra = false;
static ComPtr<ID3D12CommandAllocator> g_extra_allocator;
static Own *g_extra_own = nullptr;
static ComPtr<ID3D12CommandQueue> g_over_queue;
static ComPtr<ID3D12Fence> g_over_fence;
static std::atomic<uint64_t> g_over_sent{0};
// (Tried once for each device: the build is not tried again after a failure until the device is released.)
static bool g_over_tried = false;
// Test only: counts the layer's own objects made (1 for the first device, 2 for the second), for names of the
// layer's queue, fence, list and upload buffer that the D3D12 debug layer reports errors with.
static int g_over_test_gen = 0;

LayerObjects layer_get()
{
	LayerObjects objects;
	objects.list = g_extra_list.Get();
	objects.inside = g_extra_inside;
	objects.own = g_extra_own;
	objects.allocator = g_extra_allocator.Get();
	objects.queue = g_over_queue.Get();
	objects.fence = g_over_fence.Get();
	objects.sent = g_over_sent.load();
	objects.open = g_extra_open;
	objects.tried = g_over_tried;
	return objects;
}

int layer_made_count()
{
	return g_over_test_gen;
}

void layer_made_command_list(ID3D12CommandList *native)
{
	if (t_making_extra)
		g_extra_inside = native;
}

// (Lets go of the layer's own queue, fence, list, allocator and upload buffer, and the state that says they were
// made. The thread that uses them must have left first, and the card must be done with its last picture.)
void layer_forget()
{
	if (g_extra_list != nullptr && g_extra_open)
		g_extra_list->Close();
	g_extra_open = false;
	g_extra_inside = nullptr;
	g_extra_list.Reset();
	g_extra_allocator.Reset();
	if (g_extra_own != nullptr)
	{
		layer_host.let_own(g_extra_own);
		g_extra_own = nullptr;
	}
	g_over_queue.Reset();
	g_over_fence.Reset();
	g_over_sent.store(0);
	g_over_tried = false;
}

bool layer_objects()
{
	if (g_extra_list != nullptr)
		return true;
	ID3D12Device *device = layer_host.list_device->Get();
	// (Nothing new while the layer is being asked to leave, or while an old device's release is unfinished.)
	if (layer_host.release_pending->load(std::memory_order_relaxed) || layer_host.stop->load(std::memory_order_relaxed) || g_over_tried || device == nullptr || *layer_host.device == nullptr)
		return false;
	g_over_tried = true;
	D3D12_COMMAND_QUEUE_DESC queue = {};
	queue.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
	queue.Priority = D3D12_COMMAND_QUEUE_PRIORITY_HIGH;
	const bool test = layer_host.test->load(std::memory_order_relaxed);
	if (FAILED((*layer_host.device)->CreateCommandQueue(&queue, IID_PPV_ARGS(&g_over_queue))) ||
		FAILED((*layer_host.device)->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_over_fence))) ||
		FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&g_extra_allocator))) ||
		(g_extra_own = layer_host.make_own(device, test)) == nullptr)
	{
		say("Frame Warp extra: the add-on's own queue could not be made");
		layer_forget();
		g_over_tried = true;
		return false;
	}
	t_making_extra = true;
	ComPtr<ID3D12GraphicsCommandList> list;
	const HRESULT made = device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_extra_allocator.Get(), nullptr, IID_PPV_ARGS(&list));
	t_making_extra = false;
	if (FAILED(made))
	{
		layer_forget();
		g_over_tried = true;
		return false;
	}
	g_extra_open = true;
	if (SUCCEEDED(list->Close()))
		g_extra_open = false;
	if (g_extra_inside == nullptr)
		g_extra_inside = list.Get();
	g_extra_list = list;
	if (test)
	{
		// (The offline test: names for the debug layer, so that its errors say which object they are about.)
		const int gen = ++g_over_test_gen;
		wchar_t name[32];
		swprintf_s(name, L"layer queue %d", gen);
		g_over_queue->SetName(name);
		g_over_fence->SetName(L"layer fence");
		g_extra_list->SetName(L"layer list");
	}
	say("Frame Warp extra: the add-on has a queue of its own on the card");
	return true;
}

ID3D12GraphicsCommandList *layer_reset_list(HRESULT *result)
{
	HRESULT hr = g_extra_allocator->Reset();
	if (SUCCEEDED(hr))
		hr = g_extra_list->Reset(g_extra_allocator.Get(), nullptr);
	if (result != nullptr)
		*result = hr;
	if (FAILED(hr))
		return nullptr;
	g_extra_open = true;
	return g_extra_list.Get();
}

bool layer_close_list(HRESULT *result)
{
	const HRESULT hr = g_extra_list->Close();
	if (result != nullptr)
		*result = hr;
	if (FAILED(hr))
		return false;
	g_extra_open = false;
	return true;
}

void layer_submit()
{
	ID3D12CommandList *lists[] = {g_extra_inside};
	g_over_queue->ExecuteCommandLists(1, lists);
	const uint64_t sent = g_over_sent.load() + 1;
	g_over_queue->Signal(g_over_fence.Get(), sent);
	g_over_sent.store(sent);
}

bool layer_drain(HANDLE done, DWORD ms)
{
	if (g_over_queue == nullptr || g_over_fence == nullptr)
		return false;
	const uint64_t sent = g_over_sent.load() + 1;
	if (FAILED(g_over_queue->Signal(g_over_fence.Get(), sent)))
		return false;
	g_over_sent.store(sent);
	return layer_host.fence_wait(g_over_fence.Get(), sent, done, ms);
}