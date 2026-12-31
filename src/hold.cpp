#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "hold.h"
#include "passes.h"
#include "host.h"
#include "descriptor_layout.h"

using Microsoft::WRL::ComPtr;

// The state the hold's pictures are left in between uses (the add-on's REST; see framewarp.cpp).
static const D3D12_RESOURCE_STATES REST = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

// The module's binding to the rest of the add-on (one binding, made once at start-up; see hold.h).
static HoldHost hold_host;

void hold_bind(const HoldHost &binding)
{
	hold_host = binding;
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

static constexpr float HOLD_STILL = 0.01f;             // a pixel counts as stayed if no channel moved more than this (2 levels of 8 bits)
static const char HOLD_SOURCE[] = R"HLSL(
Texture2D<float4> current : register(t0);
Texture2D<float4> previous : register(t1);
RWTexture2D<float4> maskout : register(u0);
cbuffer how : register(b0) { float4 size_thresholds; float4 unused; }; // xy size, z stayed

float biggest(float3 d) { return max(d.r, max(d.g, d.b)); }
// The pixel at p is where it was in the frame before: nothing moved there on screen.
bool stayed(int2 p)
{
	p = clamp(p, int2(0, 0), int2(size_thresholds.xy) - 1);
	float4 c = current.Load(int3(p, 0));
	float4 s = previous.Load(int3(p, 0));
	return biggest(abs(c.rgb - s.rgb)) < size_thresholds.z;
}
[numthreads(8, 8, 1)]
void main(uint3 at : SV_DispatchThreadID)
{
	int2 p = int2(at.xy);
	if (p.x >= int(size_thresholds.x) || p.y >= int(size_thresholds.y))
		return;
	// One pixel of margin: the anti-aliased HUD edge next to an opaque HUD part then stays with the HUD.
	bool fixed = stayed(p) || stayed(p + int2(1, 0)) || stayed(p - int2(1, 0)) || stayed(p + int2(0, 1)) || stayed(p - int2(0, 1));
	maskout[p] = float4(0.0, 0.0, 0.0, fixed ? 1.0 : 0.0);
}
)HLSL";
static bool g_hold_tried = false, g_hold_ok = false;
static ComPtr<ID3D12RootSignature> g_hold_signature;
static ComPtr<ID3D12PipelineState> g_hold_pipeline;
// (The mask is in three textures in turn, like the frame's own: the add-on's layer can be reading the one from
// the last present while this present writes the next. g_hold_prev is the frame before, to compare with.)
static ComPtr<ID3D12Resource> g_hold_prev, g_hold_mask[3];
static int g_hold_slot = 2;
static uint64_t g_hold_like[3] = {};
static uint64_t g_hold_prev_us = 0, g_hold_mask_us = 0;
static double g_hold_step[2] = {};
static bool g_hold_prev_valid = false, g_hold_mask_valid = false, g_hold_said_used = false;

HoldHudObjects hold_hud_get()
{
	HoldHudObjects objects;
	objects.signature = g_hold_signature.Get();
	objects.pipeline = g_hold_pipeline.Get();
	objects.previous = g_hold_prev.Get();
	for (int i = 0; i < 3; i++)
		objects.masks[i] = g_hold_mask[i].Get();
	objects.slot = g_hold_slot;
	objects.mask_us = g_hold_mask_us;
	return objects;
}

HoldBuildState hold_hud_build_state()
{
	if (!g_hold_tried)
		return HoldBuildState::Untried;
	return g_hold_ok ? HoldBuildState::Ready : HoldBuildState::NotReady;
}

static void hold_hud_reset()
{
	g_hold_prev_valid = g_hold_mask_valid = false;
	g_hold_prev_us = g_hold_mask_us = 0;
	g_hold_step[0] = g_hold_step[1] = 0;
	g_hold_slot = 2;
	g_hold_said_used = false;
}

// (Let go of the pass's pictures: only when none of the add-on's lists is under way.)
void hold_hud_forget()
{
	g_hold_prev.Reset();
	for (int i = 0; i < 3; i++)
		g_hold_mask[i].Reset();
	memset(g_hold_like, 0, sizeof(g_hold_like));
	hold_hud_reset();
}

// (Stage (g): the pictures, the pass and the build state; the add-on's own lists are done by then.)
void hold_forget()
{
	hold_hud_forget();
	g_hold_tried = g_hold_ok = false;
	g_hold_signature.Reset();
	g_hold_pipeline.Reset();
}

bool hold_objects(uint32_t width, uint32_t height, DXGI_FORMAT written)
{
	if (!g_hold_tried)
	{
		g_hold_tried = true;
		ID3D12Device *device = hold_host.list_device != nullptr ? hold_host.list_device->Get() : nullptr;
		ComPtr<ID3DBlob> code, errors, blob;
		if (device != nullptr && SUCCEEDED(D3DCompile(HOLD_SOURCE, sizeof(HOLD_SOURCE) - 1, "hold", nullptr, nullptr, "main", "cs_5_0", 0, 0, &code, &errors)))
		{
			D3D12_DESCRIPTOR_RANGE ranges[2] = {};
			ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
			ranges[0].NumDescriptors = 2;
			ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
			ranges[1].NumDescriptors = 1;
			ranges[1].OffsetInDescriptorsFromTableStart = 2;
			D3D12_ROOT_PARAMETER parameters[2] = {};
			parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
			parameters[0].DescriptorTable.NumDescriptorRanges = 2;
			parameters[0].DescriptorTable.pDescriptorRanges = ranges;
			parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
			parameters[1].Constants.ShaderRegister = 0;
			parameters[1].Constants.Num32BitValues = 4;
			D3D12_ROOT_SIGNATURE_DESC desc = {};
			desc.NumParameters = 2;
			desc.pParameters = parameters;
			D3D12_COMPUTE_PIPELINE_STATE_DESC state = {};
			if (SUCCEEDED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors)) &&
				SUCCEEDED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&g_hold_signature))))
			{
				state.pRootSignature = g_hold_signature.Get();
				state.CS = {code->GetBufferPointer(), code->GetBufferSize()};
				g_hold_ok = SUCCEEDED(device->CreateComputePipelineState(&state, IID_PPV_ARGS(&g_hold_pipeline))) && pass_objects();
			}
		}
		if (!g_hold_ok)
			say("Frame Warp: the HUD-holding pass could not be made%s%s", errors != nullptr ? ": " : "",
				errors != nullptr ? static_cast<const char *>(errors->GetBufferPointer()) : "");
	}
	if (!g_hold_ok)
		return false;
	const uint64_t like[3] = {width, height, static_cast<uint64_t>(written)};
	if (memcmp(like, g_hold_like, sizeof(like)) != 0 || g_hold_prev == nullptr)
	{
		if (hold_host.retire == nullptr || hold_host.make_texture == nullptr)
			return false;
		if (g_hold_prev != nullptr)
			hold_host.retire(g_hold_prev);
		for (int i = 0; i < 3; i++)
			if (g_hold_mask[i] != nullptr)
				hold_host.retire(g_hold_mask[i]);
		memset(g_hold_like, 0, sizeof(g_hold_like));
		hold_hud_reset();
		g_hold_prev = hold_host.make_texture(written, width, height, D3D12_RESOURCE_FLAG_NONE);
		bool made = g_hold_prev != nullptr;
		for (int i = 0; i < 3; i++)
		{
			g_hold_mask[i] = hold_host.make_texture(DXGI_FORMAT_R8G8B8A8_UNORM, width, height, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
			made = made && g_hold_mask[i] != nullptr;
		}
		if (!made)
			return false;
		memcpy(g_hold_like, like, sizeof(like));
	}
	return true;
}

// On `list` (the warp's own), with the frame just copied into `colour`: the pixels that stayed since the frame
// before are marked and the mask for the shader warp is returned, or false if there is none yet. `raw_turn` is
// how far the mouse turned the view since this frame's own camera (not the input delay's): it was the turn from
// the frame before to this one when the last present saved it, and decides whether the scene moved enough to
// tell HUD from background (see hold.h). The picture handed to the warp is always this frame itself (colour).
bool hold_hud_frame(ID3D12GraphicsCommandList *list, ID3D12DescriptorHeap *views, ID3D12Resource *colour, const double raw_turn[2], uint32_t width, uint32_t height,
	DXGI_FORMAT written, uint64_t now, ID3D12Resource **mask)
{
	*mask = nullptr;
	if (!hold_objects(width, height, written))
		return false;
	const double turned_deg = std::sqrt(g_hold_step[0] * g_hold_step[0] + g_hold_step[1] * g_hold_step[1]) * 57.29577951308232;
	if (g_hold_prev_valid && now >= g_hold_prev_us && now - g_hold_prev_us <= HOLD_GAP_US && turned_deg >= HOLD_TURN_DEG)
	{
		const int slot = (g_hold_slot + 1) % 3;
		ID3D12Device *device = hold_host.list_device->Get();
		const uint32_t step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
		D3D12_CPU_DESCRIPTOR_HANDLE at = views->GetCPUDescriptorHandleForHeapStart();
		at.ptr += static_cast<uint64_t>(warp_views::hold.first) * step;
		for (ID3D12Resource *read : {colour, g_hold_prev.Get()})
		{
			device->CreateShaderResourceView(read, nullptr, at);
			at.ptr += step;
		}
		device->CreateUnorderedAccessView(g_hold_mask[slot].Get(), nullptr, nullptr, at);
		D3D12_GPU_DESCRIPTOR_HANDLE table = views->GetGPUDescriptorHandleForHeapStart();
		table.ptr += static_cast<uint64_t>(warp_views::hold.first) * step;
		ID3D12DescriptorHeap *heaps[] = {views};
		list->SetDescriptorHeaps(1, heaps);
		list->SetComputeRootSignature(g_hold_signature.Get());
		list->SetPipelineState(g_hold_pipeline.Get());
		list->SetComputeRootDescriptorTable(0, table);
		const float how[4] = {static_cast<float>(width), static_cast<float>(height), HOLD_STILL, 0};
		list->SetComputeRoot32BitConstants(1, 4, how, 0);
		D3D12_RESOURCE_BARRIER to = transition(g_hold_mask[slot].Get(), REST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		list->ResourceBarrier(1, &to);
		list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
		D3D12_RESOURCE_BARRIER from = transition(g_hold_mask[slot].Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, REST);
		list->ResourceBarrier(1, &from);
		g_hold_slot = slot;
		g_hold_mask_valid = true;
		g_hold_mask_us = now;
	}
	// This frame becomes the one the next is compared with.
	D3D12_RESOURCE_BARRIER to[2] = {transition(colour, REST, D3D12_RESOURCE_STATE_COPY_SOURCE),
		transition(g_hold_prev.Get(), REST, D3D12_RESOURCE_STATE_COPY_DEST)};
	list->ResourceBarrier(2, to);
	list->CopyResource(g_hold_prev.Get(), colour);
	D3D12_RESOURCE_BARRIER from[2] = {transition(colour, D3D12_RESOURCE_STATE_COPY_SOURCE, REST),
		transition(g_hold_prev.Get(), D3D12_RESOURCE_STATE_COPY_DEST, REST)};
	list->ResourceBarrier(2, from);
	g_hold_prev_valid = true;
	g_hold_prev_us = now;
	g_hold_step[0] = raw_turn[0];
	g_hold_step[1] = raw_turn[1];
	if (!g_hold_mask_valid || g_hold_slot < 0 || g_hold_slot >= 3 || g_hold_mask[g_hold_slot] == nullptr ||
		now < g_hold_mask_us || now - g_hold_mask_us > HOLD_KEEP_US)
		return false;
	*mask = g_hold_mask[g_hold_slot].Get();
	if (!g_hold_said_used)
	{
		g_hold_said_used = true;
		say("Frame Warp: holding the HUD still (%s): marked by what stayed while the world moved; the game's own pixels are laid back where the mark is and the warp never samples them",
			turned_deg >= HOLD_TURN_DEG ? "fresh mark" : "mark kept, the view barely turns");
	}
	return true;
}

