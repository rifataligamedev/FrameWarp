#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <initializer_list>

#include "bare_hud.h"
#include "passes.h"

using Microsoft::WRL::ComPtr;

// The state the pictures are left in between uses (the add-on's REST; see framewarp.cpp).
static const D3D12_RESOURCE_STATES REST = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

// The module's binding to the rest of the add-on (one binding, made once at start-up; see bare_hud.h).
static BareHost bare_host;

void bare_bind(const BareHost &binding)
{
	bare_host = binding;
}

static D3D12_RESOURCE_BARRIER transition(ID3D12Resource *resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
	D3D12_RESOURCE_BARRIER barrier = {};
	barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
	barrier.Transition.pResource = resource;
	barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
	barrier.Transition.StateBefore = before;
	barrier.Transition.StateAfter = after;
	return barrier;
}

// The bare-HUD experiment's objects (the present's thread).
static ComPtr<ID3D12GraphicsCommandList> g_bare_list;
static ID3D12CommandList *g_bare_inside = nullptr;
static thread_local bool t_making_bare = false;
static ComPtr<ID3D12CommandAllocator> g_bare_allocator[8];
static ComPtr<ID3D12DescriptorHeap> g_bare_views[8];
static uint64_t g_bare_sent_of[8] = {}, g_bare_sent = 0, g_bare_lists = 0;
static ComPtr<ID3D12Fence> g_bare_fence;
static HANDLE g_bare_done = nullptr;
static ComPtr<ID3D12Resource> g_bare_in, g_bare_out;
static uint64_t g_bare_like[3] = {};
static bool g_bare_failed = false;
static std::atomic<bool> g_bare_wanted{false};
static std::atomic<uint64_t> g_bare_frames{0}, g_bare_laid{0}, g_bare_missed{0};
// (Under the lock: the count of the HUD's copies at the last frame shown bare.)
static uint64_t g_ui_bare_tag = 0;

BareHudObjects bare_get()
{
	BareHudObjects objects;
	objects.list = g_bare_list.Get();
	objects.inside = g_bare_inside;
	objects.fence = g_bare_fence.Get();
	objects.done = g_bare_done;
	objects.in = g_bare_in.Get();
	objects.out = g_bare_out.Get();
	for (int i = 0; i < 8; i++)
	{
		objects.allocator[i] = g_bare_allocator[i].Get();
		objects.views[i] = g_bare_views[i].Get();
		objects.sent_of[i] = g_bare_sent_of[i];
	}
	objects.sent = g_bare_sent;
	objects.lists = g_bare_lists;
	for (int i = 0; i < 3; i++)
		objects.like[i] = g_bare_like[i];
	objects.failed = g_bare_failed;
	objects.wanted = g_bare_wanted.load(std::memory_order_relaxed);
	objects.tag = g_ui_bare_tag;
	return objects;
}

bool bare_wanted()
{
	return g_bare_wanted.load(std::memory_order_relaxed);
}

bool bare_set_wanted(bool on)
{
	return g_bare_wanted.exchange(on);
}

uint64_t bare_shown_tag()
{
	return g_ui_bare_tag;
}

void bare_note_shown(uint64_t tagged)
{
	g_ui_bare_tag = tagged;
	g_bare_frames.fetch_add(1, std::memory_order_relaxed);
}

void bare_made_command_list(ID3D12CommandList *native)
{
	if (t_making_bare)
		g_bare_inside = native;
}

// What it takes to lay the HUD on a picture of this size. (At the present.)
bool bare_objects(const D3D12_RESOURCE_DESC &desc, DXGI_FORMAT written)
{
	if (g_bare_failed || !bare_host.own_objects() || !pass_objects())
		return false;
	ID3D12Device *device = bare_host.list_device != nullptr ? bare_host.list_device->Get() : nullptr;
	if (g_bare_list == nullptr)
	{
		g_bare_failed = true;
		g_bare_done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
		if (g_bare_done == nullptr || FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_bare_fence))))
			return false;
		for (int i = 0; i < 8; i++)
		{
			D3D12_DESCRIPTOR_HEAP_DESC heap = {};
			heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
			heap.NumDescriptors = 4;
			heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
			if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&g_bare_allocator[i]))) ||
				FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&g_bare_views[i]))))
				return false;
		}
		ComPtr<ID3D12GraphicsCommandList> list;
		t_making_bare = true;
		const HRESULT made = device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_bare_allocator[0].Get(), nullptr, IID_PPV_ARGS(&list));
		t_making_bare = false;
		if (FAILED(made))
			return false;
		list->Close();
		if (g_bare_inside == nullptr)
			g_bare_inside = list.Get();
		g_bare_list = list;
		g_bare_failed = false;
	}
	const uint64_t like[3] = {desc.Width, desc.Height, static_cast<uint64_t>(written)};
	if (memcmp(like, g_bare_like, sizeof(like)) != 0 || g_bare_in == nullptr || g_bare_out == nullptr)
	{
		// (Each old picture is retired on its own, in then out: the same entries as before, one lock hold each.)
		for (ComPtr<ID3D12Resource> *old : {std::addressof(g_bare_in), std::addressof(g_bare_out)})
			if (*old != nullptr)
				bare_host.retire(*old);
		g_bare_in = bare_host.make_texture(written, desc.Width, desc.Height, D3D12_RESOURCE_FLAG_NONE);
		g_bare_out = bare_host.make_texture(written, desc.Width, desc.Height, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
		memcpy(g_bare_like, like, sizeof(like));
	}
	return g_bare_in != nullptr && g_bare_out != nullptr;
}

// (Release stage (i).)
void bare_forget()
{
	g_bare_list.Reset();
	g_bare_inside = nullptr;
	for (int i = 0; i < 8; i++)
	{
		g_bare_allocator[i].Reset();
		g_bare_views[i].Reset();
		g_bare_sent_of[i] = 0;
	}
	g_bare_sent = g_bare_lists = 0;
	g_bare_fence.Reset();
	if (g_bare_done != nullptr)
	{
		CloseHandle(g_bare_done);
		g_bare_done = nullptr;
	}
	g_bare_in.Reset();
	g_bare_out.Reset();
	memset(g_bare_like, 0, sizeof(g_bare_like));
	g_bare_failed = false;
}

void bare_draw(ID3D12CommandQueue *native_queue, ID3D12Resource *back, ID3D12Resource *layer, ID3D12Resource *scene, uint64_t width, uint32_t height)
{
	const int slot = static_cast<int>(g_bare_lists++ % 8);
	if (g_bare_fence->GetCompletedValue() < g_bare_sent_of[slot] && SUCCEEDED(g_bare_fence->SetEventOnCompletion(g_bare_sent_of[slot], g_bare_done)))
		WaitForSingleObject(g_bare_done, 2000);
	if (FAILED(g_bare_allocator[slot]->Reset()) || FAILED(g_bare_list->Reset(g_bare_allocator[slot].Get(), nullptr)))
	{
		g_bare_missed.fetch_add(1, std::memory_order_relaxed);
		return;
	}
	ID3D12GraphicsCommandList *list = g_bare_list.Get();
	D3D12_RESOURCE_BARRIER barriers[2] = {transition(back, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE),
		transition(g_bare_in.Get(), REST, D3D12_RESOURCE_STATE_COPY_DEST)};
	list->ResourceBarrier(2, barriers);
	list->CopyResource(g_bare_in.Get(), back);
	barriers[0] = transition(back, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
	barriers[1] = transition(g_bare_in.Get(), D3D12_RESOURCE_STATE_COPY_DEST, REST);
	list->ResourceBarrier(2, barriers);
	const PassObjects last_pass = pass_get(PassId::Last);
	bare_host.three_into_one(list, g_bare_views[slot].Get(), 0, last_pass.signature, last_pass.pipeline, g_bare_in.Get(), layer, scene, g_bare_out.Get(),
		static_cast<uint32_t>(width), height);
	D3D12_RESOURCE_BARRIER out = transition(g_bare_out.Get(), REST, D3D12_RESOURCE_STATE_COPY_SOURCE);
	list->ResourceBarrier(1, &out);
	list->CopyResource(back, g_bare_out.Get());
	barriers[0] = transition(back, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
	barriers[1] = transition(g_bare_out.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, REST);
	list->ResourceBarrier(2, barriers);
	if (FAILED(list->Close()))
	{
		g_bare_missed.fetch_add(1, std::memory_order_relaxed);
		return;
	}
	ID3D12CommandList *lists[] = {g_bare_inside};
	native_queue->ExecuteCommandLists(1, lists);
	g_bare_sent_of[slot] = ++g_bare_sent;
	native_queue->Signal(g_bare_fence.Get(), g_bare_sent);
	g_bare_laid.fetch_add(1, std::memory_order_relaxed);
}

void bare_note_missed()
{
	g_bare_missed.fetch_add(1, std::memory_order_relaxed);
}

BareHudCounts bare_take_counts()
{
	BareHudCounts counts;
	counts.frames = g_bare_frames.exchange(0);
	counts.laid = g_bare_laid.exchange(0);
	counts.missed = g_bare_missed.exchange(0);
	return counts;
}
