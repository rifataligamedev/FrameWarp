#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "plain_layer.h"
#include "back_bridge.h"
#include "host.h"

using Microsoft::WRL::ComPtr;

// The state the picture is left in between uses (the add-on's REST; see framewarp.cpp).
static const D3D12_RESOURCE_STATES REST = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

// The module's binding to the rest of the add-on (one binding, made once at start-up; see plain_layer.h).
static PlainHost plain_host;

void plain_bind(const PlainHost &binding)
{
	plain_host = binding;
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

static bool bgra_format(DXGI_FORMAT format)
{
	return format == DXGI_FORMAT_B8G8R8A8_UNORM || format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
}

// Waits until the card has finished the work marked `value` on `fence`, at most `ms`. True when it has (or
// nothing is pending); false when the wait could not be set up, timed out, or the fence does not show the work done
// yet. A false answer means resources that work may read must not be reset or let go of.
static bool fence_wait(ID3D12Fence *fence, uint64_t value, HANDLE done, DWORD ms)
{
	if (fence == nullptr || fence->GetCompletedValue() >= value)
		return true;
	if (done == nullptr)
		return false;
	ResetEvent(done);
	if (FAILED(fence->SetEventOnCompletion(value, done)))
		return false;
	const DWORD waited = WaitForSingleObject(done, ms);
	return (waited == WAIT_OBJECT_0 || waited == WAIT_ABANDONED) && fence->GetCompletedValue() >= value;
}

// A frame of the game's that is not warped (the mouse still, a menu): taken as it is. (The thread that presents.)
static ComPtr<ID3D12GraphicsCommandList> g_plain_list;
static ID3D12CommandList *g_plain_inside = nullptr;
static thread_local bool t_making_plain = false;
static ComPtr<ID3D12CommandAllocator> g_plain_allocator[4];
static ComPtr<ID3D12DescriptorHeap> g_plain_views[4];  // (two each: an SRV then a UAV, for the bridge's compute pass)
static uint64_t g_plain_sent_of[4] = {}, g_plain_sent = 0, g_plains = 0;
static ComPtr<ID3D12Fence> g_plain_fence;
// (Once each: a step before the warp that let the present go by without a word.)
static bool g_said_plain_wait = false;

void plain_made_command_list(ID3D12CommandList *native)
{
	if (t_making_plain)
		g_plain_inside = native;
}

PlainObjects plain_get()
{
	PlainObjects objects;
	objects.list = g_plain_list.Get();
	objects.inside = g_plain_inside;
	objects.fence = g_plain_fence.Get();
	for (int i = 0; i < 4; i++)
	{
		objects.allocator[i] = g_plain_allocator[i].Get();
		objects.views[i] = g_plain_views[i].Get();
		objects.sent_of[i] = g_plain_sent_of[i];
	}
	objects.sent = g_plain_sent;
	objects.plains = g_plains;
	return objects;
}

PlainBuildState plain_build_state()
{
	if (g_plain_list != nullptr)
		return PlainBuildState::Ready;
	return g_plain_fence != nullptr ? PlainBuildState::NotReady : PlainBuildState::Untried;
}

bool plain_objects()
{
	if (g_plain_list != nullptr)
		return true;
	ID3D12Device *device = plain_host.list_device != nullptr ? plain_host.list_device->Get() : nullptr;
	if (device == nullptr)
		return false;
	if (g_plain_fence != nullptr || FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_plain_fence))))
		return false;
	for (int i = 0; i < 4; i++)
	{
		D3D12_DESCRIPTOR_HEAP_DESC heap = {};
		heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
		heap.NumDescriptors = 2;
		heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
		if (FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&g_plain_views[i]))))
			return false;
	}
	for (ComPtr<ID3D12CommandAllocator> &allocator : g_plain_allocator)
		if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))))
			return false;
	ComPtr<ID3D12GraphicsCommandList> list;
	t_making_plain = true;
	const HRESULT made = device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_plain_allocator[0].Get(), nullptr, IID_PPV_ARGS(&list));
	t_making_plain = false;
	if (FAILED(made))
		return false;
	list->Close();
	if (g_plain_inside == nullptr)
		g_plain_inside = list.Get();
	g_plain_list = list;
	return true;
}

// (Release stage (h): the list, the slots, the fence and the counters.)
void plain_forget()
{
	g_plain_list.Reset();
	g_plain_inside = nullptr;
	for (int i = 0; i < 4; i++)
	{
		g_plain_allocator[i].Reset();
		g_plain_views[i].Reset();
		g_plain_sent_of[i] = 0;
	}
	g_plain_fence.Reset();
	g_plain_sent = g_plains = 0;
}

void take_plain(ID3D12CommandQueue *native_queue, ID3D12Resource *back)
{
	ID3D12Device *device = plain_host.list_device != nullptr ? plain_host.list_device->Get() : nullptr;
	// (The picture's textures are made at the first warp: none taken before that.)
	if (back == nullptr || native_queue == nullptr || device == nullptr || plain_host.output == nullptr || (*plain_host.output) == nullptr || plain_host.done == nullptr)
		return;
	const D3D12_RESOURCE_DESC desc = back->GetDesc();
	const uint64_t like[3] = {desc.Width, desc.Height, static_cast<uint64_t>(desc.Format)};
	if (memcmp(like, *plain_host.picture_like, sizeof(like)) != 0)
		return;
	const bool bgra = bgra_format(desc.Format);
	if (bgra && !back_objects())
		return;
	if (!plain_objects())
		return;
	const DXGI_FORMAT written = (*plain_host.output)->GetDesc().Format;
	plain_host.turn_pictures();
	if ((*plain_host.colour) == nullptr && (*(plain_host.colour) = plain_host.make_texture(written, desc.Width, desc.Height, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)) == nullptr)
		return;
	const int slot = static_cast<int>(g_plains++ % 4);
	// (The card must be done with the slot before its allocator or list is reset. If the wait fails, nothing is
	// reset or handed over here: the slot is left as it is and waited for again on its next turn.)
	if (!fence_wait(g_plain_fence.Get(), g_plain_sent_of[slot], *plain_host.done, 2000))
	{
		if (!g_said_plain_wait)
		{
			g_said_plain_wait = true;
			say("Frame Warp extra: the card did not finish with the plain layer's slot %d within 2 s (sent %llu, completed %llu); the slot is left as it is and waited for again",
				slot, static_cast<unsigned long long>(g_plain_sent_of[slot]),
				static_cast<unsigned long long>(g_plain_fence != nullptr ? g_plain_fence->GetCompletedValue() : 0));
		}
		return;
	}
	if (FAILED(g_plain_allocator[slot]->Reset()) || FAILED(g_plain_list->Reset(g_plain_allocator[slot].Get(), nullptr)))
		return;
	ID3D12GraphicsCommandList *list = g_plain_list.Get();
	if (bgra)
	{
		// (A BGRA buffer is read into our RGBA picture by the bridge's compute pass; the still frame is then
		// warped on the add-on's own layer as it is.)
		back_to_colour(list, g_plain_views[slot].Get(), (*plain_host.colour).Get(), back, desc.Width, desc.Height, D3D12_RESOURCE_STATE_PRESENT);
	}
	else
	{
		D3D12_RESOURCE_BARRIER barriers[2] = {transition(back, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE),
			transition((*plain_host.colour).Get(), REST, D3D12_RESOURCE_STATE_COPY_DEST)};
		list->ResourceBarrier(2, barriers);
		list->CopyResource((*plain_host.colour).Get(), back);
		barriers[0] = transition(back, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
		barriers[1] = transition((*plain_host.colour).Get(), D3D12_RESOURCE_STATE_COPY_DEST, REST);
		list->ResourceBarrier(2, barriers);
	}
	if (FAILED(list->Close()))
		return;
	ID3D12CommandList *lists[] = {g_plain_inside};
	native_queue->ExecuteCommandLists(1, lists);
	g_plain_sent_of[slot] = ++g_plain_sent;
	native_queue->Signal(g_plain_fence.Get(), g_plain_sent);
	plain_host.hand_over((*plain_host.colour).Get(), g_plain_fence.Get(), g_plain_sent, static_cast<uint32_t>(desc.Width), desc.Height, written);
}
