#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <atomic>
#include <cstring>

#include "depth_copies.h"

using Microsoft::WRL::ComPtr;

// The add-on's picture state between uses (see framewarp.cpp).
static const D3D12_RESOURCE_STATES REST = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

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

// The module's binding to the rest of the add-on (one binding, made once at start-up; see depth_copies.h).
static DepthHost depth_host;

void depth_bind(const DepthHost &binding)
{
	depth_host = binding;
}

static DepthTag g_depth_tag;
static ComPtr<ID3D12Resource> g_depth[3];
static uint64_t g_depth_like[3] = {};
static std::atomic<uint64_t> g_depth_copies{0};

DepthCopies depth_get()
{
	DepthCopies copies;
	EnterCriticalSection(depth_host.lock);
	for (int i = 0; i < 3; i++)
	{
		copies.depth[i] = g_depth[i].Get();
		copies.like[i] = g_depth_like[i];
	}
	copies.tag = g_depth_tag;
	LeaveCriticalSection(depth_host.lock);
	return copies;
}

void depth_set_tag(const DepthTag &tag)
{
	EnterCriticalSection(depth_host.lock);
	g_depth_tag = tag;
	LeaveCriticalSection(depth_host.lock);
}

uint64_t depth_copies_taken()
{
	return g_depth_copies.exchange(0);
}

// What a depth format is copied into, so that the warp and the gun's mask can read it as numbers: the number
// format of the same family (a copy stays within one format family). False for a format not known here.
bool depth_copy_format(DXGI_FORMAT from, DXGI_FORMAT *to)
{
	switch (from)
	{
	case DXGI_FORMAT_R32_TYPELESS:
	case DXGI_FORMAT_D32_FLOAT:
	case DXGI_FORMAT_R32_FLOAT:
		*to = DXGI_FORMAT_R32_FLOAT;
		return true;
	case DXGI_FORMAT_R32G8X24_TYPELESS:
	case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
	case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
		*to = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
		return true;
	case DXGI_FORMAT_R16_TYPELESS:
	case DXGI_FORMAT_D16_UNORM:
	case DXGI_FORMAT_R16_UNORM:
		*to = DXGI_FORMAT_R16_UNORM;
		return true;
	default:
		return false;
	}
}

// On the game's own list, while the depth is as the game tagged it: the
// frame's depth is copied into a texture of ours, since the game draws the
// next frame's over it. (Under the lock.)
void depth_copy(uint32_t index, ID3D12GraphicsCommandList *list)
{
	const DepthTag tag = g_depth_tag;
	if (tag.texture == nullptr || *depth_host.device == nullptr || list == nullptr)
		return;
	const D3D12_RESOURCE_DESC desc = tag.texture->GetDesc();
	if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.SampleDesc.Count != 1)
		return;
	// Read as plain numbers where the format allows a copy into one that is.
	DXGI_FORMAT format = desc.Format;
	D3D12_RESOURCE_FLAGS flags = desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
	DXGI_FORMAT known;
	if (depth_copy_format(desc.Format, &known))
	{
		format = known;
		flags = D3D12_RESOURCE_FLAG_NONE;
	}
	const int slot = static_cast<int>(index % 3);
	const uint64_t like[3] = {desc.Width, desc.Height, static_cast<uint64_t>(format)};
	if (memcmp(like, g_depth_like, sizeof(like)) != 0)
	{
		for (ComPtr<ID3D12Resource> &old : g_depth)
			if (old != nullptr)
				depth_host.retire(old);
		memcpy(g_depth_like, like, sizeof(like));
		depth_host.forget_frames();
	}
	if (g_depth[slot] == nullptr)
	{
		g_depth[slot] = depth_host.make_texture(format, desc.Width, desc.Height, flags);
		if (g_depth[slot] == nullptr)
			return;
	}
	ID3D12Resource *ours = g_depth[slot].Get();
	const D3D12_RESOURCE_STATES tagged = static_cast<D3D12_RESOURCE_STATES>(tag.state);
	const bool readable = (tagged & D3D12_RESOURCE_STATE_COPY_SOURCE) != 0;
	D3D12_RESOURCE_BARRIER to[2] = {transition(ours, REST, D3D12_RESOURCE_STATE_COPY_DEST), transition(tag.texture, tagged, D3D12_RESOURCE_STATE_COPY_SOURCE)};
	D3D12_RESOURCE_BARRIER from[2] = {transition(ours, D3D12_RESOURCE_STATE_COPY_DEST, REST), transition(tag.texture, D3D12_RESOURCE_STATE_COPY_SOURCE, tagged)};
	list->ResourceBarrier(readable ? 1 : 2, to);
	D3D12_TEXTURE_COPY_LOCATION source = {}, target = {};
	source.pResource = tag.texture;
	source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	target.pResource = ours;
	target.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	list->CopyTextureRegion(&target, 0, 0, 0, &source, nullptr);
	list->ResourceBarrier(readable ? 1 : 2, from);
	depth_host.note_frame(index, slot, tag.size[0] != 0 ? tag.size[0] : static_cast<uint32_t>(desc.Width),
		tag.size[1] != 0 ? tag.size[1] : desc.Height);
	g_depth_copies.fetch_add(1, std::memory_order_relaxed);
}

// (Release stage (b2): the three copies and their record, the tag, the retired list and the frames' markers.)
void depth_forget()
{
	EnterCriticalSection(depth_host.lock);
	for (ComPtr<ID3D12Resource> &depth : g_depth)
		depth.Reset();
	memset(g_depth_like, 0, sizeof(g_depth_like));
	g_depth_tag = DepthTag{};
	depth_host.clear_retired();
	depth_host.forget_frames();
	LeaveCriticalSection(depth_host.lock);
}
