#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "back_bridge.h"
#include "host.h"

using Microsoft::WRL::ComPtr;

// The state the bridge is left in between frames (the add-on's REST; see framewarp.cpp).
static const D3D12_RESOURCE_STATES REST = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

// The module's binding to the rest of the add-on (one binding, made once at start-up; see back_bridge.h).
static BackBridgeHost back_host;

void back_bind(const BackBridgeHost &binding)
{
	back_host = binding;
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

// --- The bridge to a BGRA back buffer -------------------------------------------------------------
// A BGRA buffer is not a format the warp's passes hold: our own pictures are RGBA. A BGRA back buffer is therefore
// copied into our picture by a compute pass, and our picture into the buffer by a small graphics pass, texel for
// texel, through views made with the buffer's own channel order. An sRGB buffer's views are made as plain UNORM,
// so its stored values come across unchanged (no sRGB decode/encode in between).

static const char BACK_READ_SOURCE[] =
	"Texture2D<float4> from : register(t0);\n"
	"RWTexture2D<float4> into : register(u0);\n"
	"[numthreads(8, 8, 1)]\n"
	"void main(uint3 id : SV_DispatchThreadID)\n"
	"{\n"
	"	uint w, h;\n"
	"	from.GetDimensions(w, h);\n"
	"	if (id.x >= w || id.y >= h)\n"
	"		return;\n"
	"	into[id.xy] = from.Load(int3(id.xy, 0));\n"
	"}\n";
// (The full-screen triangle: three vertices at its corners, no vertex buffer.)
static const char BACK_WRITE_VS[] =
	"void main(uint id : SV_VertexID, out float4 at : SV_Position)\n"
	"{\n"
	"	at = float4(float((id << 1) & 2) * 2.0 - 1.0, 1.0 - float(id & 2) * 2.0, 0.0, 1.0);\n"
	"}\n";
static const char BACK_WRITE_PS[] =
	"Texture2D<float4> picture : register(t0);\n"
	"float4 main(float4 at : SV_Position) : SV_Target0\n"
	"{\n"
	"	return picture.Load(int3(int2(at.xy), 0));\n"
	"}\n";

// The bridge's own passes and views: the compute pass that reads a BGRA buffer into our picture, and the graphics
// pass that writes our picture into a BGRA buffer. Never remade (the card's device is made once per game here, as
// with pass_objects).
struct BackBridge
{
	bool tried = false, ready = false;
	ComPtr<ID3D12RootSignature> read_signature, write_signature;
	ComPtr<ID3D12PipelineState> read_pipeline, write_pipeline;
	ComPtr<ID3D12DescriptorHeap> views[4];  // two each: an SRV then a UAV (taken in turn, as Own's slots)
	ComPtr<ID3D12DescriptorHeap> targets;   // four render targets (one for each bundle)
};
static BackBridge g_back_bridge;

BackBridgeObjects back_get()
{
	BackBridgeObjects objects;
	objects.read_signature = g_back_bridge.read_signature.Get();
	objects.write_signature = g_back_bridge.write_signature.Get();
	objects.read_pipeline = g_back_bridge.read_pipeline.Get();
	objects.write_pipeline = g_back_bridge.write_pipeline.Get();
	for (int i = 0; i < 4; i++)
		objects.views[i] = g_back_bridge.views[i].Get();
	objects.targets = g_back_bridge.targets.Get();
	return objects;
}

BackBridgeState back_build_state()
{
	if (!g_back_bridge.tried)
		return BackBridgeState::Untried;
	return g_back_bridge.ready ? BackBridgeState::Ready : BackBridgeState::NotReady;
}

bool back_objects()
{
	if (g_back_bridge.tried)
		return g_back_bridge.ready;
	g_back_bridge.tried = true;
	ID3D12Device *device = back_host.list_device != nullptr ? back_host.list_device->Get() : nullptr;
	if (device == nullptr)
		return false;
	ComPtr<ID3DBlob> code, errors, blob, vs_code, ps_code;
	if (FAILED(D3DCompile(BACK_READ_SOURCE, sizeof(BACK_READ_SOURCE) - 1, "back read", nullptr, nullptr, "main", "cs_5_0", 0, 0, &code, &errors)))
	{
		say("Frame Warp: the pass 'back read' did not compile: %s", errors != nullptr ? static_cast<const char *>(errors->GetBufferPointer()) : "?");
		return false;
	}
	if (FAILED(D3DCompile(BACK_WRITE_VS, sizeof(BACK_WRITE_VS) - 1, "back write", nullptr, nullptr, "main", "vs_5_0", 0, 0, &vs_code, &errors)) ||
		FAILED(D3DCompile(BACK_WRITE_PS, sizeof(BACK_WRITE_PS) - 1, "back write", nullptr, nullptr, "main", "ps_5_0", 0, 0, &ps_code, &errors)))
	{
		say("Frame Warp: the pass 'back write' did not compile: %s", errors != nullptr ? static_cast<const char *>(errors->GetBufferPointer()) : "?");
		return false;
	}
	{
		D3D12_DESCRIPTOR_RANGE ranges[2] = {};
		ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
		ranges[0].NumDescriptors = 1;
		ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
		ranges[1].NumDescriptors = 1;
		ranges[1].OffsetInDescriptorsFromTableStart = 1;
		D3D12_ROOT_PARAMETER parameter = {};
		parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
		parameter.DescriptorTable.NumDescriptorRanges = 2;
		parameter.DescriptorTable.pDescriptorRanges = ranges;
		D3D12_ROOT_SIGNATURE_DESC desc = {};
		desc.NumParameters = 1;
		desc.pParameters = &parameter;
		if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors)) ||
			FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&g_back_bridge.read_signature))))
			return false;
	}
	{
		D3D12_DESCRIPTOR_RANGE range = {};
		range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
		range.NumDescriptors = 1;
		D3D12_ROOT_PARAMETER parameter = {};
		parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
		parameter.DescriptorTable.NumDescriptorRanges = 1;
		parameter.DescriptorTable.pDescriptorRanges = &range;
		parameter.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
		D3D12_ROOT_SIGNATURE_DESC desc = {};
		desc.NumParameters = 1;
		desc.pParameters = &parameter;
		if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors)) ||
			FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&g_back_bridge.write_signature))))
			return false;
	}
	{
		D3D12_COMPUTE_PIPELINE_STATE_DESC state = {};
		state.pRootSignature = g_back_bridge.read_signature.Get();
		state.CS = {code->GetBufferPointer(), code->GetBufferSize()};
		if (FAILED(device->CreateComputePipelineState(&state, IID_PPV_ARGS(&g_back_bridge.read_pipeline))))
			return false;
	}
	{
		D3D12_GRAPHICS_PIPELINE_STATE_DESC state = {};
		state.pRootSignature = g_back_bridge.write_signature.Get();
		state.VS = {vs_code->GetBufferPointer(), vs_code->GetBufferSize()};
		state.PS = {ps_code->GetBufferPointer(), ps_code->GetBufferSize()};
		state.BlendState.RenderTarget[0].BlendEnable = FALSE;
		state.BlendState.RenderTarget[0].SrcBlend = D3D12_BLEND_ONE;
		state.BlendState.RenderTarget[0].DestBlend = D3D12_BLEND_ZERO;
		state.BlendState.RenderTarget[0].BlendOp = D3D12_BLEND_OP_ADD;
		state.BlendState.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_ONE;
		state.BlendState.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_ZERO;
		state.BlendState.RenderTarget[0].BlendOpAlpha = D3D12_BLEND_OP_ADD;
		state.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
		state.SampleMask = UINT_MAX;
		state.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
		state.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
		state.RasterizerState.DepthClipEnable = TRUE;
		state.DepthStencilState.DepthEnable = FALSE;
		state.DepthStencilState.StencilEnable = FALSE;
		state.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
		state.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
		state.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
		state.NumRenderTargets = 1;
		state.RTVFormats[0] = DXGI_FORMAT_B8G8R8A8_UNORM;
		state.SampleDesc.Count = 1;
		if (FAILED(device->CreateGraphicsPipelineState(&state, IID_PPV_ARGS(&g_back_bridge.write_pipeline))))
			return false;
	}
	for (ComPtr<ID3D12DescriptorHeap> &views : g_back_bridge.views)
	{
		D3D12_DESCRIPTOR_HEAP_DESC heap = {};
		heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
		heap.NumDescriptors = 2;
		heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
		if (FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&views))))
			return false;
	}
	{
		D3D12_DESCRIPTOR_HEAP_DESC heap = {};
		heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
		heap.NumDescriptors = 4;
		if (FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&g_back_bridge.targets))))
			return false;
	}
	g_back_bridge.ready = true;
	return true;
}

void back_forget()
{
	g_back_bridge = BackBridge{};
}

// On `list`: `back` (in `back_state`) copied into `colour` (in REST), texel for texel, by the compute pass. The
// view on the buffer names the buffer's own channel order as plain UNORM, so its stored values come across as they
// are. Leaves `colour` in REST and `back` back in `back_state`.
void back_to_colour(ID3D12GraphicsCommandList *list, ID3D12DescriptorHeap *views, ID3D12Resource *colour, ID3D12Resource *back,
	uint64_t width, uint32_t height, D3D12_RESOURCE_STATES back_state)
{
	ID3D12Device *device = back_host.list_device->Get();
	const uint32_t step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	D3D12_CPU_DESCRIPTOR_HANDLE at = views->GetCPUDescriptorHandleForHeapStart();
	D3D12_SHADER_RESOURCE_VIEW_DESC read = {};
	read.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	read.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
	read.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	read.Texture2D.MipLevels = 1;
	device->CreateShaderResourceView(back, &read, at);
	at.ptr += step;
	device->CreateUnorderedAccessView(colour, nullptr, nullptr, at);
	ID3D12DescriptorHeap *heaps[] = {views};
	list->SetDescriptorHeaps(1, heaps);
	list->SetComputeRootSignature(g_back_bridge.read_signature.Get());
	list->SetPipelineState(g_back_bridge.read_pipeline.Get());
	list->SetComputeRootDescriptorTable(0, views->GetGPUDescriptorHandleForHeapStart());
	D3D12_RESOURCE_BARRIER barriers[2] = {transition(back, back_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
		transition(colour, REST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS)};
	list->ResourceBarrier(2, barriers);
	list->Dispatch(static_cast<uint32_t>((width + 7) / 8), (height + 7) / 8, 1);
	barriers[0] = transition(colour, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, REST);
	barriers[1] = transition(back, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, back_state);
	list->ResourceBarrier(2, barriers);
}

// On `list`: `picture` (in PIXEL_SHADER_RESOURCE) drawn into `back` (in RENDER_TARGET), texel for texel, by the
// graphics pass, with the bridge's views at `slot`.
static void colour_to_back(ID3D12GraphicsCommandList *list, ID3D12DescriptorHeap *views, uint32_t slot, ID3D12Resource *picture, ID3D12Resource *back,
	uint64_t width, uint32_t height)
{
	ID3D12Device *device = back_host.list_device->Get();
	D3D12_CPU_DESCRIPTOR_HANDLE at = views->GetCPUDescriptorHandleForHeapStart();
	device->CreateShaderResourceView(picture, nullptr, at);
	D3D12_CPU_DESCRIPTOR_HANDLE target = g_back_bridge.targets->GetCPUDescriptorHandleForHeapStart();
	target.ptr += static_cast<uint64_t>(slot & 3) * device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
	D3D12_RENDER_TARGET_VIEW_DESC rtv = {};
	rtv.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	rtv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
	device->CreateRenderTargetView(back, &rtv, target);
	ID3D12DescriptorHeap *heaps[] = {views};
	list->SetDescriptorHeaps(1, heaps);
	list->SetGraphicsRootSignature(g_back_bridge.write_signature.Get());
	list->SetPipelineState(g_back_bridge.write_pipeline.Get());
	list->SetGraphicsRootDescriptorTable(0, views->GetGPUDescriptorHandleForHeapStart());
	list->OMSetRenderTargets(1, &target, FALSE, nullptr);
	D3D12_VIEWPORT viewport = {0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
	D3D12_RECT scissor = {0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
	list->RSSetViewports(1, &viewport);
	list->RSSetScissorRects(1, &scissor);
	list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	list->DrawInstanced(3, 1, 0, 0);
}

// On `list`: the picture to show (in COPY_SOURCE) into the back buffer, which is in COPY_DEST for a back buffer
// of the picture's own format (copied into) and in RENDER_TARGET for a BGRA one (drawn into). Either way the
// picture is left in COPY_SOURCE.
void put_on_back(ID3D12GraphicsCommandList *list, uint32_t slot, ID3D12Resource *picture, ID3D12Resource *back, uint64_t width, uint32_t height, bool bgra)
{
	if (!bgra)
	{
		list->CopyResource(back, picture);
		return;
	}
	D3D12_RESOURCE_BARRIER to = transition(picture, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	list->ResourceBarrier(1, &to);
	colour_to_back(list, g_back_bridge.views[slot & 3].Get(), slot, picture, back, width, height);
	to = transition(picture, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
	list->ResourceBarrier(1, &to);
}
