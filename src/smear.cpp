#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "smear.h"
#include "passes.h"
#include "host.h"
#include "descriptor_layout.h"

using Microsoft::WRL::ComPtr;

// The state the smear's picture is left in between uses (the add-on's REST; see framewarp.cpp).
static const D3D12_RESOURCE_STATES REST = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

// The module's binding to the rest of the add-on (one binding, made once at start-up; see smear.h).
static SmearHost smear_host;

void smear_bind(const SmearHost &binding)
{
	smear_host = binding;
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

// A smear over the edge the warp had to make up. (The add-on's own, not NVIDIA's; asked for on 2026-12-12 to hide
// that edge better. Off at 0 in the menu.) When the picture is turned, the strip that comes into view at the
// screen's edge was never drawn: NVIDIA's runtime fills it in. Which pixels those are is worked out from the same
// two cameras its warp runs with (the card reads them from the same buffer, written as late as the warp's own):
// a pixel is made up where the place it came from lies outside the picture that was drawn. Those pixels, and a few
// next to them so that no line shows where they begin, are smeared along the way the picture moved, with what is
// drawn further in. Nothing else of the picture is touched, and the HUD is left out of it.
static const char SMEAR_SOURCE[] =
	"Texture2D<float4> picture : register(t0);\n"
	"Texture2D<float4> cover : register(t1);\n"
	"RWTexture2D<float4> smeared : register(u0);\n"
	"cbuffer cameras : register(b0) { row_major float4x4 to_drawn; row_major float4x4 from_drawn; };\n"
	"cbuffer how : register(b1) { float2 size; float far_z; float strength; float covered; float3 unused; };\n"
	"[numthreads(8, 8, 1)]\n"
	"void main(uint3 id : SV_DispatchThreadID)\n"
	"{\n"
	"	float4 here = picture[id.xy];\n"
	"	float2 at = float2(id.xy) + 0.5;\n"
	"	float2 ndc = float2(at.x / size.x * 2.0 - 1.0, 1.0 - at.y / size.y * 2.0);\n"
	"	float4 from = mul(float4(ndc, far_z, 1.0), to_drawn);\n"
	"	float2 came = from.w > 1e-6 ? from.xy / from.w : ndc * 4.0;\n"
	"	float2 moved = float2(came.x - ndc.x, ndc.y - came.y) * size * 0.5;\n"
	"	float shift = length(moved);\n"
	"	float over = max((abs(came.x) - 1.0) * size.x, (abs(came.y) - 1.0) * size.y) * 0.5;\n"
	"	float soft = max(3.0, shift * 0.2);\n"
	"	float made_up = smoothstep(-soft, soft, over) * (1.0 - covered * cover[id.xy].a);\n"
	"	if (made_up <= 0.001 || shift < 0.5)\n"
	"	{\n"
	"		smeared[id.xy] = here;\n"
	"		return;\n"
	"	}\n"
	"	float2 inward = -moved / shift;\n"
	"	float reach = min(max(shift, over) * (0.5 + strength), 240.0);\n"
	"	float noise = frac(52.9829189 * frac(dot(at, float2(0.06711056, 0.00583715))));\n"
	"	float3 sum = 0.0;\n"
	"	float weight = 0.0;\n"
	"	for (int i = 0; i < 16; i++)\n"
	"	{\n"
	"		float2 p = at + inward * reach * ((i + noise) / 16.0 * 1.5 - 0.5);\n"
	"		int2 q = clamp(int2(p), int2(0, 0), int2(size) - 1);\n"
	"		float w = 1.0 - covered * cover[q].a;\n"
	"		sum += picture[q].rgb * w;\n"
	"		weight += w;\n"
	"	}\n"
	"	float3 smear = weight > 0.01 ? sum / weight : here.rgb;\n"
	"	smeared[id.xy] = float4(lerp(here.rgb, smear, made_up), here.a);\n"
	"}\n";
static ComPtr<ID3D12RootSignature> g_smear_signature;
static ComPtr<ID3D12PipelineState> g_smear_pipeline;
static ComPtr<ID3D12Resource> g_smeared;
static uint64_t g_smeared_like[3] = {};
static bool g_smear_tried = false;

SmearObjects smear_get()
{
	SmearObjects objects;
	objects.signature = g_smear_signature.Get();
	objects.pipeline = g_smear_pipeline.Get();
	objects.picture = g_smeared.Get();
	return objects;
}

SmearBuildState smear_build_state()
{
	if (!g_smear_tried)
		return SmearBuildState::Untried;
	return g_smear_pipeline != nullptr && g_smeared != nullptr ? SmearBuildState::Ready : SmearBuildState::NotReady;
}

// The edge's smear: its pass (two pictures read, one written, the warp's cameras, and eight numbers) and its picture.
bool smear_objects(DXGI_FORMAT format, uint64_t width, uint32_t height)
{
	if (!pass_objects())
		return false;
	ID3D12Device *device = smear_host.list_device != nullptr ? smear_host.list_device->Get() : nullptr;
	if (device == nullptr)
		return false;
	if (!g_smear_tried)
	{
		g_smear_tried = true;
		ComPtr<ID3DBlob> code, errors, blob;
		if (FAILED(D3DCompile(SMEAR_SOURCE, sizeof(SMEAR_SOURCE) - 1, "smear", nullptr, nullptr, "main", "cs_5_0", 0, 0, &code, &errors)))
		{
			say("Frame Warp: the pass '%s' did not compile: %s", "smear", errors != nullptr ? static_cast<const char *>(errors->GetBufferPointer()) : "?");
			return false;
		}
		D3D12_DESCRIPTOR_RANGE ranges[2] = {};
		ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
		ranges[0].NumDescriptors = 2;
		ranges[0].OffsetInDescriptorsFromTableStart = 0;
		ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
		ranges[1].NumDescriptors = 1;
		ranges[1].OffsetInDescriptorsFromTableStart = 2;
		D3D12_ROOT_PARAMETER parameters[3] = {};
		parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
		parameters[0].DescriptorTable.NumDescriptorRanges = 2;
		parameters[0].DescriptorTable.pDescriptorRanges = ranges;
		parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
		parameters[1].Descriptor.ShaderRegister = 0;
		parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
		parameters[2].Constants.ShaderRegister = 1;
		parameters[2].Constants.Num32BitValues = 8;
		D3D12_ROOT_SIGNATURE_DESC desc = {};
		desc.NumParameters = 3;
		desc.pParameters = parameters;
		D3D12_COMPUTE_PIPELINE_STATE_DESC state = {};
		if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors)) ||
			FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&g_smear_signature))))
			return false;
		state.pRootSignature = g_smear_signature.Get();
		state.CS = {code->GetBufferPointer(), code->GetBufferSize()};
		if (FAILED(device->CreateComputePipelineState(&state, IID_PPV_ARGS(&g_smear_pipeline))))
			g_smear_pipeline.Reset();
	}
	if (g_smear_pipeline == nullptr)
		return false;
	const uint64_t like[3] = {width, height, static_cast<uint64_t>(format)};
	if (memcmp(like, g_smeared_like, sizeof(like)) != 0 || g_smeared == nullptr)
	{
		if (g_smeared != nullptr)
		{
			if (smear_host.retire == nullptr)
				return false;
			smear_host.retire(g_smeared);
		}
		if (smear_host.make_texture == nullptr)
			return false;
		g_smeared = smear_host.make_texture(format, width, height, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
		memcpy(g_smeared_like, like, sizeof(like));
	}
	return g_smeared != nullptr;
}

void smear_forget()
{
	g_smear_signature.Reset();
	g_smear_pipeline.Reset();
	g_smeared.Reset();
	memset(g_smeared_like, 0, sizeof(g_smeared_like));
	g_smear_tried = false;
}

// On `list`: the warped picture into g_smeared, its made-up edge smeared. (Both rest before and after.)
void smear_edge(ID3D12GraphicsCommandList *list, ID3D12DescriptorHeap *views, ID3D12Resource *cameras, ID3D12Resource *picture,
	ID3D12Resource *cover, uint32_t width, uint32_t height, bool depth_inverted, float strength)
{
	ID3D12Device *device = smear_host.list_device->Get();
	const uint32_t step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	D3D12_CPU_DESCRIPTOR_HANDLE at = views->GetCPUDescriptorHandleForHeapStart();
	at.ptr += static_cast<uint64_t>(warp_views::smear.first) * step;
	device->CreateShaderResourceView(picture, nullptr, at);
	at.ptr += step;
	device->CreateShaderResourceView(cover != nullptr ? cover : picture, nullptr, at);
	at.ptr += step;
	device->CreateUnorderedAccessView(g_smeared.Get(), nullptr, nullptr, at);
	D3D12_GPU_DESCRIPTOR_HANDLE table = views->GetGPUDescriptorHandleForHeapStart();
	table.ptr += static_cast<uint64_t>(warp_views::smear.first) * step;
	const float numbers[8] = {static_cast<float>(width), static_cast<float>(height), depth_inverted ? 1e-5f : 0.99999f, strength, cover != nullptr ? 1.0f : 0.0f, 0, 0, 0};
	ID3D12DescriptorHeap *heaps[] = {views};
	list->SetDescriptorHeaps(1, heaps);
	list->SetComputeRootSignature(g_smear_signature.Get());
	list->SetPipelineState(g_smear_pipeline.Get());
	list->SetComputeRootDescriptorTable(0, table);
	list->SetComputeRootConstantBufferView(1, cameras->GetGPUVirtualAddress());
	list->SetComputeRoot32BitConstants(2, 8, numbers, 0);
	D3D12_RESOURCE_BARRIER barrier = transition(g_smeared.Get(), REST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	list->ResourceBarrier(1, &barrier);
	list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
	barrier = transition(g_smeared.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, REST);
	list->ResourceBarrier(1, &barrier);
}
