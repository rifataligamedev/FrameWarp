#include "shaderwarp.h"
#include "latewarp.h"
#include <DirectXMath.h>
#include <d3dcompiler.h>
#include <cstdio>
#include <cstring>

// The add-on's passes live in framewarp.cpp; this is the one the add-on uses when NVIDIA's runtime is not available.
#include "shaderwarp_shader.inl"

namespace {
constexpr uint32_t kRing = 16;                 // descriptor sets and camera buffers in flight
constexpr uint32_t kDescriptors = kRing * 9;  // 7 SRVs (t0..t6) + 2 UAVs (u0, u1) per set

// The shader sees four float4s at b0..b3 (size.xy, depth_size.xy, mask_size.xy, flags), so each field here must take
// four slots: the sizes live in .xy and .zw is padding. (Packed as 2-float arrays, flags[2] would be read as
// mask_size.x and every pixel would look masked.)
struct How
{
    float size[4], depth_size[4], mask_size[4], flags[4];
};
static_assert(sizeof(How) == 64, "16 root constants expected");

// The optional motion-vector constants at b1 (40 root constants). The byte order matches the CBUFFER in
// shaderwarp_shader.inl: extent.xy, decode, alpha; invalid, jittered, camera-included; jitter delta; rotation;
// projection diagonal; tile/acceptance constants.
struct MvGpu
{
    float extent[4], pars[4], jitter[4], rotation[16], proj[4], gate[4], gate2[4];
};
static_assert(sizeof(MvGpu) == 160, "40 root constants expected");

D3D12_RESOURCE_BARRIER transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = before;
    barrier.Transition.StateAfter = after;
    return barrier;
}
}  // namespace

ShaderWarp::ShaderWarp() = default;
ShaderWarp::~ShaderWarp() = default;

bool ShaderWarp::build()
{
    ID3D12Device* device = device_;
    Microsoft::WRL::ComPtr<ID3DBlob> code, tile_code, errors, blob;
    if (FAILED(D3DCompile(WARP_SOURCE, sizeof(WARP_SOURCE) - 1, "shaderwarp", nullptr, nullptr, "main", "cs_5_0", 0, 0, &code, &errors)))
    {
        char buf[400];
        snprintf(buf, sizeof(buf), "the warp shader did not compile: %s",
                 errors != nullptr ? static_cast<const char*>(errors->GetBufferPointer()) : "?");
        status_ = buf;
        logf("Frame Warp: shader warp: %s", buf);
        return false;
    }
    errors.Reset();
    if (FAILED(D3DCompile(WARP_SOURCE, sizeof(WARP_SOURCE) - 1, "shaderwarp", nullptr, nullptr, "tile_main", "cs_5_0", 0, 0, &tile_code, &errors)))
    {
        char buf[400];
        snprintf(buf, sizeof(buf), "the warp tile shader did not compile: %s",
                 errors != nullptr ? static_cast<const char*>(errors->GetBufferPointer()) : "?");
        status_ = buf;
        logf("Frame Warp: shader warp: %s", buf);
        return false;
    }

    D3D12_DESCRIPTOR_RANGE ranges[2] = {};
    ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    ranges[0].NumDescriptors = 7;
    ranges[0].OffsetInDescriptorsFromTableStart = 0;
    ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    ranges[1].NumDescriptors = 2;
    ranges[1].OffsetInDescriptorsFromTableStart = 7;

    // (The target camera comes from the b2 buffer alone, which the add-on can rewrite at the gate after the present,
    // so the shader has no present-time copy of it. b1 holds the optional motion-vector constants.)
    D3D12_ROOT_PARAMETER parameters[4] = {};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[0].DescriptorTable.NumDescriptorRanges = 2;
    parameters[0].DescriptorTable.pDescriptorRanges = ranges;
    parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[1].Constants.ShaderRegister = 0;  // b0: sizes and flags
    parameters[1].Constants.Num32BitValues = 16;
    parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[2].Constants.ShaderRegister = 1;  // b1: motion-vector constants
    parameters[2].Constants.Num32BitValues = 40;
    parameters[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    parameters[3].Descriptor.ShaderRegister = 2;  // b2: M and inverse(M), 128 bytes

    D3D12_STATIC_SAMPLER_DESC sampler = {};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.MipLODBias = 0;
    sampler.MaxAnisotropy = 1;
    sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    sampler.BorderColor = D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
    sampler.MinLOD = 0;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    sampler.ShaderRegister = 0;
    sampler.RegisterSpace = 0;
    sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_ROOT_SIGNATURE_DESC desc = {};
    desc.NumParameters = 4;
    desc.pParameters = parameters;
    desc.NumStaticSamplers = 1;
    desc.pStaticSamplers = &sampler;
    desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

    if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors)) ||
        FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&signature_))))
    {
        status_ = "root signature failed";
        logf("Frame Warp: shader warp: %s", status_.c_str());
        return false;
    }

    D3D12_COMPUTE_PIPELINE_STATE_DESC state = {};
    state.pRootSignature = signature_.Get();
    state.CS = {code->GetBufferPointer(), code->GetBufferSize()};
    if (FAILED(device->CreateComputePipelineState(&state, IID_PPV_ARGS(&pipeline_))))
    {
        status_ = "pipeline state failed";
        logf("Frame Warp: shader warp: %s", status_.c_str());
        return false;
    }
    state.CS = {tile_code->GetBufferPointer(), tile_code->GetBufferSize()};
    if (FAILED(device->CreateComputePipelineState(&state, IID_PPV_ARGS(&tile_pipeline_))))
    {
        status_ = "tile pipeline state failed";
        logf("Frame Warp: shader warp: %s", status_.c_str());
        return false;
    }

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.NumDescriptors = kDescriptors;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap_))))
    {
        status_ = "descriptor heap failed";
        logf("Frame Warp: shader warp: %s", status_.c_str());
        return false;
    }

    // Camera buffers for the calls that hand over the four matrices and no Latewarp.MatrixBuffer (128 bytes each; 256-byte stride).
    D3D12_HEAP_PROPERTIES props = {};
    props.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC buffer = {};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = kRing * 256;
    buffer.Height = 1;
    buffer.DepthOrArraySize = 1;
    buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(device->CreateCommittedResource(&props, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&upload_))) ||
        FAILED(upload_->Map(0, nullptr, reinterpret_cast<void**>(&upload_map_))))
    {
        status_ = "camera buffer failed";
        logf("Frame Warp: shader warp: %s", status_.c_str());
        return false;
    }
    return true;
}

// Lets go of everything made on the device (not the device itself or the record of whether it was tried).
void ShaderWarp::drop()
{
    if (upload_ != nullptr && upload_map_ != nullptr)
        upload_->Unmap(0, nullptr);
    upload_map_ = nullptr;
    upload_.Reset();
    heap_.Reset();
    tile_pipeline_.Reset();
    pipeline_.Reset();
    signature_.Reset();
    slot_ = 0;
    ready_ = false;
}

bool ShaderWarp::init(ID3D12Device* device, const std::wstring& logDir)
{
    (void)logDir;
    if (device == nullptr)
    {
        drop();
        device_ = nullptr;
        tried_ = false;
        status_ = "no device";
        return false;
    }
    if (device != device_)
    {
        // (Another device: whatever was made belongs to the one before, and goes with it.)
        drop();
        device_ = device;
        tried_ = false;
    }
    if (ready_ || tried_)
        return ready_;
    tried_ = true;
    ready_ = build();
    if (ready_)
    {
        status_ = "ready";
        logf("Frame Warp: shader warp ready (compute shader; no NVIDIA runtime needed)");
    }
    else
        drop();
    return ready_;
}

void ShaderWarp::releaseFeature()
{
    // (The pipeline is not kept for the next evaluation: it is built again when one comes, or by init. Nothing is
    // kept per size or per frame either.)
    drop();
    tried_ = false;
    status_ = "released";
}

void ShaderWarp::releaseDevice()
{
    drop();
    device_ = nullptr;
    tried_ = false;
    status_ = "no device";
}

bool ShaderWarp::evaluate(ID3D12GraphicsCommandList* list, const WarpInputs& in)
{
    if (!ready_)
    {
        // (Let go of by releaseFeature since the last evaluation: build again for the device this object knows, once.)
        if (device_ == nullptr || tried_ || list == nullptr)
            return false;
        tried_ = true;
        ready_ = build();
        if (!ready_)
        {
            drop();
            return false;
        }
        status_ = "ready";
        logf("Frame Warp: shader warp ready (compute shader; no NVIDIA runtime needed)");
    }
    // A pure turn reads no depth at all (flags.z): the depth may be null, and the shader is given the colour texture
    // in its place (it never samples it on that path).
    const bool no_depth = in.rotationOnly && in.depth == nullptr;
    if (in.colour == nullptr || (in.depth == nullptr && !no_depth) || in.output == nullptr || in.renderedWorldToView == nullptr ||
        in.renderedViewToClip == nullptr || in.targetWorldToView == nullptr || in.targetViewToClip == nullptr || in.width == 0 || in.height == 0)
    {
        status_ = "missing inputs";
        return false;
    }
    using namespace DirectX;
    const XMMATRIX vp_target = XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4*>(in.targetWorldToView)) *
                               XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4*>(in.targetViewToClip));
    const XMMATRIX vp_rendered = XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4*>(in.renderedWorldToView)) *
                                 XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4*>(in.renderedViewToClip));
    const XMMATRIX inverse_target = XMMatrixInverse(nullptr, vp_target);
    const XMMATRIX m = inverse_target * vp_rendered;                      // target clip -> rendered clip

    const uint32_t slot = slot_++ % kRing;
    ID3D12Device* device = device_;
    const uint32_t step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    const bool hud = in.backbuffer != nullptr && in.uiColorAlpha != nullptr;
    const bool masked = in.noWarpMask != nullptr;
    const bool motion = in.motionVectors != nullptr && in.motionTiles != nullptr && in.motion.decode != 0 && in.motion.alpha > 0.0f &&
                        in.motion.width > 0.0f && in.motion.height > 0.0f;
    // Never leave a descriptor empty: unused slots read a texture that is bound anyway. (With no depth on a pure
    // turn, the depth slot reads the colour texture too; the shader does not sample it then.)
    ID3D12Resource* const depth_texture = in.depth != nullptr ? in.depth : in.colour;
    ID3D12Resource* const reads[7] = {in.colour, depth_texture, hud ? in.backbuffer : in.colour, hud ? in.uiColorAlpha : in.colour,
                                      masked ? in.noWarpMask : depth_texture, motion ? in.motionVectors : in.colour,
                                      motion ? in.motionTiles : in.colour};
    D3D12_CPU_DESCRIPTOR_HANDLE at = heap_->GetCPUDescriptorHandleForHeapStart();
    at.ptr += static_cast<SIZE_T>(slot) * 9 * step;
    for (ID3D12Resource* one : reads)
    {
        device->CreateShaderResourceView(one, nullptr, at);
        at.ptr += step;
    }
    device->CreateUnorderedAccessView(in.output, nullptr, nullptr, at);
    at.ptr += step;
    // (The second UAV is the tile buffer for the tile-statistics pass; with no motion data it may name the output
    // because that pass is not dispatched.)
    device->CreateUnorderedAccessView(motion ? in.motionTiles : in.output, nullptr, nullptr, at);

    D3D12_GPU_DESCRIPTOR_HANDLE table = heap_->GetGPUDescriptorHandleForHeapStart();
    table.ptr += static_cast<SIZE_T>(slot) * 9 * step;

    How how = {};
    how.size[0] = static_cast<float>(in.width);
    how.size[1] = static_cast<float>(in.height);
    how.depth_size[0] = static_cast<float>(in.depthWidth != 0 ? in.depthWidth : in.width);
    how.depth_size[1] = static_cast<float>(in.depthHeight != 0 ? in.depthHeight : in.height);
    how.mask_size[0] = masked ? static_cast<float>(in.maskWidth) : 0.0f;
    how.mask_size[1] = masked ? static_cast<float>(in.maskHeight) : 0.0f;
    // (z: the picture to warp still has HUD pixels in it where the mask is set: never warp from a marked pixel.
    // w: the dither seed, different every evaluation so a dithered fallback does not stay put.)
    how.mask_size[2] = hud && in.hudInColour ? 1.0f : 0.0f;
    how.mask_size[3] = static_cast<float>((seed_++ * 2654435761u) >> 16);
    how.flags[0] = hud ? 1.0f : 0.0f;
    how.flags[1] = in.depthInverted ? 1.0f : 0.0f;
    how.flags[2] = in.rotationOnly ? 1.0f : 0.0f;  // a pure turn: no depth loop
    // A ray's clip position has z / w = clip[10] / clip[11] (a point far along it): the turn-only mapping needs both.
    how.flags[3] = in.rotationOnly && in.targetViewToClip[11] != 0.0f ? in.targetViewToClip[10] / in.targetViewToClip[11] : 0.0f;

    D3D12_GPU_VIRTUAL_ADDRESS cameras = 0;
    if (in.matrixBuffer != nullptr)
    {
        cameras = in.matrixBuffer->GetGPUVirtualAddress();  // read on the GPU, where late aim updates land
    }
    else
    {
        float both[32];
        XMStoreFloat4x4(reinterpret_cast<XMFLOAT4X4*>(both), m);
        XMStoreFloat4x4(reinterpret_cast<XMFLOAT4X4*>(both + 16), XMMatrixInverse(nullptr, m));
        memcpy(upload_map_ + static_cast<size_t>(slot) * 256, both, sizeof(both));
        cameras = upload_->GetGPUVirtualAddress() + static_cast<size_t>(slot) * 256;
    }

    MvGpu mv = {};
    mv.extent[0] = in.motion.width;
    mv.extent[1] = in.motion.height;
    mv.extent[2] = static_cast<float>(in.motion.decode);
    mv.extent[3] = in.motion.alpha;
    mv.pars[0] = in.motion.invalid;
    mv.pars[1] = (in.motion.flags & 1u) != 0 ? 1.0f : 0.0f;
    mv.pars[2] = (in.motion.flags & 2u) != 0 ? 1.0f : 0.0f;
    mv.jitter[0] = in.motion.jitterDelta[0];
    mv.jitter[1] = in.motion.jitterDelta[1];
    memcpy(mv.rotation, in.motion.rotation, sizeof(mv.rotation));
    mv.proj[0] = in.motion.proj[0];
    mv.proj[1] = in.motion.proj[1];
    // Fixed RG-MC constants: 32 px applied cap at 1080p (scaled in the shader), 1.5 px/frame tile threshold,
    // agreement max(1 px, 0.25 * |r_tile|), 75% of a tile's samples valid and agreeing, 45 degree direction reject.
    mv.gate[0] = 32.0f;
    mv.gate[1] = 1.5f;
    mv.gate[2] = 1.0f;
    mv.gate[3] = 0.25f;
    mv.gate2[0] = 0.75f;
    mv.gate2[1] = 0.70710678f;
    mv.gate2[2] = 16.0f;

    const D3D12_RESOURCE_STATES rest = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    ID3D12DescriptorHeap* heaps[] = {heap_.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootSignature(signature_.Get());
    list->SetComputeRootDescriptorTable(0, table);
    list->SetComputeRoot32BitConstants(1, 16, &how, 0);
    list->SetComputeRoot32BitConstants(2, 40, &mv, 0);
    list->SetComputeRootConstantBufferView(3, cameras);
    if (motion)
    {
        // (a) The tile-statistics pass: one 8x8 group per 16x16 tile, written to the add-on's tile buffer.
        D3D12_RESOURCE_BARRIER barrier = transition(in.motionTiles, rest, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        list->ResourceBarrier(1, &barrier);
        list->SetPipelineState(tile_pipeline_.Get());
        list->Dispatch((in.width + 15) / 16, (in.height + 15) / 16, 1);
        D3D12_RESOURCE_BARRIER uav = {};
        uav.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        uav.UAV.pResource = in.motionTiles;
        list->ResourceBarrier(1, &uav);
        barrier = transition(in.motionTiles, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, rest);
        list->ResourceBarrier(1, &barrier);
    }
    // (b) The colour pass: today's single dispatch when motion is off or missing.
    list->SetPipelineState(pipeline_.Get());
    list->Dispatch((in.width + 7) / 8, (in.height + 7) / 8, 1);
    status_ = "ok";
    return true;
}
